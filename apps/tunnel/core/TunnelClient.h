/*
 * This file is part of Rooftree, under the GNU GPL, version 3 or later: see COPYING.
 *
 * The end in the private network: connects to the server, logs in, asks for its forwards' ports and
 * connects a visitor of one of them to its target. When the connection is lost it starts over,
 * after a wait that doubles up to MaxRetryDelay.
 *
 *   TunnelClient client(ioContext, settings);
 *   if (Result<> started = client.Start(); !started) ...
 *   ioContext.run();        // one thread, everything happens on it
 *   client.Stop();          // on that thread, or once run() returned
 *
 * The server proves who it is before the token is sent: by the fingerprint in the settings, or by a
 * certificate for its name from an authority the system (or CaFile) trusts.
 */

#pragma once

#include "IoContext.h"
#include "Link.h"
#include "TunnelConfig.h"

#include <boost/asio/ssl/context.hpp>

#include <atomic>
#include <memory>
#include <string>

namespace Tunnel {
class ClientSession;

class TunnelClient {
 public:
  TunnelClient(Rooftree::Asio::IoContext& ioContext, ClientSettings settings);
  TunnelClient(TunnelClient const&) = delete;
  TunnelClient& operator=(TunnelClient const&) = delete;
  ~TunnelClient();

  Rooftree::Result<> Start();
  void Stop();

  // Any thread. The forwards the server listens for now
  uint32 GetListeningCount() const { return _state->Listening; }

 private:
  friend class ClientSession;

  // What the coroutine and the sessions use: they may be destroyed after the client
  struct State {
    State(Rooftree::Asio::IoContext& ioContext, ClientSettings settings)
        : IoContext(ioContext),
          Settings(std::move(settings)),
          SessionClosed(ioContext),
          RetryTimer(ioContext) {}

    Rooftree::Asio::IoContext& IoContext;
    ClientSettings Settings;
    std::shared_ptr<boost::asio::ssl::context> Tls;
    std::shared_ptr<ClientSession> Session;
    Event SessionClosed;
    Rooftree::Asio::DeadlineTimer RetryTimer;
    std::atomic<uint32> Listening = 0;
    bool LoggedIn = false;  // since the last connect
    bool Stopped = false;
  };

  static Rooftree::Detached Run(std::shared_ptr<State> state);

  std::shared_ptr<State> _state;
};
}  // namespace Tunnel
