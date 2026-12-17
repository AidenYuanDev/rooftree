/*
 * This file is part of Rooftree, under the GNU GPL, version 3 or later: see COPYING.
 *
 * Game time for coroutines: a coroutine waits for a while of the world's tick, not of the clock on
 * the wall, and goes on inside Update(elapsed) when that time comes:
 *
 *   Rooftree::Task<void> Boss::Script() {
 *     for (;;) {
 *       CastFire();
 *       co_await clock.Wait(3s);
 *       Summon();
 *       co_await clock.Wait(10s);
 *     }
 *   }
 *
 * Time is TaskScheduler's: the sum of what Update was given. Update resumes what is due in the order
 * it is due (and in the order of waiting for the same time), each one at its own time: Now() is when
 * it was due, and a wait it starts counts from there. So one long update catches up in order, a loop
 * of waits doesn't drift. A wait of 0 or less started inside an update goes on in the next one, a
 * coroutine that waits 0 in a loop doesn't hold the update.
 *
 * A waiting coroutine is in the clock through its awaiter, in its frame: no allocation but the
 * clock's own array growing. Destroying the coroutine while it waits takes it out (its owner's
 * CoroutineScope going: a boss that despawns, a phase that ends with DestroyAll). Destroying the clock
 * leaves those still waiting suspended for good, their owner destroys them.
 *
 * One thread: Wait and Update on the one that updates the world.
 */

#ifndef ROOFTREE_GAME_CLOCK_H
#define ROOFTREE_GAME_CLOCK_H

#include "Duration.h"

#include <coroutine>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace Rooftree {
class GameClock {
 public:
  // What waits for a time: a coroutine's awaiter, or anything the clock calls back when it is due
  class Waiter {
   public:
    Waiter(Waiter const&) = delete;
    Waiter& operator=(Waiter const&) = delete;

    bool IsWaiting() const { return _slot != NotWaiting; }

   protected:
    explicit Waiter(GameClock& clock) noexcept : _clock(&clock) {}
    // Destroyed while it waits: out of the clock
    ~Waiter() { Cancel(); }

    // Due delay from the clock's now; 0 or less inside an update: in the next one
    void Start(Milliseconds delay);
    // Out of the clock, if it waits; Due() won't be called
    void Cancel() noexcept;

   private:
    friend class GameClock;
    static constexpr std::size_t NotWaiting = SIZE_MAX;

    // Its time came: already out of the clock, Now() is when it was due
    virtual void Due() = 0;

    GameClock* _clock;
    Milliseconds _due{};
    std::uint64_t _order = 0;  // among those due at the same time: the first to wait first
    std::size_t _slot = NotWaiting;
    bool _inNext = false;  // waits for the next update, not in the heap
  };

  GameClock() = default;
  GameClock(GameClock const&) = delete;
  GameClock& operator=(GameClock const&) = delete;
  ~GameClock();

  // The sum of what Update was given; inside an update: when the waiter being resumed was due
  Milliseconds Now() const { return _now; }

  // co_await: goes on inside the Update that reaches now + delay
  [[nodiscard]] auto Wait(Milliseconds delay);

  // Resumes what is due within elapsed, in the order it is due. Not from inside an update
  void Update(Milliseconds elapsed);

  bool Empty() const { return _heap.empty() && _next.empty(); }
  std::size_t Size() const { return _heap.size() + _next.size(); }

 private:
  void Push(Waiter& waiter);
  void Remove(Waiter& waiter) noexcept;
  Waiter& PopFirst() noexcept;
  void Place(std::size_t slot, Waiter* waiter) noexcept;
  void SiftUp(std::size_t slot) noexcept;
  void SiftDown(std::size_t slot) noexcept;
  static bool Before(Waiter const& a, Waiter const& b) noexcept;

  Milliseconds _now{};
  std::uint64_t _order = 0;
  bool _updating = false;
  std::vector<Waiter*> _heap;  // by (due, order): the first one due at the front
  std::vector<Waiter*> _next;  // waits of 0 started inside an update, for the next one
};

inline auto GameClock::Wait(Milliseconds delay) {
  class Awaiter final : public Waiter {
   public:
    Awaiter(GameClock& clock, Milliseconds delay) : Waiter(clock), _delay(delay) {}

    bool await_ready() const noexcept { return false; }
    void await_suspend(std::coroutine_handle<> coroutine) {
      _coroutine = coroutine;
      Start(_delay);
    }
    void await_resume() const noexcept {}

   private:
    void Due() override { _coroutine.resume(); }

    Milliseconds _delay;
    std::coroutine_handle<> _coroutine;
  };

  return Awaiter(*this, delay);
}
}  // namespace Rooftree

#endif  // ROOFTREE_GAME_CLOCK_H
