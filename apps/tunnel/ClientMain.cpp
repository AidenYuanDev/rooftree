/*
 * This file is part of Rooftree, under the GNU GPL, version 3 or later: see COPYING.
 *
 * tunnel_client: the end of the tunnel in the private network.
 *
 *   tunnel_client [tunnel_client.yaml]            runs it, until SIGINT or SIGTERM
 *   tunnel_client install [tunnel_client.yaml]    Windows: as a service, started with the system
 *   tunnel_client uninstall                       Windows: takes the service away
 *
 * On Linux systemd starts it: deploy/tunnel-client.service.
 */

#include "Config.h"
#include "IoContext.h"
#include "Log.h"
#include "TunnelClient.h"
#include "WindowsService.h"

#include <boost/asio/signal_set.hpp>

#include <print>
#include <string>

namespace {
using SignalSet = boost::asio::basic_signal_set<Rooftree::Asio::IoContextExecutor>;

// Until stopped: by a signal, or by ioContext running a post of Stop's
int RunClient(std::string const& configFile, Rooftree::Asio::IoContext& ioContext) {
  if (Rooftree::Result<> loaded = sConfigMgr->LoadFile(configFile); !loaded) {
    std::print(stderr, "Could not load {}: {}\n", configFile, loaded.error());
    return 1;
  }
  sLog->LoadFromConfig();

  auto settings = Tunnel::ReadClientSettings(*sConfigMgr->GetConfig());
  if (!settings) {
    RT_LOG_ERROR("tunnel", "{}: {}", configFile, settings.error());
    return 1;
  }

  Tunnel::TunnelClient client(ioContext, std::move(*settings));
  if (Rooftree::Result<> started = client.Start(); !started) {
    RT_LOG_ERROR("tunnel", "{}", started.error());
    return 1;
  }

  SignalSet signals(ioContext, SIGINT, SIGTERM);
  signals.async_wait([&](boost::system::error_code const& error, int) {
    if (!error)
      ioContext.stop();
  });
  ioContext.run();
  RT_LOG_INFO("tunnel", "Stopping");
  client.Stop();
  return 0;
}
}  // namespace

int main(int argc, char** argv) {
  std::string command = argc > 1 ? argv[1] : "";
  std::string configFile = argc > 2 ? argv[2] : "tunnel_client.yaml";
  Rooftree::Result<> done;
  if (command == "install") {
    done = Tunnel::InstallService(configFile);
  } else if (command == "uninstall") {
    done = Tunnel::UninstallService();
  } else if (command == "service") {
    // What the installed service is started with
    done = Tunnel::RunAsService(configFile, RunClient);
  } else {
    Rooftree::Asio::IoContext ioContext(1);
    return RunClient(command.empty() ? configFile : command, ioContext);
  }

  if (!done) {
    std::print(stderr, "{}\n", done.error());
    return 1;
  }
  return 0;
}
