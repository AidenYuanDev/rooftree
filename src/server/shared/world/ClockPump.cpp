/*
 * This file is part of Rooftree, under the GNU GPL, version 3 or later: see COPYING.
 */

#include "ClockPump.h"

#include "GameClock.h"

#include <algorithm>

namespace Rooftree::Server {
ClockPump::ClockPump(Asio::IoContext& context, GameClock const& clock, Update update)
    : _timer(context.get_executor()), _clock(clock), _update(std::move(update)) {}

void ClockPump::Start() {
  _stopped = false;
  _movedTo = std::chrono::steady_clock::now();
  _timer.expires_at(_movedTo);
  _timer.async_wait([this](boost::system::error_code const& error) {
    if (!error)
      Step();
  });
}

void ClockPump::Stop() {
  _stopped = true;
  _timer.cancel();
}

Milliseconds ClockPump::GetSleep(
    std::optional<Milliseconds> nextDue,
    Milliseconds minUpdateDiff,
    Milliseconds maxIdle) {
  return std::clamp(nextDue.value_or(maxIdle), minUpdateDiff, std::max(minUpdateDiff, maxIdle));
}

void ClockPump::Step() {
  auto diff = std::chrono::floor<Milliseconds>(std::chrono::steady_clock::now() - _movedTo);
  _movedTo += diff;
  ++_updates;
  _update(diff);
  if (_stopped)
    return;
  SleepUntilDue();
}

void ClockPump::SleepUntilDue() {
  // From the time the clock was moved to, so the sleep ends when the waiter is due in real time
  _timer.expires_at(_movedTo + GetSleep(_clock.NextDue(), _minUpdateDiff, _maxIdle));
  _timer.async_wait([this](boost::system::error_code const& error) {
    if (!error && !_stopped)
      Step();
  });
}
}  // namespace Rooftree::Server
