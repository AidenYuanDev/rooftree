/*
 * This file is part of Rooftree, under the GNU GPL, version 3 or later: see COPYING.
 *
 * One end of a tunnel: the TLS connection between client and server, and the streams in it (a Relay
 * each). ServerSession and ClientSession derive from it, for their own ends of the login and the
 * forwards.
 *
 * Sending takes turns: a frame of at most 16 KB for every relay with something to send, then the
 * next round. So a download running at full speed delays a key typed over SSH by one round, not by
 * everything it has read ahead. The control frames (login, resets, windows) go before all of them.
 *
 * A Ping every Heartbeat each way; when nothing came for three of them the connection is dead and
 * closes, which a broken network alone wouldn't tell for a long time.
 *
 * Everything runs on the io_context's only thread. The coroutines keep the Link until it closed.
 */

#pragma once

#include "DeadlineTimer.h"
#include "Event.h"
#include "Protocol.h"
#include "Relay.h"
#include "Result.h"
#include "Socket.h"

#include <boost/asio/ssl/context.hpp>
#include <boost/asio/ssl/stream.hpp>

#include <deque>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>

namespace Tunnel {
struct LinkSettings {
  // For the TLS handshake and the login together
  Milliseconds LoginTimeout = 10s;
  Milliseconds Heartbeat = 10s;
  // A connection closed by one side, with nothing from the other one for so long
  Milliseconds AbandonedTimeout = 5min;
};

class Link : public std::enable_shared_from_this<Link> {
 public:
  using TcpSocket = Rooftree::Net::IoContextTcpSocket;

  Link(
      Rooftree::Asio::IoContext& ioContext,
      TcpSocket&& socket,
      std::shared_ptr<boost::asio::ssl::context> tls,
      LinkSettings const& settings);
  Link(Link const&) = delete;
  Link& operator=(Link const&) = delete;
  virtual ~Link() = default;

  void Start(boost::asio::ssl::stream_base::handshake_type side);
  // At once; every relay breaks. OnClosed is called, once
  void Close(std::string const& reason);
  bool IsClosed() const { return _closed; }
  // Logged in
  bool IsReady() const { return _ready; }
  std::size_t GetRelayCount() const { return _relays.size(); }

  // The relays'
  void QueueRelay(std::shared_ptr<Relay> const& relay);
  void RemoveIfDone(std::shared_ptr<Relay> const& relay);
  void ResetRelay(std::shared_ptr<Relay> const& relay, std::string_view reason);
  void SendWindow(uint32 stream, uint32 bytes);

 protected:
  // An error closes the connection, it is the reason
  virtual Rooftree::Result<> OnHandshake() { return {}; }
  // The frames that aren't a relay's
  virtual Rooftree::Result<> OnFrame(Frame const& frame) = 0;
  virtual void OnHeartbeat() {}
  virtual void OnClosed(std::string const& reason) = 0;

  void SetReady() { _ready = true; }
  void Send(FrameType type, uint32 stream, std::string_view payload = {});
  // Once what was sent is written
  void CloseAfterSending(std::string reason);

  std::shared_ptr<Relay> AddRelay(uint32 id, RelaySettings settings);
  bool HasRelay(uint32 id) const { return _relays.contains(id); }

  Rooftree::Asio::IoContext& GetIoContext() { return _ioContext; }
  boost::asio::ssl::stream<TcpSocket>& GetStream() { return _stream; }

 private:
  // Written at once, of the relays'
  static constexpr std::size_t BatchSize = 64 * 1024;

  static Rooftree::Detached ReadLoop(
      std::shared_ptr<Link> self,
      boost::asio::ssl::stream_base::handshake_type side);
  static Rooftree::Detached WriteLoop(std::shared_ptr<Link> self);
  static Rooftree::Detached WatchLoop(std::shared_ptr<Link> self);

  Rooftree::Result<> HandleFrame(Frame const& frame);
  void FillBatch(std::string& batch);
  // abort: the socket's peer sees a broken connection
  void RemoveRelay(std::shared_ptr<Relay> relay, bool abort);

  Rooftree::Asio::IoContext& _ioContext;
  std::shared_ptr<boost::asio::ssl::context> _tls;
  boost::asio::ssl::stream<TcpSocket> _stream;
  LinkSettings _settings;

  std::unordered_map<uint32, std::shared_ptr<Relay>> _relays;
  std::string _control;                         // frames to send first
  std::deque<std::shared_ptr<Relay>> _waiting;  // with something to send, each once
  Event _writeEvent;
  Rooftree::Asio::DeadlineTimer _watchTimer;
  TimePoint _lastRead;
  std::string _closeReason;  // set: close once everything is written
  bool _ready = false;
  bool _closed = false;
};
}  // namespace Tunnel
