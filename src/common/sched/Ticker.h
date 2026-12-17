/*
 * This file is part of Rooftree, under the GNU GPL, version 3 or later: see COPYING.
 *
 * Work at a fixed tick on a GameClock: the world's frame, an AI that thinks five times a second.
 * A loop that awaits Next() runs once per interval, inside the clock's Update, at its own time:
 *
 *   Rooftree::Ticker frames(clock, 50ms);
 *
 *   Rooftree::Task<void> World::Frames() {
 *     for (;;) {
 *       co_await frames.Next();
 *       Frame(frames.GetInterval());   // clock.Now() is this tick's time
 *     }
 *   }
 *
 * Ticks come every interval from the first one, however long the work takes: no drift. One update
 * runs at most MaxCatchUp of them; the rest of the ticks it covers are dropped and counted, keeping
 * the beat (a world that can't keep up runs behind instead of piling up ticks that make every
 * update longer). Ticks of different tickers, and every other wait in the clock's tree, go in the
 * order of their time.
 *
 * An interval of 0 stops the ticks until one is set. SetInterval applies from the next tick. One
 * coroutine awaits Next() at a time; destroying it while it waits takes it out. Same thread as the
 * clock.
 */

#ifndef ROOFTREE_TICKER_H
#define ROOFTREE_TICKER_H

#include "GameClock.h"

#include <coroutine>
#include <cstdint>
#include <utility>

namespace Rooftree {
class Ticker final : private GameClock::Waiter {
 public:
  struct Stats {
    std::uint32_t Ticks = 0;
    std::uint32_t Dropped = 0;  // ticks skipped, the work behind by that many
  };

  Ticker(GameClock& clock, Milliseconds interval, std::uint32_t maxCatchUp = 3);

  // 0: no ticks until another one; the beat starts again from then
  void SetInterval(Milliseconds interval);
  Milliseconds GetInterval() const { return _interval; }
  void SetMaxCatchUp(std::uint32_t maxCatchUp) { _maxCatchUp = maxCatchUp ? maxCatchUp : 1; }

  // co_await: goes on at the next tick
  [[nodiscard]] auto Next();

  // Since the last TakeStats
  Stats TakeStats() { return std::exchange(_stats, {}); }

 private:
  void Due() override;
  // The next tick's time into the clock, past what this update dropped
  void Schedule();

  Milliseconds _interval;
  std::uint32_t _maxCatchUp;
  bool _started = false;  // _nextTick is the beat
  Milliseconds _nextTick{};
  std::uint64_t _update = 0;  // the clock's update of the last tick
  std::uint32_t _ticksInUpdate = 0;
  Stats _stats;
  std::coroutine_handle<> _waiting;
};

inline auto Ticker::Next() {
  class Awaiter {
   public:
    explicit Awaiter(Ticker& ticker) : _ticker(ticker) {}
    Awaiter(Awaiter const&) = delete;
    Awaiter& operator=(Awaiter const&) = delete;
    // The coroutine destroyed while it waits: no tick resumes it
    ~Awaiter() {
      if (_coroutine && _ticker._waiting == _coroutine) {
        _ticker.Cancel();
        _ticker._waiting = {};
      }
    }

    bool await_ready() const noexcept { return false; }
    void await_suspend(std::coroutine_handle<> coroutine) {
      _coroutine = coroutine;
      _ticker._waiting = coroutine;
      _ticker.Schedule();
    }
    void await_resume() const noexcept {}

   private:
    Ticker& _ticker;
    std::coroutine_handle<> _coroutine;
  };

  return Awaiter(*this);
}
}  // namespace Rooftree

#endif  // ROOFTREE_TICKER_H
