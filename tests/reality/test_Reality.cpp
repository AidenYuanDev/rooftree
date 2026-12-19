/*
 * RealityStream over loopback: an echo server behind REALITY with a TLS server of our own as the
 * site it hides behind, our client, and strangers. Built with the CMake option REALITY.
 */

#include "NetworkTestHelpers.h"
#include "RealityStream.h"
#include "SocketMgr.h"
#include "TestCertificate.h"
#include "rooftree_catch2.h"

#include <boost/asio/read_until.hpp>
#include <boost/asio/ssl/stream.hpp>
#include <boost/asio/streambuf.hpp>
#include <boost/asio/write.hpp>
#include <openssl/evp.h>

#include <algorithm>
#include <atomic>
#include <mutex>
#include <random>
#include <thread>
#include <vector>

using namespace NetworkTest;
using namespace Rooftree::Net;
using boost::system::error_code;

namespace {
struct KeyPair {
  std::string Private;
  std::string Public;
};

KeyPair MakeKeys() {
  auto encode = [](unsigned char const* key) {
    unsigned char text[45];
    EVP_EncodeBlock(text, key, 32);
    std::string encoded(reinterpret_cast<char*>(text), 43);  // without the padding
    std::ranges::replace(encoded, '+', '-');
    std::ranges::replace(encoded, '/', '_');
    return encoded;
  };
  EVP_PKEY* key = EVP_PKEY_Q_keygen(nullptr, nullptr, "X25519");
  unsigned char privateKey[32];
  unsigned char publicKey[32];
  std::size_t length = 32;
  EVP_PKEY_get_raw_private_key(key, privateKey, &length);
  EVP_PKEY_get_raw_public_key(key, publicKey, &length);
  EVP_PKEY_free(key);
  return {.Private = encode(privateKey), .Public = encode(publicKey)};
}

// The site the server hides behind: TLS 1.3, one answer per connection, whose requests it keeps
class RealSite {
 public:
  static constexpr std::string_view Body = "the real site";

  RealSite()
      : _context(boost::asio::ssl::context::tls_server),
        _acceptor(_io, tcp::endpoint(boost::asio::ip::make_address("127.0.0.1"), 0)),
        Port(_acceptor.local_endpoint().port()) {
    _context.use_certificate_chain_file(_certificate.CertificateFile);
    _context.use_private_key_file(_certificate.KeyFile, boost::asio::ssl::context::pem);
    // As every site does: REALITY's records are as long as the site's, whose encrypted extensions
    // leave it too little room without a protocol
    SSL_CTX_set_alpn_select_cb(
        _context.native_handle(),
        [](SSL*, unsigned char const** chosen, unsigned char* length, unsigned char const* offered,
           unsigned int offeredLength, void*) {
          static constexpr unsigned char Http1[] = "\x08http/1.1";
          int found = SSL_select_next_proto(
              const_cast<unsigned char**>(chosen), length, Http1, 9, offered, offeredLength);
          return found == OPENSSL_NPN_NEGOTIATED ? SSL_TLSEXT_ERR_OK : SSL_TLSEXT_ERR_NOACK;
        },
        nullptr);
    _thread = std::thread([this] {
      while (true) {
        auto socket = std::make_shared<tcp::socket>(_io);
        error_code error;
        _acceptor.accept(*socket, error);
        if (_stopping || error)
          return;
        ++Connections;
        _clients.emplace_back([this, socket] { Serve(std::move(*socket)); });
      }
    });
  }

  ~RealSite() {
    _stopping = true;
    error_code ignored;
    // Wakes accept()
    tcp::socket(_io).connect(tcp::endpoint(_acceptor.local_endpoint()), ignored);
    _thread.join();
    for (std::thread& client : _clients)
      client.join();
  }

  std::vector<std::string> GetRequests() {
    std::lock_guard lock(_mutex);
    return _requests;
  }

 private:
  void Serve(tcp::socket socket) {
    timeval timeout{.tv_sec = 5, .tv_usec = 0};
    setsockopt(socket.native_handle(), SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
    boost::asio::ssl::stream<tcp::socket> tls(std::move(socket), _context);
    error_code error;
    tls.handshake(boost::asio::ssl::stream_base::server, error);
    if (error)
      return;
    boost::asio::streambuf buffer;
    std::size_t size = boost::asio::read_until(tls, buffer, "\r\n\r\n", error);
    if (error)
      return;
    {
      std::lock_guard lock(_mutex);
      _requests.emplace_back(static_cast<char const*>(buffer.data().data()), size);
    }
    boost::asio::write(
        tls,
        boost::asio::buffer(
            "HTTP/1.1 200 OK\r\nConnection: close\r\nContent-Length: " +
            std::to_string(Body.size()) + "\r\n\r\n" + std::string(Body)),
        error);
    tls.shutdown(error);
  }

  TestCertificate _certificate;
  boost::asio::ssl::context _context;
  boost::asio::io_context _io;
  tcp::acceptor _acceptor;
  std::atomic<bool> _stopping = false;
  std::thread _thread;
  std::vector<std::thread> _clients;
  std::mutex _mutex;
  std::vector<std::string> _requests;

 public:
  uint16 const Port;
  std::atomic<int> Connections = 0;
};

std::atomic<int> Accepted;
std::atomic<int> Closed;
std::atomic<Milliseconds> HandshakeTimeout;

class RealityEchoSocket final : public Socket<RealityStream> {
 public:
  // The default is only for SocketMgr::CreateSocket, which is instantiated but never called
  explicit RealityEchoSocket(
      IoContextTcpSocket&& socket,
      std::shared_ptr<RealityContext const> context = nullptr)
      : Socket(std::move(socket), std::move(context)) {}

  void Start() override {
    SetDeadline(HandshakeTimeout.load());
    AcceptReality(*this, [](RealityEchoSocket& socket) {
      ++Accepted;
      socket.ClearDeadline();
      socket.StartReading();
    });
  }

 protected:
  SocketReadCallbackResult ReadHandler() override {
    MessageBuffer& packet = GetReadBuffer();
    MessageBuffer reply(packet.GetActiveSize());
    reply.Write(packet.GetReadPointer(), packet.GetActiveSize());
    packet.ReadCompleted(packet.GetActiveSize());
    QueuePacket(std::move(reply));
    return SocketReadCallbackResult::KeepReading;
  }

  void OnClose() override { ++Closed; }
};

class RealityEchoThread final : public NetworkThread<RealityEchoSocket, RealityEchoThread> {};

class RealityEchoServer;

struct RealityEchoTraits {
  using Self = RealityEchoServer;
  using SocketType = RealityEchoSocket;
  using ThreadType = RealityEchoThread;
};

class RealityEchoServer final : public SocketMgr<RealityEchoTraits> {
 public:
  std::shared_ptr<RealityContext const> Context;

  std::shared_ptr<RealityEchoSocket> CreateSocket(IoContextTcpSocket&& socket) override {
    return std::make_shared<RealityEchoSocket>(std::move(socket), Context);
  }
};

constexpr char const* ShortId = "0123456789abcdef";

// The site, the echo server in front of it, and what its clients need
struct RealityFixture {
  RealityFixture() {
    Accepted = 0;
    Closed = 0;
    HandshakeTimeout = 20s;
    Rooftree::Result<std::shared_ptr<RealityContext const>> context = RealityContext::CreateServer(
        {.ServerName = "localhost",
         .PrivateKey = Keys.Private,
         .ShortIds = {"ab", ShortId},
         .Target = "127.0.0.1:" + std::to_string(Site.Port)});
    REQUIRE(context);
    Server.Context = *context;
    // The library looks at the site first, six connections. The server takes a client 5 s later if
    // that isn't done yet: this makes it rare, not impossible
    REQUIRE(WaitFor([&] { return Site.Connections >= 6; }));
    REQUIRE(Server.StartNetwork(Io.Get(), "127.0.0.1", Port, 2));
  }

  RealityClientSettings GetClientSettings() const {
    return {.ServerName = "localhost", .PublicKey = Keys.Public, .ShortId = ShortId};
  }

  KeyPair Keys = MakeKeys();
  RealSite Site;
  uint16 Port = FindFreePort();
  ServerContext Io;
  RealityEchoServer Server;
  StopNetworkGuard<RealityEchoServer> Guard{Io, Server};
};

// A client on its own io_context, run until an operation is done
class RealityClient {
 public:
  RealityClient(RealityClientSettings const& settings, uint16 port) {
    Rooftree::Result<std::shared_ptr<RealityContext const>> context =
        RealityContext::CreateClient(settings);
    REQUIRE(context);
    IoContextTcpSocket socket(_io);
    socket.connect(tcp::endpoint(boost::asio::ip::make_address("127.0.0.1"), port));
    _stream = std::make_unique<RealityStream>(std::move(socket), std::move(*context));
  }

  error_code Handshake() {
    error_code result = boost::asio::error::timed_out;
    _stream->async_handshake([&](error_code error) { result = error; });
    Run();
    return result;
  }

  // Sends all of data while it reads as much back
  std::string Echo(std::string const& data) {
    std::string reply;
    Write(data);
    Read(reply, data.size());
    Run();
    return reply;
  }

  // Until the server's end of stream, after ours
  std::string EchoToEnd(std::string const& data) {
    std::string reply;
    Write(data, true);
    Read(reply, std::string::npos);
    Run();
    return reply;
  }

  RealityStream& Get() { return *_stream; }
  error_code GetReadError() const { return _readError; }

 private:
  void Run() {
    _io.restart();
    _io.run_for(20s);
  }

  Rooftree::Detached Write(std::string const& data, bool end = false) {
    std::size_t written = 0;
    error_code error;
    while (written < data.size()) {
      written += _stream->write_some(
          boost::asio::buffer(data.data() + written, data.size() - written), error);
      if (error == boost::asio::error::would_block) {
        co_await Rooftree::Await<error_code>([&](auto done) {
          _stream->async_wait(boost::asio::socket_base::wait_write, std::move(done));
        });
      } else if (error) {
        co_return;
      }
    }
    if (end)
      _stream->shutdown(boost::asio::socket_base::shutdown_send, error);
  }

  Rooftree::Detached Read(std::string& reply, std::size_t size) {
    std::vector<char> buffer(64 << 10);
    while (reply.size() < size) {
      auto [error, bytes] = co_await Rooftree::Await<error_code, std::size_t>([&](auto done) {
        _stream->async_read_some(boost::asio::buffer(buffer), std::move(done));
      });
      _readError = error;
      if (error)
        co_return;
      reply.append(buffer.data(), bytes);
    }
  }

  Rooftree::Asio::IoContext _io;
  std::unique_ptr<RealityStream> _stream;
  error_code _readError;
};

std::string RandomData(std::size_t size) {
  std::string data(size, '\0');
  std::mt19937 rng(42);
  for (char& c : data)
    c = char(rng());
  return data;
}
}  // namespace

TEST_CASE("RealityContext says which setting is wrong", "[network][reality]") {
  KeyPair keys = MakeKeys();
  RealityServerSettings server{
      .ServerName = "localhost",
      .PrivateKey = keys.Private,
      .ShortIds = {""},
      .Target = "127.0.0.1:1"};
  CHECK(RealityContext::CreateServer(server));

  auto serverError = [](RealityServerSettings const& settings) {
    auto context = RealityContext::CreateServer(settings);
    return context ? std::string() : context.error();
  };
  auto with = [&](auto change) {
    RealityServerSettings changed = server;
    change(changed);
    return serverError(changed);
  };
  CHECK(with([](auto& s) { s.ServerName = ""; }).contains("server name"));
  CHECK(with([](auto& s) { s.PrivateKey = "abc"; }).contains("X25519"));
  CHECK(with([](auto& s) { s.ShortIds = {}; }).contains("short id"));
  CHECK(with([](auto& s) { s.ShortIds = {"ab", "xy"}; }).contains("short id"));
  CHECK(with([](auto& s) { s.ShortIds = {"00112233445566778899"}; }).contains("short id"));
  CHECK(with([](auto& s) { s.Target = "localhost"; }).contains("target"));

  RealityClientSettings client{.ServerName = "localhost", .PublicKey = keys.Public, .ShortId = ""};
  CHECK(RealityContext::CreateClient(client));
  client.PublicKey += "=";
  auto wrongKey = RealityContext::CreateClient(client);
  REQUIRE_FALSE(wrongKey);
  CHECK(wrongKey.error().contains("X25519"));
}

TEST_CASE("RealityStream carries a connection both ways", "[network][reality]") {
  RealityFixture fixture;
  RealityClient client(fixture.GetClientSettings(), fixture.Port);

  error_code error;
  client.Get().set_option(tcp::no_delay(true), error);
  CHECK_FALSE(error);
  CHECK(client.Get().remote_endpoint().port() == fixture.Port);

  REQUIRE(client.Handshake() == error_code());
  CHECK(WaitFor([] { return Accepted == 1; }, 15s));  // see RealityFixture
  CHECK(client.Get().is_open());
  CHECK(client.Get().remote_endpoint().port() == fixture.Port);

  SECTION("messages, then 8 MiB, then the end of stream") {
    CHECK(client.Echo("hello") == "hello");
    CHECK(client.Echo("second message") == "second message");
    std::string data = RandomData(8 << 20);
    CHECK(client.Echo(data) == data);
    // The server answers our end of stream with its own
    CHECK(client.EchoToEnd("") == "");
    CHECK(client.GetReadError() == boost::asio::error::eof);
    CHECK(WaitFor([] { return Closed == 1; }));
  }

  SECTION("the server notices a client that is gone") {
    client.Get().close(error);
    CHECK_FALSE(error);
    CHECK_FALSE(client.Get().is_open());
    CHECK(WaitFor([] { return Closed == 1; }));
  }

  SECTION("other clients at the same time") {
    constexpr int ClientCount = 8;
    std::atomic<int> ok = 0;
    std::vector<std::thread> clients;
    for (int i = 0; i < ClientCount; ++i) {
      clients.emplace_back([&, i] {
        RealityClient other(fixture.GetClientSettings(), fixture.Port);
        std::string message = "client-" + std::to_string(i);
        if (!other.Handshake() && other.Echo(message) == message)
          ++ok;
      });
    }
    for (std::thread& other : clients)
      other.join();
    CHECK(ok == ClientCount);
    CHECK(client.Echo("still here") == "still here");
  }
}

TEST_CASE("A REALITY client without the right secrets gets the real site", "[network][reality]") {
  RealityFixture fixture;
  RealityClientSettings settings = fixture.GetClientSettings();
  SECTION("another key") {
    settings.PublicKey = MakeKeys().Public;
  }
  SECTION("another short id") {
    settings.ShortId = "0123456789abcde0";
  }

  RealityClient client(settings, fixture.Port);
  CHECK(client.Handshake() == boost::asio::error::eof);
  CHECK(Accepted == 0);

  // It behaves like a browser there, instead of hanging up right after the handshake
  REQUIRE(WaitFor([&] { return !fixture.Site.GetRequests().empty(); }));
  std::string request = fixture.Site.GetRequests().front();
  CHECK(request.starts_with("GET / HTTP/1.1\r\nHost: localhost\r\n"));
  CHECK(request.contains("Chrome/"));
}

TEST_CASE("A stranger of a REALITY server talks to the real site", "[network][reality]") {
  RealityFixture fixture;
  boost::asio::io_context io;
  boost::asio::ssl::context context(boost::asio::ssl::context::tls_client);
  boost::asio::ssl::stream<tcp::socket> stranger(Connect(io, fixture.Port), context);
  SSL_set_tlsext_host_name(stranger.native_handle(), "localhost");
  stranger.handshake(boost::asio::ssl::stream_base::client);

  boost::asio::write(
      stranger, boost::asio::buffer(std::string("GET /page HTTP/1.1\r\nHost: localhost\r\n\r\n")));
  boost::asio::streambuf reply;
  error_code error;
  boost::asio::read_until(stranger, reply, RealSite::Body, error);
  CHECK_FALSE(error);
  REQUIRE(fixture.Site.GetRequests().size() == 1);
  CHECK(fixture.Site.GetRequests().front().starts_with("GET /page "));
  CHECK(Accepted == 0);

  // With the stranger gone the handshake has failed, which closes the socket
  stranger.lowest_layer().close();
  CHECK(WaitFor([] { return Closed == 1; }));
}

TEST_CASE("The deadline ends REALITY handshakes that go on", "[network][reality]") {
  RealityFixture fixture;
  HandshakeTimeout = 300ms;
  boost::asio::io_context io;
  tcp::socket silent = Connect(io, fixture.Port);

  // Not only the server's socket: the library lets go of the TCP connection as well
  char byte;
  error_code error;
  silent.read_some(boost::asio::buffer(&byte, 1), error);
  CHECK((error == boost::asio::error::eof || error == boost::asio::error::connection_reset));
  CHECK(Closed == 1);
}
