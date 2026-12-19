/*
 * This file is part of Rooftree, under the GNU GPL, version 3 or later: see COPYING.
 *
 * Who may use the console's socket (ConsoleSocket.h): the file is its owner's only, and the program
 * at the other end has to be the same user's or an administrator's. Modes and SO_PEERCRED on Unix,
 * access control lists and the peer's process on Windows.
 */

#pragma once

#include "Result.h"

#include <boost/asio/local/stream_protocol.hpp>

#include <string>

namespace Rooftree::Server {
enum class SocketFile { None, Socket, SomethingElse };
SocketFile FindSocketFile(std::string const& path);
void RemoveSocketFile(std::string const& path);

// For its owner only (0600). On Windows the system and the administrators too, whom nothing keeps out
Rooftree::Result<> RestrictSocketFile(std::string const& path);

struct SocketPeer {
  bool Allowed = false;
  std::string Name;  // "uid 1000", "process 4711"
};
SocketPeer GetSocketPeer(boost::asio::local::stream_protocol::socket& socket);
}  // namespace Rooftree::Server
