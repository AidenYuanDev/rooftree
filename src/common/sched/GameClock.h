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
 * Time is the sum of what Update was given. Update resumes what is due in the order it is due (and
 * in the order of waiting for the same time), each one at its own time: Now() is when it was due,
 * and a wait it starts counts from there. So one long update catches up in order, a loop of waits
 * doesn't drift. A wait of 0 or less started inside an update goes on in the next one, a coroutine
 * that waits 0 in a loop doesn't hold the update. The next update, not the next frame: a world
 * updated every 2 ms with frames every 50 ms goes on 2 ms later. The next frame is the frame's
 * own (World::NextFrame, a Pulse fired as each frame starts).
 *
 * One clock moves time: the root, whose Update the world calls. Other clocks hang under it,
 * GameClock(parent), and have no Update of their own: a boss's clock, standing still while the boss
 * is stunned. A child's time is its parent's less the time it stood still:
 *
 *   Pause() / Resume()   stands still until resumed (counted: two stuns, two resumes)
 *   Delay(2s)            stands still for the next 2 s of its parent's time (added up), so all it
 *                        waits for comes 2 s later, still as far apart
 *
 * Its waiters are resumed inside the root's Update, at their own time, in one order with everything
 * else waiting in the tree: a child keeps its own waiters and waits in its parent for the first of
 * them only, so pausing a clock with any number of waiters is one change in its parent. Work at
 * another rate is a loop on the same tree (Ticker.h), not an update calling updates.
 *
 * A waiting coroutine is in its clock through its awaiter, in its frame: no allocation but the
 * clock's own array growing. Destroying the coroutine while it waits takes it out (its owner's
 * CoroutineScope going: a boss that despawns, a phase that ends with DestroyAll). Destroying a clock
 * leaves those still waiting on it suspended for good, their owner destroys them; a clock's children
 * go before it.
 *
 * One thread: Wait, Update and the rest on the one that updates the world.
 */

#ifndef ROOFTREE_GAME_CLOCK_H
#define ROOFTREE_GAME_CLOCK_H

#include "Duration.h"

#include <coroutine>
#include <cstddef>
#include <cstdint>
#include <optional>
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

    GameClock& GetClock() const { return *_clock; }
    // When it is due, in its clock's time; while it waits
    Milliseconds GetDue() const { return _due; }

   private:
    friend class GameClock;
    static constexpr std::size_t NotWaiting = SIZE_MAX;

    // Its time came: already out of the clock, Now() is when it was due
    virtual void Due() = 0;

    GameClock* _clock;
    Milliseconds _due{};
    std::uint64_t _order = 0;       // among those due at the same time: the first to wait first
    std::uint64_t _deferredIn = 0;  // a child's wait of 0 in this update: for the next one
    std::size_t _slot = NotWaiting;
    bool _inNext = false;  // the root's: waits for the next update, not in the heap
  };

  // The root: its Update moves time
  GameClock() : _root(this) {}
  // Under parent, moved by the root's Update. Its time starts as its parent's
  explicit GameClock(GameClock& parent);
  GameClock(GameClock const&) = delete;
  GameClock& operator=(GameClock const&) = delete;
  ~GameClock();

  // The sum of what Update was given, a child's less the time it stood still; inside an update:
  // when the waiter being resumed was due
  Milliseconds Now() const;

  // co_await: goes on inside the Update that reaches now + delay; 0: the next Update (not the next
  // frame, see above)
  [[nodiscard]] auto Wait(Milliseconds delay);

  // The root's: resumes what is due in the whole tree within elapsed, in the order it is due. Not
  // from inside an update
  void Update(Milliseconds elapsed);

  // Inside an update: the time it runs up to, in this clock's time; Now() outside one
  Milliseconds Until() const;
  bool IsUpdating() const { return _root->_updating; }
  // How many updates the root started: tells one update from the next
  std::uint64_t GetUpdateCount() const { return _root->_updates; }
  // The root's, between updates: how much game time the next Update must be given to resume
  // something, in the whole tree (a child's first waiter waits in the root for it, and so does the
  // end of a child's Delay); 0 for a wait of 0 waiting for the next update, none when nothing
  // waits. What sleeps between updates
  // sleeps this long (ClockPump)
  std::optional<Milliseconds> NextDue() const;

  // A child's: stands still until as many Resume(). Meanwhile its Now() doesn't move, its waiters
  // wait, and a new wait counts from the time it stopped at
  void Pause();
  void Resume();
  // A child's: stands still for the next delay of its parent's time, added to a delay still running
  void Delay(Milliseconds delay);
  bool IsPaused() const { return _pauses > 0; }

  bool Empty() const { return _heap.empty() && _next.empty(); }
  std::size_t Size() const { return _heap.size() + _next.size(); }

 private:
  // A child waits in its parent for its first waiter, with that one's time and order
  class FirstDue final : public Waiter {
   public:
    FirstDue(GameClock& parent, GameClock& child) : Waiter(parent), _child(&child) {}
    using Waiter::Cancel;

   private:
    void Due() override { _child->FirstIsDue(); }
    GameClock* _child;
  };

  // A Delay over: one Pause() undone
  class DelayEnd final : public Waiter {
   public:
    DelayEnd(GameClock& parent, GameClock& child) : Waiter(parent), _child(&child) {}
    using Waiter::Cancel;
    using Waiter::GetDue;
    using Waiter::Start;

   private:
    void Due() override { _child->Resume(); }
    GameClock* _child;
  };

  bool IsDeferred(Waiter const& waiter) const;
  // A waiter whose time and order are set, into this clock
  void Add(Waiter& waiter);
  // A child's: its first waiter, if any, waits in the parent; again whenever the first one changes
  void Follow();
  void FirstIsDue();

  void Push(Waiter& waiter);
  void Remove(Waiter& waiter) noexcept;
  Waiter& PopFirst() noexcept;
  void Place(std::size_t slot, Waiter* waiter) noexcept;
  void SiftUp(std::size_t slot) noexcept;
  void SiftDown(std::size_t slot) noexcept;
  static bool Before(Waiter const& a, Waiter const& b) noexcept;

  GameClock* _root;
  GameClock* _parent = nullptr;

  // The root's
  Milliseconds _now{};
  Milliseconds _until{};
  std::uint64_t _order = 0;  // for every clock of the tree, so they all keep one order
  std::uint64_t _updates = 0;
  bool _updating = false;
  std::vector<Waiter*> _next;  // waits of 0 started inside an update, for the next one

  // A child's: its time is its parent's less _offset, or _stoppedAt while it stands still
  Milliseconds _offset{};
  Milliseconds _stoppedAt{};
  std::uint32_t _pauses = 0;
  std::optional<FirstDue> _firstDue;
  std::optional<DelayEnd> _delayEnd;

  std::uint32_t _children = 0;
  std::vector<Waiter*> _heap;  // by (due, order): the first one due at the front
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
