/*
 * This file is part of Rooftree, under the GNU GPL, version 3 or later: see COPYING.
 *
 * What a coroutine of the tunnel waits for when it has nothing to do, until Set(). For one
 * coroutine, on the io_context's only thread. Set() with nobody waiting does nothing: check what is
 * waited for first, in a loop.
 *
 *   while (queue.empty())
 *     co_await event.Wait();
 */

#pragma once

#include "DeadlineTimer.h"
#include "Duration.h"
#include "Task.h"

namespace Tunnel {
class Event {
 public:
  explicit Event(Rooftree::Asio::IoContext& ioContext) : _timer(ioContext, TimePoint::max()) {}

  auto Wait() {
    return Rooftree::Await<boost::system::error_code>([this](auto done) {
      _timer.async_wait(std::move(done));
    });
  }

  void Set() { _timer.cancel(); }

 private:
  Rooftree::Asio::DeadlineTimer _timer;
};
}  // namespace Tunnel
