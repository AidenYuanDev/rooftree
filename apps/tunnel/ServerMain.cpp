/*
 * This file is part of Rooftree, under the GNU GPL, version 3 or later: see COPYING.
 *
 * tunnel_server: the public end of the tunnel, on a machine everybody can reach.
 *
 *   tunnel_server [tunnel_server.yaml]   runs it, until SIGINT or SIGTERM
 *   tunnel_server token                  a new token for a client, and its hash for the config
 */

#include "Config.h"
#include "IoContext.h"
#include "Log.h"
#include "TunnelServer.h"

#include <boost/asio/signal_set.hpp>

#include <print>
#include <string>

namespace {
using SignalSet = boost::asio::basic_signal_set<Rooftree::Asio::IoContextExecutor>;
}

int main(int argc, char** argv) {
  std::string argument = argc > 1 ? argv[1] : "tunnel_server.yaml";
  if (argument == "token") {
    std::string token = Tunnel::MakeToken();
    std::print(
        "Token:       {}   (the client's config)\nTokenSha256: {}   (the server's config)\n", token,
        Tunnel::HashToken(token));
    return 0;
  }

  if (Rooftree::Result<> loaded = sConfigMgr->LoadFile(argument); !loaded) {
    std::print(stderr, "Could not load {}: {}\n", argument, loaded.error());
    return 1;
  }
  sLog->LoadFromConfig();

  auto settings = Tunnel::ReadServerSettings(*sConfigMgr->GetConfig());
  if (!settings) {
    RT_LOG_ERROR("tunnel", "{}: {}", argument, settings.error());
    return 1;
  }

  Rooftree::Asio::IoContext ioContext(1);
  Tunnel::TunnelServer server(ioContext, std::move(*settings));
  if (Rooftree::Result<> started = server.Start(); !started) {
    RT_LOG_ERROR("tunnel", "{}", started.error());
    return 1;
  }

  SignalSet signals(ioContext, SIGINT, SIGTERM);
  signals.async_wait([&](boost::system::error_code const& error, int) {
    if (error)
      return;
    RT_LOG_INFO("tunnel", "Stopping");
    server.Stop();
    ioContext.stop();
  });

  RT_LOG_INFO(
      "tunnel", "Waiting for clients on {}:{}, Ctrl+C to stop", server.GetSettings().BindIp,
      server.GetSettings().Port);
  RT_LOG_INFO("tunnel", "Fingerprint for the clients: {}", server.GetFingerprint());
  ioContext.run();
  return 0;
}
