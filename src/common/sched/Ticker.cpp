/*
 * This file is part of Rooftree, under the GNU GPL, version 3 or later: see COPYING.
 */

#include "Ticker.h"

#include "Errors.h"

namespace Rooftree {
Ticker::Ticker(GameClock& clock, Milliseconds interval, std::uint32_t maxCatchUp)
    : Waiter(clock), _interval(interval), _maxCatchUp(maxCatchUp ? maxCatchUp : 1) {}

void Ticker::SetInterval(Milliseconds interval) {
  bool stopped = _interval <= 0ms;
  _interval = interval;
  if (interval <= 0ms) {
    Cancel();
    _started = false;
  } else if (stopped && _waiting && !IsWaiting()) {
    Schedule();
  }
}

void Ticker::Schedule() {
  ASSERT(!IsWaiting(), "Ticker::Next awaited by two coroutines");
  if (_interval <= 0ms)
    return;

  GameClock& clock = GetClock();
  Milliseconds now = clock.Now();
  if (!_started) {
    _started = true;
    _nextTick = now + _interval;
  } else {
    _nextTick += _interval;
  }

  // This update ran as many as it may: the ticks it still covers are dropped
  if (clock.IsUpdating() && _update == clock.GetUpdateCount() && _ticksInUpdate >= _maxCatchUp) {
    Milliseconds until = clock.Until();
    while (_nextTick <= until) {
      _nextTick += _interval;
      ++_stats.Dropped;
    }
  }

  // Behind (the work waited for something past the next tick): as soon as it may
  Start(_nextTick - now);
}

void Ticker::Due() {
  GameClock& clock = GetClock();
  if (_update != clock.GetUpdateCount()) {
    _update = clock.GetUpdateCount();
    _ticksInUpdate = 0;
  }
  ++_ticksInUpdate;
  ++_stats.Ticks;
  std::exchange(_waiting, {}).resume();
}
}  // namespace Rooftree
