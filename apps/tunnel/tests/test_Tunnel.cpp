/*
 * A server, a client and what they connect, all on 127.0.0.1: visitors are blocking sockets, the
 * target a server with a thread per connection.
 */

#include "NetworkTestHelpers.h"
#include "Protocol.h"
#include "SslContext.h"
#include "TestCertificate.h"
#include "TunnelClient.h"
#include "TunnelServer.h"
#include "rooftree_catch2.h"

#include <boost/asio/post.hpp>
#include <boost/asio/read.hpp>
#include <boost/asio/ssl/stream.hpp>
#include <boost/asio/write.hpp>

#include <functional>
#include <future>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

using namespace NetworkTest;
using namespace Tunnel;

namespace {
std::string const Token = "a token for the tests";

// Bytes that tell where they belong
std::string Pattern(std::size_t size) {
  std::string bytes(size, '\0');
  uint32 state = 1;
  for (char& byte : bytes) {
    state = state * 1664525 + 1013904223;
    byte = char(state >> 24);
  }
  return bytes;
}

std::string ReadAll(tcp::socket& socket) {
  std::string bytes;
  boost::system::error_code error;
  boost::asio::read(socket, boost::asio::dynamic_buffer(bytes), error);
  INFO(error.message());
  CHECK(error == boost::asio::error::eof);
  return bytes;
}

std::string ReadBytes(tcp::socket& socket, std::size_t size) {
  std::string bytes(size, '\0');
  boost::asio::read(socket, boost::asio::buffer(bytes));
  return bytes;
}

// What the tunnel leads to: serve runs on a thread of its own for every connection
class TargetServer {
 public:
  using Serve = std::function<void(tcp::socket&)>;

  explicit TargetServer(Serve serve)
      : _acceptor(_io, tcp::endpoint(boost::asio::ip::make_address("127.0.0.1"), 0)),
        _serve(std::move(serve)) {
    _port = _acceptor.local_endpoint().port();
    _thread = std::thread([this] {
      while (true) {
        tcp::socket socket(_io);
        boost::system::error_code error;
        _acceptor.accept(socket, error);
        if (error || _stopped)
          return;
        _connections.emplace_back([this, socket = std::move(socket)]() mutable {
          Rooftree::Test::SetSocketTimeout(socket, SO_RCVTIMEO, 10s);
          try {
            _serve(socket);
          } catch (boost::system::system_error const&) {
            // The other side went away
          }
        });
      }
    });
  }

  ~TargetServer() {
    _stopped = true;
    boost::asio::io_context io;
    tcp::socket last(io);
    boost::system::error_code ignored;
    last.connect(tcp::endpoint(boost::asio::ip::make_address("127.0.0.1"), _port), ignored);
    _thread.join();
    for (std::thread& connection : _connections)
      connection.join();
  }

  uint16 GetPort() const { return _port; }

 private:
  boost::asio::io_context _io;
  tcp::acceptor _acceptor;
  Serve _serve;
  uint16 _port = 0;
  std::atomic<bool> _stopped = false;
  std::thread _thread;
  std::vector<std::thread> _connections;
};

void Echo(tcp::socket& socket) {
  std::vector<char> buffer(64 * 1024);
  while (true) {
    boost::system::error_code error;
    std::size_t bytes = socket.read_some(boost::asio::buffer(buffer), error);
    if (error)
      break;
    boost::asio::write(socket, boost::asio::buffer(buffer.data(), bytes));
  }
  boost::system::error_code ignored;
  socket.shutdown(tcp::socket::shutdown_send, ignored);
}

// A program with one end of the tunnel: its io_context on its thread
template <typename End>
class Running {
 public:
  template <typename Settings>
  explicit Running(Settings settings) : _end(std::make_unique<End>(_ioContext, settings)) {
    Started = _end->Start();
    _guard.emplace(_ioContext.get_executor());
    _thread = std::thread([this] { _ioContext.run(); });
  }

  ~Running() {
    std::promise<void> stopped;
    boost::asio::post(_ioContext, [&] {
      _end->Stop();
      stopped.set_value();
    });
    stopped.get_future().wait();
    _guard.reset();
    _ioContext.stop();
    _thread.join();
  }

  End& Get() { return *_end; }

  Rooftree::Result<> Started;

 private:
  Rooftree::Asio::IoContext _ioContext{1};
  std::unique_ptr<End> _end;
  std::optional<boost::asio::executor_work_guard<Rooftree::Asio::IoContextExecutor>> _guard;
  std::thread _thread;
};

// The settings of a server and a client that fit together
struct Setup {
  TestCertificate Certificate;
  ServerSettings Server;
  ClientSettings Client;
  uint16 PublicPort = FindFreePort();

  explicit Setup(uint16 targetPort) {
    Server.BindIp = Server.PublicBindIp = "127.0.0.1";
    Server.Port = FindFreePort();
    Server.CertificateFile = Certificate.CertificateFile;
    Server.PrivateKeyFile = Certificate.KeyFile;
    Server.Clients = {
        {.Name = "home",
         .TokenSha256 = HashToken(Token),
         .Ports = {{PublicPort, PublicPort}},
         .AllowFrom = {},
         .MaxConnections = 64,
         .MaxBytesPerSecond = 0}};
    Server.Link.Heartbeat = 200ms;

    auto context =
        Rooftree::Net::CreateServerSslContext(Certificate.CertificateFile, Certificate.KeyFile);
    Client.Fingerprint = Rooftree::Net::GetCertificateFingerprint(**context);
    Client.Host = "127.0.0.1";
    Client.Port = Server.Port;
    Client.Name = "home";
    Client.Token = Token;
    Client.Forwards = {{"test", PublicPort, {"127.0.0.1", targetPort}}};
    Client.MinRetryDelay = 50ms;
    Client.MaxRetryDelay = 200ms;
    Client.ConnectTimeout = 3s;
    Client.Link.Heartbeat = 200ms;
  }
};

// Both ends running, the port open
struct RunningTunnel {
  Running<TunnelServer> Server;
  Running<TunnelClient> Client;

  explicit RunningTunnel(Setup const& setup) : Server(setup.Server), Client(setup.Client) {
    REQUIRE(Server.Started);
    REQUIRE(Client.Started);
    REQUIRE(WaitFor([&] { return Client.Get().GetListeningCount() == 1; }));
  }
};
}  // namespace

TEST_CASE("Connections go through the tunnel and back", "[tunnel]") {
  TargetServer target(Echo);
  Setup setup(target.GetPort());
  RunningTunnel tunnel(setup);

  boost::asio::io_context io;
  std::vector<tcp::socket> visitors;
  for (int i = 0; i < 20; ++i)
    visitors.push_back(Connect(io, setup.PublicPort));
  for (int round = 0; round < 3; ++round) {
    for (std::size_t i = 0; i < visitors.size(); ++i) {
      std::string text = "visitor " + std::to_string(i) + " round " + std::to_string(round);
      boost::asio::write(visitors[i], boost::asio::buffer(text));
      CHECK(ReadBytes(visitors[i], text.size()) == text);
    }
  }
}

TEST_CASE("Much data arrives whole, both ways at once", "[tunnel]") {
  TargetServer target(Echo);
  Setup setup(target.GetPort());
  RunningTunnel tunnel(setup);

  // Many times the window
  std::string const sent = Pattern(24 * 1024 * 1024);
  boost::asio::io_context io;
  tcp::socket visitor = Connect(io, setup.PublicPort);
  std::thread writer([&] {
    boost::asio::write(visitor, boost::asio::buffer(sent));
    visitor.shutdown(tcp::socket::shutdown_send);
  });
  std::string received = ReadAll(visitor);
  writer.join();
  CHECK(received.size() == sent.size());
  CHECK((received == sent));
}

TEST_CASE("An end of stream goes through, the answer after it as well", "[tunnel]") {
  // Answers only once the visitor is done, and closes at once
  std::string const answer = Pattern(3 * 1024 * 1024);
  std::promise<std::string> question;
  TargetServer target([&](tcp::socket& socket) {
    question.set_value(ReadAll(socket));
    boost::asio::write(socket, boost::asio::buffer(answer));
  });
  Setup setup(target.GetPort());
  RunningTunnel tunnel(setup);

  boost::asio::io_context io;
  tcp::socket visitor = Connect(io, setup.PublicPort);
  boost::asio::write(visitor, boost::asio::buffer("question", 8));
  visitor.shutdown(tcp::socket::shutdown_send);
  CHECK((ReadAll(visitor) == answer));
  CHECK(question.get_future().get() == "question");
}

TEST_CASE("A visitor that doesn't read holds up its own sender, nobody else", "[tunnel]") {
  std::atomic<std::size_t> written = 0;
  TargetServer target([&](tcp::socket& socket) {
    char kind = 0;
    boost::asio::read(socket, boost::asio::buffer(&kind, 1));
    if (kind == 'e')
      return Echo(socket);
    std::string const block(64 * 1024, 'x');
    while (written < 200 * 1024 * 1024)
      written += boost::asio::write(socket, boost::asio::buffer(block));
  });
  Setup setup(target.GetPort());
  RunningTunnel tunnel(setup);

  boost::asio::io_context io;
  tcp::socket slow = Connect(io, setup.PublicPort);
  boost::asio::write(slow, boost::asio::buffer("d", 1));
  std::size_t before = 0;
  REQUIRE(WaitFor(
      [&] {
        std::this_thread::sleep_for(200ms);
        return written > 0 && std::exchange(before, written) == written;
      },
      20s));
  // The window and the buffers of four sockets, far from all of it
  CHECK(written < 64 * 1024 * 1024);

  tcp::socket other = Connect(io, setup.PublicPort);
  boost::asio::write(other, boost::asio::buffer("ehello", 6));
  CHECK(ReadBytes(other, 5) == "hello");

  // It goes on where it was
  ReadBytes(slow, 8 * 1024 * 1024);
  CHECK(WaitFor([&] { return written > before; }));
}

TEST_CASE("A target that isn't there ends the visitor's connection", "[tunnel]") {
  Setup setup(FindFreePort());
  RunningTunnel tunnel(setup);

  boost::asio::io_context io;
  tcp::socket visitor = Connect(io, setup.PublicPort);
  char byte;
  boost::system::error_code error;
  visitor.read_some(boost::asio::buffer(&byte, 1), error);
  CAPTURE(error.message());
  CHECK((error == boost::asio::error::connection_reset || error == boost::asio::error::eof));
}

TEST_CASE("A connection broken on one side breaks on the other", "[tunnel]") {
  std::promise<boost::system::error_code> seen;
  TargetServer target([&](tcp::socket& socket) {
    char byte;
    boost::system::error_code error;
    while (!error)
      socket.read_some(boost::asio::buffer(&byte, 1), error);
    seen.set_value(error);
  });
  Setup setup(target.GetPort());
  RunningTunnel tunnel(setup);

  boost::asio::io_context io;
  tcp::socket visitor = Connect(io, setup.PublicPort);
  boost::asio::write(visitor, boost::asio::buffer("x", 1));
  std::this_thread::sleep_for(100ms);
  visitor.set_option(boost::asio::socket_base::linger(true, 0));
  visitor.close();
  CHECK(seen.get_future().get() == boost::asio::error::connection_reset);
}

TEST_CASE("The server lets in only who knows the token, for the ports allowed", "[tunnel]") {
  TargetServer target(Echo);
  Setup setup(target.GetPort());
  auto neverListens = [&](ClientSettings const& settings) {
    Running<TunnelServer> server(setup.Server);
    REQUIRE(server.Started);
    Running<TunnelClient> client(settings);
    REQUIRE(client.Started);
    return !WaitFor([&] { return client.Get().GetListeningCount() > 0; }, 700ms);
  };

  ClientSettings wrong = setup.Client;
  SECTION("a wrong token") {
    wrong.Token = "something else";
  }
  SECTION("an unknown client") {
    wrong.Name = "stranger";
  }
  SECTION("a port that isn't its") {
    wrong.Forwards[0].RemotePort = FindFreePort();
  }
  SECTION("a server with another certificate") {
    wrong.Fingerprint = HashToken("other");
  }
  SECTION("a certificate nobody vouches for") {
    wrong.Fingerprint = "";
  }
  CHECK(neverListens(wrong));
}

TEST_CASE("A certificate for the server's name is enough with its authority", "[tunnel]") {
  TargetServer target(Echo);
  Setup setup(target.GetPort());
  setup.Client.Fingerprint = "";
  setup.Client.CaFile = setup.Certificate.CertificateFile;
  setup.Client.Host = "localhost";
  RunningTunnel tunnel(setup);
}

TEST_CASE("Visitors from elsewhere than AllowFrom are turned away", "[tunnel]") {
  std::atomic<int> reached = 0;
  TargetServer target([&](tcp::socket&) { ++reached; });
  Setup setup(target.GetPort());
  setup.Server.Clients[0].AllowFrom = {*AddressRange::Parse("10.0.0.0/8")};
  RunningTunnel tunnel(setup);

  boost::asio::io_context io;
  tcp::socket visitor = Connect(io, setup.PublicPort);
  char byte;
  boost::system::error_code error;
  visitor.read_some(boost::asio::buffer(&byte, 1), error);
  CHECK(error);
  CHECK(reached == 0);
}

TEST_CASE("The client comes back after the server was gone", "[tunnel]") {
  TargetServer target(Echo);
  Setup setup(target.GetPort());
  auto server = std::make_unique<Running<TunnelServer>>(setup.Server);
  REQUIRE(server->Started);
  Running<TunnelClient> client(setup.Client);
  REQUIRE(WaitFor([&] { return client.Get().GetListeningCount() == 1; }));

  boost::asio::io_context io;
  tcp::socket before = Connect(io, setup.PublicPort);
  server = nullptr;
  char byte;
  boost::system::error_code error;
  before.read_some(boost::asio::buffer(&byte, 1), error);
  CHECK(error);
  REQUIRE(WaitFor([&] { return client.Get().GetListeningCount() == 0; }));

  server = std::make_unique<Running<TunnelServer>>(setup.Server);
  REQUIRE(server->Started);
  REQUIRE(WaitFor([&] { return client.Get().GetListeningCount() == 1; }, 10s));
  tcp::socket after = Connect(io, setup.PublicPort);
  boost::asio::write(after, boost::asio::buffer("again", 5));
  CHECK(ReadBytes(after, 5) == "again");
}

TEST_CASE("MaxKBPerSecond holds the connections of a client to it together", "[tunnel]") {
  TargetServer target([](tcp::socket& socket) {
    boost::asio::write(socket, boost::asio::buffer(std::string(512 * 1024, 'x')));
  });
  Setup setup(target.GetPort());
  setup.Server.Clients[0].MaxBytesPerSecond = 1024 * 1024;
  RunningTunnel tunnel(setup);

  boost::asio::io_context io;
  auto start = std::chrono::steady_clock::now();
  tcp::socket first = Connect(io, setup.PublicPort);
  tcp::socket second = Connect(io, setup.PublicPort);
  CHECK(ReadAll(first).size() == 512 * 1024);
  CHECK(ReadAll(second).size() == 512 * 1024);
  // 1 MB at 1 MB/s, without the burst
  CHECK(std::chrono::steady_clock::now() - start > 800ms);
}

TEST_CASE("A stranger on the control port gets nothing and is thrown out", "[tunnel]") {
  TargetServer target(Echo);
  Setup setup(target.GetPort());
  setup.Server.Link.LoginTimeout = 500ms;
  RunningTunnel tunnel(setup);

  boost::asio::io_context io;
  auto closes = [](auto& stream) {
    char byte;
    boost::system::error_code error;
    while (!error)
      stream.read_some(boost::asio::buffer(&byte, 1), error);
    return error != boost::asio::error::timed_out && error != boost::asio::error::try_again;
  };
  SECTION("silent") {
    tcp::socket stranger = Connect(io, setup.Server.Port);
    CHECK(closes(stranger));
  }
  SECTION("not TLS") {
    tcp::socket stranger = Connect(io, setup.Server.Port);
    boost::asio::write(stranger, boost::asio::buffer(std::string("GET / HTTP/1.1\r\n\r\n")));
    CHECK(closes(stranger));
  }
  SECTION("frames without a login") {
    auto tls = Rooftree::Net::CreateClientSslContext(setup.Certificate.CertificateFile);
    REQUIRE(tls);
    boost::asio::ssl::stream<tcp::socket> stranger(Connect(io, setup.Server.Port), **tls);
    stranger.handshake(boost::asio::ssl::stream_base::client);
    std::string frame;
    SECTION("Listen") {
      AppendFrame(frame, FrameType::Listen, 0, "\x16\x00x");
    }
    SECTION("too large") {
      frame = std::string(64, '\xFF');
    }
    boost::asio::write(stranger, boost::asio::buffer(frame));
    CHECK(closes(stranger));
  }

  // And the client's tunnel works on
  tcp::socket visitor = Connect(io, setup.PublicPort);
  boost::asio::write(visitor, boost::asio::buffer("still", 5));
  CHECK(ReadBytes(visitor, 5) == "still");
}

TEST_CASE("The server makes its certificate once", "[tunnel]") {
  TargetServer target(Echo);
  Setup setup(target.GetPort());
  std::filesystem::remove(setup.Certificate.CertificateFile);
  std::filesystem::remove(setup.Certificate.KeyFile);

  std::string fingerprint;
  {
    Running<TunnelServer> server(setup.Server);
    REQUIRE(server.Started);
    fingerprint = server.Get().GetFingerprint();
    CHECK(fingerprint.size() == 64);
  }
#ifndef _WIN32
  CHECK(
      std::filesystem::status(setup.Certificate.KeyFile).permissions() ==
      (std::filesystem::perms::owner_read | std::filesystem::perms::owner_write));
#endif
  setup.Client.Fingerprint = fingerprint;
  RunningTunnel tunnel(setup);
  CHECK(tunnel.Server.Get().GetFingerprint() == fingerprint);
}
