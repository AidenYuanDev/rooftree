/*
 * This file is part of Rooftree, under the GNU GPL, version 3 or later: see COPYING.
 *
 * A TCP connection to somewhere else: a name or an address, a port, and how long it may take.
 *
 *   AsyncConnect(ioContext, "example.com", 443, 10s, [](Result<IoContextTcpSocket> socket) {
 *     if (!socket)
 *       RT_LOG_ERROR("app", "{}", socket.error());   // which step failed, and why
 *   });
 *
 * or from a coroutine (Task.h):
 *
 *   auto [socket] = co_await Await<Result<IoContextTcpSocket>>(
 *       [&](auto done) { AsyncConnect(ioContext, host, port, 10s, std::move(done)); });
 *
 * A name's addresses are tried one after the other, each with its share of the time left: one that
 * never answers (IPv6 without a route) doesn't use up all of it. done is called once, on the
 * io_context and never from inside AsyncConnect; or destroyed with the io_context.
 */

#pragma once

#include "Duration.h"
#include "IoContext.h"
#include "Result.h"
#include "Socket.h"

#include <functional>
#include <string>

namespace Rooftree::Net {
using ConnectCallback = std::move_only_function<void(Result<IoContextTcpSocket>)>;

void AsyncConnect(
    Asio::IoContext& ioContext,
    std::string host,
    uint16 port,
    Milliseconds timeout,
    ConnectCallback done);
}  // namespace Rooftree::Net
