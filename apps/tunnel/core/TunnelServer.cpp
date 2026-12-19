/*
 * This file is part of Rooftree, under the GNU GPL, version 3 or later: see COPYING.
 */

#include "TunnelServer.h"

#include "AsyncAcceptor.h"
#include "Log.h"
#include "SslContext.h"
#include "Util.h"

#include <algorithm>
#include <filesystem>

namespace Tunnel {
namespace {
// Accepting failed (too many open files): not again at once
constexpr Milliseconds AcceptRetryDelay = 100ms;
constexpr std::size_t MaxForwards = 256;

double ToMB(uint64 bytes) {
  return double(bytes) / (1024 * 1024);
}
}  // namespace

// A public port of one client, as long as its session
class PublicPort : public std::enable_shared_from_this<PublicPort> {
 public:
  PublicPort(
      Rooftree::Asio::IoContext& ioContext,
      ServerSession& session,
      uint32 id,
      std::string name,
      uint16 port)
      : _ioContext(ioContext),
        _acceptor(ioContext),
        _pause(ioContext),
        _session(&session),
        _id(id),
        _name(std::move(name)),
        _port(port) {}

  Rooftree::Result<> Open(std::string const& bindIp) {
    Rooftree::Result<> listening =
        Rooftree::Net::OpenListener(_acceptor, {Rooftree::Net::make_address(bindIp), _port});
    if (listening)
      AcceptLoop(shared_from_this());
    return listening;
  }

  void Close() {
    _session = nullptr;
    boost::system::error_code ignored;
    _acceptor.close(ignored);
    _pause.cancel();
  }

  uint32 GetId() const { return _id; }
  std::string const& GetName() const { return _name; }
  uint16 GetPort() const { return _port; }
  std::shared_ptr<Traffic> const& GetTraffic() const { return _traffic; }

 private:
  static Rooftree::Detached AcceptLoop(std::shared_ptr<PublicPort> self);

  Rooftree::Asio::IoContext& _ioContext;
  Acceptor _acceptor;
  Rooftree::Asio::DeadlineTimer _pause;
  ServerSession* _session;  // nullptr: closed
  uint32 _id;
  std::string _name;
  uint16 _port;
  std::shared_ptr<Traffic> _traffic = std::make_shared<Traffic>();
};

class ServerSession final : public Link {
 public:
  ServerSession(
      TunnelServer& server,
      TcpSocket&& socket,
      std::string peer,
      std::shared_ptr<void> ticket)
      : Link(server._ioContext, std::move(socket), server._tls, server._settings.Link),
        _server(server),
        _peer(std::move(peer)),
        _ticket(std::move(ticket)) {}

  void OnVisitor(PublicPort const& port, TcpSocket&& socket) {
    boost::system::error_code error;
    auto visitor = socket.remote_endpoint(error);
    if (error)
      return;  // gone already
    auto const& allowed = _client->Account.AllowFrom;
    if (!allowed.empty() && std::ranges::none_of(allowed, [&](AddressRange const& range) {
          return range.Contains(visitor.address());
        })) {
      RT_LOG_INFO(
          "tunnel", "{}: {} may not connect to {}", _client->Account.Name, visitor.address(),
          port.GetName());
      return;
    }
    if (GetRelayCount() >= _client->Account.MaxConnections) {
      RT_LOG_WARN(
          "tunnel", "{}: {} connections open already, {} refused", _client->Account.Name,
          GetRelayCount(), visitor.address());
      return;
    }

    do {
      ++_lastStream;
    } while (HasRelay(_lastStream));
    std::string from = visitor.address().to_string() + ":" + std::to_string(visitor.port());
    RT_LOG_DEBUG("tunnel", "{}: {} connects to {}", _client->Account.Name, from, port.GetName());
    std::string payload;
    AppendUInt32(payload, port.GetId());
    payload += from;
    Send(FrameType::Connect, _lastStream, payload);
    AddRelay(
        _lastStream, {.Counters = port.GetTraffic(),
                      .ToLink = _client->FromVisitors,
                      .ToSocket = _client->ToVisitors})
        ->Start(std::move(socket));
  }

 private:
  Rooftree::Result<> OnFrame(Frame const& frame) override {
    if (!IsReady()) {
      if (frame.Type != FrameType::Auth)
        return std::unexpected("not logged in");
      LogIn(frame);
      return {};
    }
    if (frame.Type != FrameType::Listen)
      return std::unexpected("protocol error: unexpected frame");

    Rooftree::Result<> listening = Listen(frame);
    Send(FrameType::ListenResult, frame.Stream, listening ? std::string() : listening.error());
    return {};
  }

  void LogIn(Frame const& frame) {
    Optional<AuthRequest> request = ReadAuth(frame.Payload);
    std::string refusal;
    ClientState* client = nullptr;
    if (!request || request->Version != ProtocolVersion)
      refusal = "this server speaks version " + std::to_string(ProtocolVersion);
    else if (client = _server.FindClient(*request); !client)
      refusal = "unknown client or wrong token";
    if (!refusal.empty()) {
      RT_LOG_WARN("tunnel", "{} refused: {}", _peer, refusal);
      Send(FrameType::AuthResult, 0, refusal);
      CloseAfterSending(refusal);
      return;
    }

    if (std::shared_ptr<ServerSession> older = client->Session)
      older->Close("the client logged in again from " + _peer);
    _client = client;
    _client->Session = std::static_pointer_cast<ServerSession>(shared_from_this());
    SetReady();
    Send(FrameType::AuthResult, 0);
    RT_LOG_INFO("tunnel", "{} logged in from {}", _client->Account.Name, _peer);
  }

  Rooftree::Result<> Listen(Frame const& frame) {
    std::string_view payload = frame.Payload;
    Optional<uint16> port = TakeUInt16(payload);
    if (!port)
      return std::unexpected("protocol error");
    std::string name(payload.substr(0, MaxNameSize));
    if (std::ranges::none_of(_client->Account.Ports, [&](PortRange const& range) {
          return range.Contains(*port);
        })) {
      RT_LOG_WARN("tunnel", "{}: may not open port {}", _client->Account.Name, *port);
      return std::unexpected("this client may not open port " + std::to_string(*port));
    }
    if (auto open = _ports.find(frame.Stream); open != _ports.end()) {
      if (open->second->GetPort() == *port)
        return {};  // asked again before the answer arrived
      return std::unexpected("this forward has another port already");
    }
    if (_ports.size() >= MaxForwards)
      return std::unexpected("too many forwards");

    auto opened = std::make_shared<PublicPort>(GetIoContext(), *this, frame.Stream, name, *port);
    if (Rooftree::Result<> result = opened->Open(_server._settings.PublicBindIp); !result) {
      RT_LOG_WARN(
          "tunnel", "{}: can't listen on port {}: {}", _client->Account.Name, *port,
          result.error());
      return result;
    }
    _ports.emplace(frame.Stream, opened);
    RT_LOG_INFO("tunnel", "{}: {} on port {}", _client->Account.Name, name, *port);
    return {};
  }

  void OnHeartbeat() override {
    if (++_heartbeats % 60 != 0)
      return;
    for (auto const& [id, port] : _ports)
      LogTraffic(*port);
  }

  void OnClosed(std::string const& reason) override {
    for (auto const& [id, port] : _ports) {
      port->Close();
      LogTraffic(*port);
    }
    _ports.clear();
    if (_client) {
      RT_LOG_INFO("tunnel", "{} is gone: {}", _client->Account.Name, reason);
      if (_client->Session.get() == this)
        _client->Session = nullptr;
    } else {
      RT_LOG_DEBUG("tunnel", "{} without a login closed: {}", _peer, reason);
    }
    _server._links.erase(shared_from_this());
  }

  // What it carried since the login
  void LogTraffic(PublicPort const& port) const {
    Traffic const& traffic = *port.GetTraffic();
    if (!traffic.Connections)
      return;
    RT_LOG_INFO(
        "tunnel", "{}: {}: {} connections, {} open, {:.1f} MB from visitors, {:.1f} MB to them",
        _client->Account.Name, port.GetName(), traffic.Connections, traffic.Open,
        ToMB(traffic.BytesToLink), ToMB(traffic.BytesToSocket));
  }

  TunnelServer& _server;
  std::string _peer;
  std::shared_ptr<void> _ticket;
  ClientState* _client = nullptr;  // once logged in
  std::map<uint32, std::shared_ptr<PublicPort>> _ports;
  uint32 _lastStream = 0;
  uint32 _heartbeats = 0;
};

Rooftree::Detached PublicPort::AcceptLoop(std::shared_ptr<PublicPort> self) {
  while (self->_session) {
    auto [error, socket] =
        co_await Rooftree::Await<boost::system::error_code, Link::TcpSocket>([&](auto done) {
          self->_acceptor.async_accept(self->_ioContext.get_executor(), std::move(done));
        });
    if (!self->_session)
      co_return;
    if (!error) {
      self->_session->OnVisitor(*self, std::move(socket));
      continue;
    }
    self->_pause.expires_after(AcceptRetryDelay);
    co_await Rooftree::Await<boost::system::error_code>([&](auto done) {
      self->_pause.async_wait(std::move(done));
    });
  }
}

TunnelServer::TunnelServer(Rooftree::Asio::IoContext& ioContext, ServerSettings settings)
    : _ioContext(ioContext), _settings(std::move(settings)) {
  _limiter.SetLimit(MaxPerAddress);
  for (ClientAccount const& account : _settings.Clients) {
    _clients.emplace(
        account.Name, ClientState{
                          .Account = account,
                          .ToVisitors = std::make_shared<RateLimiter>(account.MaxBytesPerSecond),
                          .FromVisitors = std::make_shared<RateLimiter>(account.MaxBytesPerSecond),
                          .Session = nullptr});
  }
}

TunnelServer::~TunnelServer() {
  Stop();
}

Rooftree::Result<> TunnelServer::Start() {
  std::string const& certificate = _settings.CertificateFile;
  std::string const& key = _settings.PrivateKeyFile;
  if (!std::filesystem::exists(certificate) && !std::filesystem::exists(key)) {
    RT_LOG_INFO("tunnel", "Making a certificate: {} and its key {}", certificate, key);
    Rooftree::Result<> made =
        Rooftree::Net::CreateSelfSignedCertificate(certificate, key, "tunnel");
    if (!made)
      return made;
  }
  auto tls = Rooftree::Net::CreateServerSslContext(certificate, key);
  if (!tls)
    return std::unexpected(tls.error());
  _tls = std::move(*tls);
  _fingerprint = Rooftree::Net::GetCertificateFingerprint(*_tls);

  _acceptor = std::make_shared<Acceptor>(_ioContext);
  Rooftree::Result<> listening = Rooftree::Net::OpenListener(
      *_acceptor, {Rooftree::Net::make_address(_settings.BindIp), _settings.Port});
  if (!listening) {
    return std::unexpected(
        "can't listen on " + _settings.BindIp + ":" + std::to_string(_settings.Port) + ": " +
        listening.error());
  }
  AcceptLoop();
  return {};
}

void TunnelServer::Stop() {
  if (std::exchange(_stopped, true))
    return;
  if (_acceptor) {
    boost::system::error_code ignored;
    _acceptor->close(ignored);
  }
  while (!_links.empty()) {
    std::shared_ptr<Link> link = *_links.begin();
    link->Close("the server stops");
  }
}

Rooftree::Detached TunnelServer::AcceptLoop() {
  std::shared_ptr<Acceptor> acceptor = _acceptor;
  auto pause = std::make_shared<Rooftree::Asio::DeadlineTimer>(_ioContext);
  while (acceptor->is_open()) {
    auto [error, socket] = co_await Rooftree::Await<boost::system::error_code, Link::TcpSocket>(
        [&](auto done) { acceptor->async_accept(_ioContext.get_executor(), std::move(done)); });
    // Not this from here on if it closed: the server may be gone
    if (!acceptor->is_open())
      co_return;
    if (error) {
      pause->expires_after(AcceptRetryDelay);
      co_await Rooftree::Await<boost::system::error_code>([&](auto done) {
        pause->async_wait(std::move(done));
      });
      continue;
    }

    auto peer = socket.remote_endpoint(error);
    std::shared_ptr<void> ticket;
    auto anonymous =
        std::size_t(std::ranges::count_if(_links, [](std::shared_ptr<Link> const& link) {
          return !link->IsReady();
        }));
    if (error || anonymous >= MaxAnonymous || !_limiter.TryAcquire(peer.address(), ticket))
      continue;
    auto session = std::make_shared<ServerSession>(
        *this, std::move(socket), peer.address().to_string(), std::move(ticket));
    _links.insert(session);
    session->Start(boost::asio::ssl::stream_base::server);
  }
}

ClientState* TunnelServer::FindClient(AuthRequest const& request) {
  auto found = _clients.find(request.Name);
  std::string hash = HashToken(request.Token);
  // Hashed first: how far two hashes agree tells nothing about the token
  if (found == _clients.end() || !Rooftree::StringEqualI(found->second.Account.TokenSha256, hash))
    return nullptr;
  return &found->second;
}
}  // namespace Tunnel
