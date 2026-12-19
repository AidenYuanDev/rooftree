/*
 * This file is part of Rooftree, under the GNU GPL, version 3 or later: see COPYING.
 */

#include "TcpConnector.h"

#include "DeadlineTimer.h"
#include "Task.h"

#include <boost/asio/ip/basic_resolver.hpp>

#include <algorithm>

namespace Rooftree::Net {
namespace {
using Resolver = boost::asio::ip::basic_resolver<boost::asio::ip::tcp, Asio::IoContextExecutor>;

class Connecting {
 public:
  Connecting(Asio::IoContext& ioContext, std::string where, ConnectCallback done)
      : _ioContext(ioContext),
        _resolver(ioContext),
        _socket(ioContext),
        _timer(ioContext),
        _where(std::move(where)),
        _done(std::move(done)) {}

  static Rooftree::Detached Run(
      std::shared_ptr<Connecting> self,
      std::string host,
      uint16 port,
      Milliseconds timeout) {
    TimePoint deadline = TimePoint::clock::now() + timeout;
    // The system's resolver can't be interrupted: the caller is told, its answer comes to nothing
    ExpireAt(self, deadline);
    auto [resolveError, addresses] =
        co_await Rooftree::Await<boost::system::error_code, Resolver::results_type>([&](auto done) {
          self->_resolver.async_resolve(
              host, std::to_string(port), boost::asio::ip::resolver_base::numeric_service,
              std::move(done));
        });
    if (!self->_done)
      co_return;
    if (resolveError) {
      self->Finish(std::unexpected("resolve " + self->_where + ": " + resolveError.message()));
      co_return;
    }

    std::string why = "no address";
    auto left = int64(addresses.size());
    for (auto const& address : addresses) {
      TimePoint now = TimePoint::clock::now();
      self->_socket = IoContextTcpSocket(self->_ioContext);
      self->_connecting = true;
      ExpireAt(self, now + (deadline - now) / std::max<int64>(left--, 1));
      auto [error] = co_await Rooftree::Await<boost::system::error_code>([&](auto done) {
        self->_socket.async_connect(address.endpoint(), std::move(done));
      });
      self->_connecting = false;
      // Closed by the timer, maybe right after it connected
      if (!self->_socket.is_open()) {
        why = "timed out";
        continue;
      }
      if (error) {
        why = error.message();
        continue;
      }
      self->Finish(std::move(self->_socket));
      co_return;
    }
    self->Finish(std::unexpected("connect to " + self->_where + ": " + why));
  }

 private:
  static Rooftree::Detached ExpireAt(std::shared_ptr<Connecting> self, TimePoint when) {
    self->_timer.expires_at(when);  // the wait before it ends with an error
    auto [error] = co_await Rooftree::Await<boost::system::error_code>([&](auto done) {
      self->_timer.async_wait(std::move(done));
    });
    // A wait that was over when the timer was set again
    if (error || !self->_done || self->_timer.expiry() > TimePoint::clock::now())
      co_return;

    if (self->_connecting) {
      boost::system::error_code ignored;
      self->_socket.close(ignored);
    } else {
      self->Finish(std::unexpected("resolve " + self->_where + ": timed out"));
    }
  }

  void Finish(Result<IoContextTcpSocket> result) {
    _timer.cancel();
    ConnectCallback done = std::exchange(_done, nullptr);
    done(std::move(result));
  }

  Asio::IoContext& _ioContext;
  Resolver _resolver;
  IoContextTcpSocket _socket;
  Asio::DeadlineTimer _timer;
  std::string _where;
  ConnectCallback _done;  // empty once called
  bool _connecting = false;
};
}  // namespace

void AsyncConnect(
    Asio::IoContext& ioContext,
    std::string host,
    uint16 port,
    Milliseconds timeout,
    ConnectCallback done) {
  std::string where = host + ":" + std::to_string(port);
  auto connecting = std::make_shared<Connecting>(ioContext, std::move(where), std::move(done));
  Connecting::Run(std::move(connecting), std::move(host), port, timeout);
}
}  // namespace Rooftree::Net
