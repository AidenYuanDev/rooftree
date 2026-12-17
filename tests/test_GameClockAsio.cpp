/*
 * This file is part of Rooftree, under the GNU GPL, version 3 or later: see COPYING.
 *
 * GameClockAsio.h: a clock's wait and a pulse's next Fire as asio operations, next to the framework's
 * own coroutines waiting on the same clock.
 */

#include "CoroutineScope.h"
#include "GameClock.h"
#include "GameClockAsio.h"
#include "IoContext.h"
#include "Pulse.h"
#include "rooftree_catch2.h"

#include <boost/asio/awaitable.hpp>
#include <boost/asio/bind_cancellation_slot.hpp>
#include <boost/asio/bind_executor.hpp>
#include <boost/asio/cancellation_signal.hpp>
#include <boost/asio/co_spawn.hpp>
#include <boost/asio/detached.hpp>
#include <boost/asio/use_awaitable.hpp>

#include <functional>
#include <string>
#include <vector>

using namespace std::chrono_literals;

namespace {
using Log = std::vector<std::string>;

std::string At(std::string const& name, Rooftree::GameClock const& clock) {
  return name + "@" + std::to_string(clock.Now().count());
}

Rooftree::Task<void> WaitOnce(
    Rooftree::GameClock& clock,
    Milliseconds delay,
    Log& log,
    std::string name) {
  co_await clock.Wait(delay);
  log.push_back(At(name, clock));
}
}  // namespace

TEST_CASE(
    "AsyncWait with a plain callback completes inside the update, in time order",
    "[GameClock][asio]") {
  // Arrange: a coroutine and a callback at 100, one callback at 50, one coroutine at 150
  Rooftree::GameClock clock;
  Rooftree::CoroutineScope scope(nullptr);
  Log log;
  scope.Spawn(WaitOnce(clock, 100ms, log, "co"));
  auto callback = [&](std::string name) {
    return [&log, &clock, name](boost::system::error_code error) {
      log.push_back(At(name, clock) + (error ? " " + error.message() : ""));
    };
  };
  Rooftree::AsyncWait(clock, 100ms, callback("cb"));
  Rooftree::AsyncWait(clock, 50ms, callback("early"));
  scope.Spawn(WaitOnce(clock, 150ms, log, "late"));

  // Act
  clock.Update(200ms);

  // Assert
  CHECK(log == Log{"early@50", "co@100", "cb@100", "late@150"});
  CHECK(clock.Empty());
}

TEST_CASE(
    "AsyncNextFire completes at the pulse's next Fire, with the coroutines waiting for it",
    "[Pulse][asio]") {
  // Arrange
  Rooftree::Pulse pulse;
  Log log;
  int fires = 0;
  std::function<void(boost::system::error_code)> again;
  again = [&](boost::system::error_code error) {
    REQUIRE_FALSE(error);
    log.push_back("asio" + std::to_string(fires));
    if (++fires < 2)
      Rooftree::AsyncNextFire(pulse, again);
  };
  Rooftree::AsyncNextFire(pulse, again);

  // Act
  std::size_t first = pulse.Fire();
  Log afterFirst = log;
  std::size_t second = pulse.Fire();
  std::size_t third = pulse.Fire();

  // Assert: waiting again from the handler waits for the next Fire
  CHECK(first == 1);
  CHECK(afterFirst == Log{"asio0"});
  CHECK(second == 1);
  CHECK(third == 0);
  CHECK(log == Log{"asio0", "asio1"});
}

TEST_CASE("AsyncWait on another executor completes there, after the update", "[GameClock][asio]") {
  // Arrange: an asio coroutine on a context the test runs by hand
  Rooftree::Asio::IoContext context(1);
  Rooftree::GameClock clock;
  Rooftree::Pulse frame;
  Log log;
  boost::asio::co_spawn(
      context,
      [&]() -> boost::asio::awaitable<void> {
        co_await Rooftree::AsyncWait(clock, 100ms, boost::asio::use_awaitable);
        log.push_back(At("waited", clock));
        co_await Rooftree::AsyncNextFire(frame, boost::asio::use_awaitable);
        log.push_back(At("frame", clock));
      },
      boost::asio::detached);
  context.poll();

  // Act
  clock.Update(150ms);
  Log inUpdate = log;
  context.poll();
  frame.Fire();
  Log atFire = log;
  context.poll();

  // Assert: nothing ran inside the update or the Fire, the context ran it after
  CHECK(inUpdate.empty());
  CHECK(atFire == Log{"waited@150"});
  CHECK(log == Log{"waited@150", "frame@150"});
  CHECK(clock.Empty());
  CHECK(frame.Empty());
}

TEST_CASE(
    "AsyncWait run by the context's own thread completes inside the update",
    "[GameClock][asio]") {
  // Arrange: the update runs on the context, like ClockPump's, the handler bound to it
  Rooftree::Asio::IoContext context(1);
  Rooftree::GameClock clock;
  Rooftree::CoroutineScope scope(nullptr);
  Log log;
  scope.Spawn(WaitOnce(clock, 100ms, log, "co"));
  Rooftree::AsyncWait(
      clock, 100ms, boost::asio::bind_executor(context, [&](boost::system::error_code) {
        log.push_back(At("bound", clock));
      }));
  scope.Spawn(WaitOnce(clock, 100ms, log, "co2"));

  // Act
  boost::asio::post(context, [&] { clock.Update(100ms); });
  context.run();

  // Assert: in the order they started waiting, the handler inline
  CHECK(log == Log{"co@100", "bound@100", "co2@100"});
}

TEST_CASE(
    "Cancelling an AsyncWait takes it out of the clock and completes it aborted",
    "[GameClock][asio]") {
  // Arrange
  Rooftree::Asio::IoContext context(1);
  Rooftree::GameClock clock;
  Rooftree::Pulse pulse;
  boost::asio::cancellation_signal clockCancel;
  boost::asio::cancellation_signal pulseCancel;
  Log log;
  auto record = [&](std::string name) {
    return boost::asio::bind_executor(context, [&log, name](boost::system::error_code error) {
      log.push_back(name + (error == boost::asio::error::operation_aborted ? " aborted" : " ok"));
    });
  };
  Rooftree::AsyncWait(
      clock, 100ms, boost::asio::bind_cancellation_slot(clockCancel.slot(), record("clock")));
  Rooftree::AsyncNextFire(
      pulse, boost::asio::bind_cancellation_slot(pulseCancel.slot(), record("pulse")));

  // Act
  clockCancel.emit(boost::asio::cancellation_type::terminal);
  pulseCancel.emit(boost::asio::cancellation_type::terminal);
  Log beforePoll = log;
  bool clockEmpty = clock.Empty();
  bool pulseEmpty = pulse.Empty();
  context.poll();
  clock.Update(200ms);
  pulse.Fire();
  context.poll();

  // Assert: posted, not run from inside emit; nothing more after
  CHECK(beforePoll.empty());
  CHECK(clockEmpty);
  CHECK(pulseEmpty);
  CHECK(log == Log{"clock aborted", "pulse aborted"});
}
