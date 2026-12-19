/*
 * This file is part of Rooftree, under the GNU GPL, version 3 or later: see COPYING.
 *
 * tunnel_client as a Windows service: it starts with the system, without anybody logged in, and is
 * started again if it crashes. Elsewhere these only say that it is systemd's job.
 *
 * The service runs as LocalService, an account with few rights. Its current directory is the config
 * file's, so a log file's relative path is beside it.
 */

#pragma once

#include "IoContext.h"
#include "Result.h"

#include <functional>
#include <string>

namespace Tunnel {
// Both need an administrator. Installing starts it as well
Rooftree::Result<> InstallService(std::string const& configFile);
Rooftree::Result<> UninstallService();

// For the process the system starts: runs until the service is stopped, which stops ioContext. The
// error says why it isn't one
using ServiceMain = int (*)(std::string const& configFile, Rooftree::Asio::IoContext& ioContext);
Rooftree::Result<> RunAsService(std::string const& configFile, ServiceMain run);
}  // namespace Tunnel
