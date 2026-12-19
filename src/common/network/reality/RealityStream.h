/*
 * This file is part of Rooftree, under the GNU GPL, version 3 or later: see COPYING.
 *
 * REALITY over a TCP socket, with the members Socket uses (Socket.h), and the server's side of the
 * handshake:
 *
 *   void Start() override {
 *     SetDeadline(60s);
 *     AcceptReality(*this, [](MySocket& socket) {
 *       socket.ClearDeadline();
 *       socket.StartReading();
 *     });
 *   }
 *
 * The context (RealityContext.h) says which side it is; a client's connects the TCP socket itself
 * and calls async_handshake. Nothing is read or written before the handshake.
 *
 * The TCP socket goes to the Go library with the handshake. What is left here is a Unix socket with
 * the plain text, so closing, waiting and timeouts work as on the TCP socket, but:
 *  - written is what that library took, not yet what is on the wire
 *  - options of TCP (no_delay) are set before the handshake, after it they are an error
 *  - strangers look like a handshake that goes on as long as they talk to the target. The deadline
 *    is what ends them, and clients that connect and say nothing
 */

#pragma once

#include "Log.h"
#include "RealityContext.h"
#include "Socket.h"
#include "Task.h"

#include <boost/asio/local/stream_protocol.hpp>

#include <memory>

namespace Rooftree::Net {
class RealityStream {
 public:
  using executor_type = IoContextTcpSocket::executor_type;

  RealityStream(IoContextTcpSocket&& socket, std::shared_ptr<RealityContext const> context)
      : _tcp(std::move(socket)),
        _plain(_tcp.get_executor()),
        _remote(_tcp.remote_endpoint()),
        _context(std::move(context)) {}

  executor_type get_executor() { return _plain.get_executor(); }
  bool is_open() const { return _tcp.is_open() || _plain.is_open(); }
  void close(boost::system::error_code& error) {
    OnSocket([&](auto& socket) { socket.close(error); });
  }
  void cancel(boost::system::error_code& error) {
    OnSocket([&](auto& socket) { socket.cancel(error); });
  }

  // The library sends TLS's close_notify and the TCP end of stream after what was written
  void shutdown(boost::asio::socket_base::shutdown_type what, boost::system::error_code& error) {
    OnSocket([&](auto& socket) { socket.shutdown(what, error); });
  }

  template <typename Buffers, typename Token>
  auto async_read_some(Buffers const& buffers, Token&& token) {
    return _plain.async_read_some(buffers, std::forward<Token>(token));
  }

  template <typename Buffers>
  std::size_t write_some(Buffers const& buffers, boost::system::error_code& error) {
    return _plain.write_some(buffers, error);
  }

  template <typename Token>
  auto async_wait(boost::asio::socket_base::wait_type type, Token&& token) {
    return _plain.async_wait(type, std::forward<Token>(token));
  }

  template <typename Option>
  void set_option(Option const& option, boost::system::error_code& error) {
    OnSocket([&](auto& socket) { socket.set_option(option, error); });
  }

  // Also once the TCP socket is the library's
  IoContextTcpSocket::endpoint_type remote_endpoint() const { return _remote; }

  // Once. A handshake that fails is an end of file: the reason stays in the library, which prints
  // it with REALITY_DEBUG=1 in the environment
  template <typename Token>
  auto async_handshake(Token&& token) {
    return boost::asio::async_initiate<Token, void(boost::system::error_code)>(
        [this](auto handler) {
          boost::system::error_code error;
          HandOver(error);
          if (error) {
            boost::asio::post(get_executor(), [handler = std::move(handler), error]() mutable {
              std::move(handler)(error);
            });
            return;
          }
          _plain.async_read_some(
              boost::asio::buffer(&_ready, 1),
              [handler = std::move(handler)](boost::system::error_code error, std::size_t) mutable {
                std::move(handler)(error);
              });
        },
        token);
  }

 private:
  using PlainSocket = boost::asio::
      basic_stream_socket<boost::asio::local::stream_protocol, Asio::IoContextExecutor>;

  // The TCP socket until the handshake, the plain one from then on
  template <typename Function>
  void OnSocket(Function&& function) {
    if (_tcp.is_open())
      function(_tcp);
    else
      function(_plain);
  }

  void HandOver(boost::system::error_code& error) {
    int tcp = _tcp.release(error);
    if (error)
      return;
    int plain = std::exchange(_context, nullptr)->StartHandshake(tcp);
    if (plain < 0) {
      error = boost::asio::error::connection_aborted;
      return;
    }
    _plain.assign(boost::asio::local::stream_protocol(), plain, error);
    if (error)
      ::close(plain);
    else
      _plain.non_blocking(true, error);
  }

  IoContextTcpSocket _tcp;
  PlainSocket _plain;
  IoContextTcpSocket::endpoint_type _remote;
  std::shared_ptr<RealityContext const> _context;  // until the handshake starts
  uint8 _ready = 0;
};

// The server's handshake on socket's stream, then then(socket) on its network thread. A failed one
// closes the socket, a stranger's once it is done with the target. Like AcceptTls (SslStream.h) the
// coroutine doesn't keep the socket
template <typename SocketType, typename Then>
Rooftree::Detached AcceptReality(SocketType& socket, Then then) {
  std::weak_ptr<SocketType> weak = std::static_pointer_cast<SocketType>(socket.shared_from_this());
  auto [error] = co_await Rooftree::Await<boost::system::error_code>([&](auto done) {
    socket.underlying_stream().async_handshake(std::move(done));
  });

  // Not socket from here on, it may be gone
  std::shared_ptr<SocketType> self = weak.lock();
  if (!self)
    co_return;
  if (error) {
    RT_LOG_DEBUG(
        "network", "{}:{} REALITY handshake failed: {}", self->GetRemoteIpAddress(),
        self->GetRemotePort(), error.message());
    self->CloseSocket();
    co_return;
  }
  then(*self);
}
}  // namespace Rooftree::Net
