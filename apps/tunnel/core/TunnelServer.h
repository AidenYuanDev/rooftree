/*
 * This file is part of Rooftree, under the GNU GPL, version 3 or later: see COPYING.
 *
 * The public end: clients log in on the control port and say which of its ports they want; whoever
 * connects to one of those is passed on to that client.
 *
 *   TunnelServer server(ioContext, settings);
 *   if (Result<> started = server.Start(); !started) ...
 *   ioContext.run();        // one thread, everything happens on it
 *   server.Stop();          // on that thread, or once run() returned
 *
 * A client may open the ports its account lists, nothing else, and only the addresses of AllowFrom
 * get through to them. One that logs in again replaces its older connection, which is most likely
 * dead.
 */

#pragma once

#include "ConnectionLimiter.h"
#include "IoContext.h"
#include "Link.h"
#include "TunnelConfig.h"

#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/ssl/context.hpp>

#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

namespace Tunnel {
class ServerSession;

using Acceptor =
    boost::asio::basic_socket_acceptor<boost::asio::ip::tcp, Rooftree::Asio::IoContextExecutor>;

// An account and what lasts longer than one login of it
struct ClientState {
  ClientAccount Account;
  std::shared_ptr<RateLimiter> ToVisitors;
  std::shared_ptr<RateLimiter> FromVisitors;
  std::shared_ptr<ServerSession> Session;  // logged in now
};

class TunnelServer {
 public:
  TunnelServer(Rooftree::Asio::IoContext& ioContext, ServerSettings settings);
  TunnelServer(TunnelServer const&) = delete;
  TunnelServer& operator=(TunnelServer const&) = delete;
  ~TunnelServer();

  // Makes a certificate if neither of its files is there
  Rooftree::Result<> Start();
  void Stop();

  // For the clients' config, once started
  std::string const& GetFingerprint() const { return _fingerprint; }
  ServerSettings const& GetSettings() const { return _settings; }

 private:
  friend class ServerSession;

  // Connections that haven't logged in, all together and from one address
  static constexpr std::size_t MaxAnonymous = 64;
  static constexpr uint32 MaxPerAddress = 16;

  Rooftree::Detached AcceptLoop();
  // nullptr: no such client, or not its token
  ClientState* FindClient(AuthRequest const& request);

  Rooftree::Asio::IoContext& _ioContext;
  ServerSettings _settings;
  std::shared_ptr<boost::asio::ssl::context> _tls;
  std::string _fingerprint;
  std::shared_ptr<Acceptor> _acceptor;
  Rooftree::Net::ConnectionLimiter _limiter;
  std::map<std::string, ClientState> _clients;
  std::set<std::shared_ptr<Link>> _links;  // all that are open
  bool _stopped = false;
};
}  // namespace Tunnel
