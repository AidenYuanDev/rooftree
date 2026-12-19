/*
 * The tunnel without a network: its frames, the rate limit and what its config may say.
 */

#include "Protocol.h"
#include "RateLimiter.h"
#include "TunnelConfig.h"
#include "rooftree_catch2.h"

using namespace Tunnel;

TEST_CASE("Frames are read one by one, also when they arrive in pieces", "[tunnel][protocol]") {
  std::string bytes;
  AppendFrame(bytes, FrameType::Data, 7, "hello");
  AppendFrame(bytes, FrameType::End, 0xFFFFFFFF);

  std::string_view rest(bytes);
  Frame frame;
  REQUIRE(ReadFrame(rest, frame) == ReadFrameResult::Complete);
  CHECK(frame.Type == FrameType::Data);
  CHECK(frame.Stream == 7);
  CHECK(frame.Payload == "hello");
  REQUIRE(ReadFrame(rest, frame) == ReadFrameResult::Complete);
  CHECK(frame.Type == FrameType::End);
  CHECK(frame.Stream == 0xFFFFFFFF);
  CHECK(frame.Payload.empty());
  CHECK(rest.empty());

  for (std::size_t size = 0; size < FrameHeaderSize + 5; ++size) {
    std::string_view piece = std::string_view(bytes).substr(0, size);
    CHECK(ReadFrame(piece, frame) == ReadFrameResult::Incomplete);
    CHECK(piece.size() == size);
  }
}

TEST_CASE("A frame larger than allowed is refused by its header", "[tunnel][protocol]") {
  std::string bytes;
  bytes += char(FrameType::Data);
  AppendUInt32(bytes, 1);
  AppendUInt32(bytes, MaxPayloadSize + 1);
  std::string_view rest(bytes);
  Frame frame;
  CHECK(ReadFrame(rest, frame) == ReadFrameResult::Invalid);

  std::string largest;
  AppendFrame(largest, FrameType::Data, 1, std::string(MaxPayloadSize, 'x'));
  rest = largest;
  REQUIRE(ReadFrame(rest, frame) == ReadFrameResult::Complete);
  CHECK(frame.Payload.size() == MaxPayloadSize);
}

TEST_CASE("The login is read back, and refused when it is cut off", "[tunnel][protocol]") {
  Optional<AuthRequest> request = ReadAuth(MakeAuth("home", "secret"));
  REQUIRE(request);
  CHECK(request->Version == ProtocolVersion);
  CHECK(request->Name == "home");
  CHECK(request->Token == "secret");

  CHECK_FALSE(ReadAuth(""));
  CHECK_FALSE(ReadAuth("\x01"));
  CHECK_FALSE(ReadAuth("\x01\x05home"));
}

TEST_CASE("RateLimiter spreads what is reserved over time", "[tunnel][limits]") {
  TimePoint now = TimePoint::clock::now();
  RateLimiter limiter(1000);
  // 100 ms are free after a pause
  CHECK(limiter.Reserve(100, now) == 0ms);
  CHECK(limiter.Reserve(500, now) == 500ms);
  CHECK(limiter.Reserve(500, now) == 1000ms);
  CHECK(limiter.Reserve(0, now + 1h) == 0ms);
  CHECK(limiter.Reserve(1100, now + 1h) == 1000ms);

  RateLimiter unlimited(0);
  CHECK(unlimited.Reserve(1'000'000'000, now) == 0ms);
}

TEST_CASE("Ports, addresses and targets are parsed", "[tunnel][config]") {
  auto range = ParsePortRange("8080-8089");
  REQUIRE(range);
  CHECK(range->Contains(8080));
  CHECK(range->Contains(8089));
  CHECK_FALSE(range->Contains(8090));
  CHECK(ParsePortRange("22")->Contains(22));
  for (char const* wrong : {"", "0", "70000", "9-8", "80-", "-80", "80x", "1-2-3"}) {
    INFO(wrong);
    CHECK_FALSE(ParsePortRange(wrong));
  }

  auto contains = [](char const* network, char const* address) {
    return AddressRange::Parse(network)->Contains(boost::asio::ip::make_address(address));
  };
  CHECK(contains("10.0.0.0/8", "10.200.3.4"));
  CHECK_FALSE(contains("10.0.0.0/8", "11.0.0.1"));
  CHECK(contains("203.0.113.7", "203.0.113.7"));
  CHECK(contains("203.0.113.7", "::ffff:203.0.113.7"));
  CHECK_FALSE(contains("203.0.113.7", "203.0.113.8"));
  CHECK(contains("0.0.0.0/0", "1.2.3.4"));
  CHECK_FALSE(contains("0.0.0.0/0", "2001:db8::1"));
  CHECK(contains("2001:db8::/32", "2001:db8:1::1"));
  for (char const* wrong :
       {"", "10.0.0.0/33", "10.0.0.0/", "ten", "10.0.0.0/-1", "::/129", "192.168.1/24"}) {
    INFO(wrong);
    CHECK_FALSE(AddressRange::Parse(wrong));
  }

  auto target = ParseTarget("nas.lan:80");
  REQUIRE(target);
  CHECK(target->Host == "nas.lan");
  CHECK(target->Port == 80);
  CHECK(ParseTarget("[::1]:22")->Host == "::1");
  for (char const* wrong : {"", ":22", "host", "host:", "host:0", "::1:22", "[]:22"}) {
    INFO(wrong);
    CHECK_FALSE(ParseTarget(wrong));
  }
}

namespace {
std::shared_ptr<Config const> Yaml(std::string const& text) {
  return Config::Parse(YAML::Load(text), "");
}
}  // namespace

TEST_CASE("The server's config is read, and an error says what is wrong", "[tunnel][config]") {
  std::string hash = HashToken("secret");
  auto settings = ReadServerSettings(*Yaml(
      "Tunnel: {Port: 7001, Clients: [{Name: home, TokenSha256: " + hash +
      ", Ports: ['22', '80-90'], AllowFrom: ['10.0.0.0/8'], MaxKBPerSecond: 5}]}"));
  REQUIRE(settings);
  CHECK(settings->Port == 7001);
  REQUIRE(settings->Clients.size() == 1);
  CHECK(settings->Clients[0].Ports.size() == 2);
  CHECK(settings->Clients[0].AllowFrom.size() == 1);
  CHECK(settings->Clients[0].MaxBytesPerSecond == 5 * 1024);

  std::string good = "Name: home, TokenSha256: " + hash + ", Ports: ['22']";
  auto error = [](std::string const& clients) {
    auto read = ReadServerSettings(*Yaml("Tunnel: {Clients: [" + clients + "]}"));
    return read ? std::string("fine") : read.error();
  };
  CHECK(error("{" + good + "}") == "fine");
  CHECK(error("").contains("Tunnel.Clients"));
  CHECK(error("{Name: home, TokenSha256: '', Ports: ['22']}").contains("TokenSha256"));
  CHECK(error("{Name: home, TokenSha256: " + hash + "}").contains("Ports"));
  // A typo in who may connect must not end as "anyone"
  CHECK(error("{" + good + ", AllowFrom: ['10.0.0/8']}").contains("10.0.0/8"));
  CHECK(error("{" + good + ", AllowFrom: 10.0.0.0/8}").contains("AllowFrom"));
  CHECK(error("{" + good + "}, {" + good + "}").contains("twice"));
}

TEST_CASE("The client's config is read, and an error says what is wrong", "[tunnel][config]") {
  std::string server = "Tunnel: {Server: {Host: example.com}, Name: home, ";
  std::string forward = "{Name: ssh, RemotePort: 2222, Target: '127.0.0.1:22'}";
  auto settings = ReadClientSettings(*Yaml(server + "Token: secret, Forwards: [" + forward + "]}"));
  REQUIRE(settings);
  CHECK(settings->Port == 7000);
  REQUIRE(settings->Forwards.size() == 1);
  CHECK(settings->Forwards[0].RemotePort == 2222);
  CHECK(settings->Forwards[0].To.Port == 22);

  auto error = [&](std::string const& rest) {
    auto read = ReadClientSettings(*Yaml(server + rest + "}"));
    return read ? std::string("fine") : read.error();
  };
  CHECK(error("Forwards: [" + forward + "]").contains("Tunnel.Token"));
  CHECK(error("Token: t, Forwards: []").contains("Tunnel.Forwards"));
  CHECK(error("Token: t, Forwards: [" + forward + ", " + forward + "]").contains("twice"));
  CHECK(error("Token: t, Forwards: [{Name: a, RemotePort: 1, Target: x}]").contains("Forwards[0]"));
}

TEST_CASE("A token is random and only its hash is kept", "[tunnel][config]") {
  std::string token = MakeToken();
  CHECK(token.size() == 64);
  CHECK(token != MakeToken());
  CHECK(HashToken(token).size() == 64);
  CHECK(HashToken(token) != token);
}
