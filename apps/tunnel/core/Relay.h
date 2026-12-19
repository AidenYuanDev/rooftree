/*
 * This file is part of Rooftree, under the GNU GPL, version 3 or later: see COPYING.
 *
 * One forwarded connection at one end of the tunnel: between a TCP socket (the visitor's at the
 * server, the target's at the client) and a stream of the Link.
 *
 *   socket --ReadLoop--> _outgoing --Link, in turns--> tunnel
 *   socket <--WriteLoop-- _incoming <--OnData--------- tunnel
 *
 * Nothing is dropped and nothing piles up when one side is slower: the socket isn't read while
 * _outgoing is full or the window is used up, and the window is given back only as fast as the
 * socket takes the data (Window frames). TCP then holds back whoever sends too fast.
 *
 * Each direction ends on its own: an end of stream read from the socket goes through the tunnel
 * after the data before it (End) and comes out as one. When both are through, the relay is done. A
 * connection that breaks, or a target that can't be reached, resets the other side too.
 *
 * On the io_context's only thread. The two coroutines keep the relay; the Link does until it is
 * done. After Detach there is no Link, the coroutines end at the next step.
 */

#pragma once

#include "Define.h"
#include "Event.h"
#include "Protocol.h"
#include "RateLimiter.h"
#include "Socket.h"

#include <deque>
#include <memory>
#include <string>
#include <string_view>

namespace Tunnel {
class Link;

// What went through a forward
struct Traffic {
  uint64 BytesToLink = 0;
  uint64 BytesToSocket = 0;
  uint64 Connections = 0;
  uint32 Open = 0;
};

struct RelaySettings {
  std::shared_ptr<Traffic> Counters;
  // Of the bytes going each way, empty: none
  std::shared_ptr<RateLimiter> ToLink;
  std::shared_ptr<RateLimiter> ToSocket;
};

class Relay : public std::enable_shared_from_this<Relay> {
 public:
  using Socket = Rooftree::Net::IoContextTcpSocket;

  Relay(Rooftree::Asio::IoContext& ioContext, Link& link, uint32 id, RelaySettings settings);
  Relay(Relay const&) = delete;
  Relay& operator=(Relay const&) = delete;
  ~Relay();

  uint32 GetId() const { return _id; }
  bool IsAttached() const { return _link != nullptr; }

  // Once there is a connection; what came through the tunnel before is kept for it
  void Start(Socket&& socket);

  // The Link's. False: more than the window allowed
  bool OnData(std::string_view data);
  void OnEnd();
  bool OnWindow(uint32 bytes);

  bool HasFrames() const { return !_outgoing.empty() || (_localEnd && !_sentEnd); }
  // The next of what waits to be sent
  void TakeFrame(std::string& out);
  // Nothing more to send or receive
  bool IsDone() const { return _sentEnd && _wroteEnd; }
  // One direction ended, and nothing came in the other one for so long: whoever is left is gone
  bool IsAbandoned(TimePoint now, Milliseconds after) const {
    return (_sentEnd || _remoteEnd) && now - _lastActive > after;
  }

  // From the Link: the relay ends. abort: the socket's peer sees a broken connection
  void Detach(bool abort);

 private:
  // Read ahead of the tunnel
  static constexpr std::size_t MaxOutgoing = 64 * 1024;
  static constexpr std::size_t MaxWrite = 64 * 1024;

  static Rooftree::Detached ReadLoop(std::shared_ptr<Relay> self);
  static Rooftree::Detached WriteLoop(std::shared_ptr<Relay> self);

  uint32 const _id;
  Link* _link;
  RelaySettings _settings;
  Socket _socket;

  std::string _outgoing;  // read, not sent
  uint32 _sendWindow = WindowSize;
  Event _readEvent;  // _outgoing has room, or the window has
  Rooftree::Asio::DeadlineTimer _readPause;

  std::deque<std::string> _incoming;  // received, not written
  uint32 _receiveWindow = WindowSize;
  uint32 _written = 0;  // not given back to the sender yet
  Event _writeEvent;
  Rooftree::Asio::DeadlineTimer _writePause;

  bool _localEnd = false;   // the socket's peer sends no more
  bool _sentEnd = false;    // and the tunnel knows
  bool _remoteEnd = false;  // the tunnel's other side sends no more
  bool _wroteEnd = false;   // and the socket's peer knows
  TimePoint _lastActive;
};

// Small writes at once, and a peer that vanished (no power, no network) is noticed in minutes
void SetTunnelOptions(Relay::Socket& socket);
}  // namespace Tunnel
