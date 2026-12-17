/*
 * This file is part of Rooftree, under the GNU GPL, version 3 or later: see COPYING.
 *
 * Moves a world whose every timed thing waits on one root GameClock, from an IoContext: it updates
 * the world when the clock's next waiter is due and sleeps on a timer in between, instead of
 * updating every few milliseconds to find nothing due.
 *
 *   Rooftree::Asio::IoContext context;
 *   Rooftree::Server::ClockPump pump(context, world.GetClock(), [&](Milliseconds diff) {
 *     world.Update(diff);
 *   });
 *   pump.Start();
 *   context.run();   // until Stop(), on the thread the world lives on
 *
 * Each step gives update the real time since the last one, which moves the clock (update calls
 * GameClock::Update), then waits for the clock's NextDue: at least MinUpdateDiff, at most MaxIdle
 * (also with nothing waiting, so a stop or a reload asked meanwhile is seen that often). A step that
 * wakes early runs nothing and sleeps again; one that wakes late gives the clock the whole late
 * time, which resumes in order what fell due meanwhile.
 *
 * Other work posted to the context runs between the steps, on the same thread: what the world
 * awaits from elsewhere (asio completions, GameClockAsio.h) comes back to it there.
 */

#ifndef ROOFTREE_CLOCK_PUMP_H
#define ROOFTREE_CLOCK_PUMP_H

#include "DeadlineTimer.h"
#include "Duration.h"

#include <chrono>
#include <cstdint>
#include <functional>
#include <optional>

namespace Rooftree {
class GameClock;
}

namespace Rooftree::Server {
class ClockPump {
 public:
  using Update = std::function<void(Milliseconds diff)>;

  // clock: the root update moves; it and context outlive the pump
  ClockPump(Asio::IoContext& context, GameClock const& clock, Update update);

  void SetMinUpdateDiff(Milliseconds diff) { _minUpdateDiff = diff; }
  void SetMaxIdle(Milliseconds idle) { _maxIdle = idle; }

  // The first update right away, counting from now
  void Start();
  // The context's thread: no update after the one running, the context runs out of the pump's work
  void Stop();

  // How long a step sleeps for a clock whose next waiter is due in nextDue (none: nothing waits)
  static Milliseconds GetSleep(
      std::optional<Milliseconds> nextDue,
      Milliseconds minUpdateDiff,
      Milliseconds maxIdle);

  // Updates run since Start: what the sleeping saves shows here
  std::uint64_t GetUpdateCount() const { return _updates; }

 private:
  void Step();
  void SleepUntilDue();

  Asio::DeadlineTimer _timer;
  GameClock const& _clock;
  Update _update;
  Milliseconds _minUpdateDiff = 1ms;
  Milliseconds _maxIdle = 100ms;
  // The real time the clock has been moved up to: whole milliseconds of it, the rest stays for the
  // next step so nothing is lost to rounding
  std::chrono::steady_clock::time_point _movedTo;
  std::uint64_t _updates = 0;
  bool _stopped = false;
};
}  // namespace Rooftree::Server

#endif  // ROOFTREE_CLOCK_PUMP_H
