/*
 * This file is part of Rooftree, under the GNU GPL, version 3 or later: see COPYING.
 */

#include "TunnelClient.h"

#include "Log.h"
#include "Random.h"
#include "SslContext.h"
#include "TcpConnector.h"
#include "Util.h"

#include <boost/asio/ssl/host_name_verification.hpp>

#include <algorithm>
#include <vector>

namespace Tunnel {
class ClientSession final : public Link {
 public:
  using State = TunnelClient::State;

  ClientSession(std::shared_ptr<State> state, TcpSocket&& socket)
      : Link(state->IoContext, std::move(socket), state->Tls, state->Settings.Link),
        _state(std::move(state)),
        _listening(_state->Settings.Forwards.size()),
        _errors(_state->Settings.Forwards.size()) {
    ClientSettings const& settings = _state->Settings;
    boost::system::error_code notAnAddress;
    boost::asio::ip::make_address(settings.Host, notAnAddress);
    if (notAnAddress)
      SSL_set_tlsext_host_name(GetStream().native_handle(), settings.Host.c_str());

    // With a fingerprint OnHandshake checks: whoever signed the certificate doesn't matter
    boost::system::error_code ignored;
    if (settings.Fingerprint.empty()) {
      GetStream().set_verify_mode(boost::asio::ssl::verify_peer, ignored);
      GetStream().set_verify_callback(
          boost::asio::ssl::host_name_verification(settings.Host), ignored);
    } else {
      GetStream().set_verify_mode(boost::asio::ssl::verify_none, ignored);
    }
  }

 private:
  Rooftree::Result<> OnHandshake() override {
    ClientSettings const& settings = _state->Settings;
    if (!settings.Fingerprint.empty()) {
      std::string fingerprint =
          Rooftree::Net::GetPeerCertificateFingerprint(GetStream().native_handle());
      if (!Rooftree::StringEqualI(fingerprint, settings.Fingerprint)) {
        return std::unexpected(
            "the server's certificate has another fingerprint: " + fingerprint +
            ". Either it was replaced, or this isn't the server");
      }
    }
    Send(FrameType::Auth, 0, MakeAuth(settings.Name, settings.Token));
    return {};
  }

  Rooftree::Result<> OnFrame(Frame const& frame) override {
    if (!IsReady()) {
      if (frame.Type != FrameType::AuthResult)
        return std::unexpected("protocol error: no answer to the login");
      if (!frame.Payload.empty())
        return std::unexpected("the server refused the login: " + std::string(frame.Payload));
      SetReady();
      _state->LoggedIn = true;
      RT_LOG_INFO("tunnel", "Logged in to {}", _state->Settings.Host);
      AskForPorts();
      return {};
    }
    if (frame.Type == FrameType::ListenResult)
      return OnListenResult(frame);
    if (frame.Type == FrameType::Connect)
      return OnConnect(frame);
    return std::unexpected("protocol error: unexpected frame");
  }

  // The ones the server doesn't listen for (yet): a port may become free
  void AskForPorts() {
    for (uint32 id = 0; id < _listening.size(); ++id) {
      if (_listening[id])
        continue;
      Forward const& forward = _state->Settings.Forwards[id];
      std::string payload;
      AppendUInt16(payload, forward.RemotePort);
      payload += forward.Name;
      Send(FrameType::Listen, id, payload);
    }
  }

  void OnHeartbeat() override { AskForPorts(); }

  Rooftree::Result<> OnListenResult(Frame const& frame) {
    if (frame.Stream >= _listening.size())
      return std::unexpected("protocol error: unknown forward");
    Forward const& forward = _state->Settings.Forwards[frame.Stream];
    if (_listening[frame.Stream])
      return {};  // asked twice
    std::string& lastError = _errors[frame.Stream];
    if (!frame.Payload.empty()) {
      if (lastError != frame.Payload) {
        lastError = frame.Payload;
        RT_LOG_ERROR(
            "tunnel", "{}: no port {} on the server: {}", forward.Name, forward.RemotePort,
            lastError);
      }
      return {};
    }
    ++_state->Listening;
    _listening[frame.Stream] = true;
    RT_LOG_INFO(
        "tunnel", "{}: {}:{} -> {}:{}", forward.Name, _state->Settings.Host, forward.RemotePort,
        forward.To.Host, forward.To.Port);
    return {};
  }

  Rooftree::Result<> OnConnect(Frame const& frame) {
    std::string_view visitor = frame.Payload;
    Optional<uint32> id = TakeUInt32(visitor);
    if (!id || *id >= _listening.size() || HasRelay(frame.Stream))
      return std::unexpected("protocol error: a wrong connect");

    Forward const& forward = _state->Settings.Forwards[*id];
    RT_LOG_INFO("tunnel", "{}: a connection from {}", forward.Name, visitor);
    std::shared_ptr<Relay> relay = AddRelay(
        frame.Stream,
        {.Counters = std::make_shared<Traffic>(), .ToLink = nullptr, .ToSocket = nullptr});
    Rooftree::Net::AsyncConnect(
        GetIoContext(), forward.To.Host, forward.To.Port, _state->Settings.ConnectTimeout,
        [self = shared_from_this(), relay,
         name = forward.Name](Rooftree::Result<TcpSocket> socket) {
          // Reset meanwhile, or the link closed
          if (!relay->IsAttached())
            return;
          if (!socket) {
            RT_LOG_WARN("tunnel", "{}: {}", name, socket.error());
            self->ResetRelay(relay, socket.error());
            return;
          }
          relay->Start(std::move(*socket));
        });
    return {};
  }

  void OnClosed(std::string const& reason) override {
    _state->Listening = 0;
    if (!_state->Stopped)
      RT_LOG_WARN("tunnel", "Not connected to {}: {}", _state->Settings.Host, reason);
    _state->Session = nullptr;
    _state->SessionClosed.Set();
  }

  std::shared_ptr<State> _state;
  std::vector<bool> _listening;      // by forward
  std::vector<std::string> _errors;  // logged already
};

TunnelClient::TunnelClient(Rooftree::Asio::IoContext& ioContext, ClientSettings settings)
    : _state(std::make_shared<State>(ioContext, std::move(settings))) {}

TunnelClient::~TunnelClient() {
  Stop();
}

Rooftree::Result<> TunnelClient::Start() {
  // With a fingerprint nobody's authorities are needed
  auto tls = Rooftree::Net::CreateClientSslContext(_state->Settings.CaFile);
  if (!tls)
    return std::unexpected(tls.error());
  _state->Tls = std::move(*tls);
  Run(_state);
  return {};
}

void TunnelClient::Stop() {
  if (std::exchange(_state->Stopped, true))
    return;
  _state->RetryTimer.cancel();
  if (std::shared_ptr<ClientSession> session = _state->Session)
    session->Close("the client stops");
}

Rooftree::Detached TunnelClient::Run(std::shared_ptr<State> state) {
  ClientSettings const& settings = state->Settings;
  Milliseconds delay = settings.MinRetryDelay;
  while (!state->Stopped) {
    state->LoggedIn = false;
    auto [socket] = co_await Rooftree::Await<Rooftree::Result<Link::TcpSocket>>([&](auto done) {
      Rooftree::Net::AsyncConnect(
          state->IoContext, settings.Host, settings.Port, settings.ConnectTimeout, std::move(done));
    });
    if (state->Stopped)
      co_return;
    if (socket) {
      state->Session = std::make_shared<ClientSession>(state, std::move(*socket));
      state->Session->Start(boost::asio::ssl::stream_base::client);
      while (state->Session)
        co_await state->SessionClosed.Wait();
      if (state->Stopped)
        co_return;
    } else {
      RT_LOG_WARN("tunnel", "{}", socket.error());
    }

    if (state->LoggedIn)
      delay = settings.MinRetryDelay;
    // Not all clients at once when the server comes back
    state->RetryTimer.expires_after(
        std::chrono::duration_cast<Milliseconds>(delay * double(frand(0.8f, 1.2f))));
    co_await Rooftree::Await<boost::system::error_code>([&](auto done) {
      state->RetryTimer.async_wait(std::move(done));
    });
    delay = std::min(delay * 2, settings.MaxRetryDelay);
  }
}
}  // namespace Tunnel
