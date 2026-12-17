/*
 * This file is part of Rooftree, under the GNU GPL, version 3 or later: see COPYING.
 *
 * Something that happens again and again, for coroutines to wait for the next time: the start of
 * the next frame.
 *
 *   co_await world.NextFrame();   // the world's Pulse, fired as each frame starts
 *
 * Fire() resumes those waiting, in the order they started, before it returns (an asio operation
 * waiting for it completes then too: GameClockAsio.h). Nothing stays set: a
 * wait after a Fire, also one that a resumed coroutine starts meanwhile, waits for the next one, so
 * a loop that waits for it runs once a Fire. (Signal is the one that stays set, for a value given
 * once.)
 *
 * The waiter is the awaiter, in the coroutine's frame: nothing allocated. Destroying a waiting
 * coroutine takes it out, also while a Fire is under way. Destroying the pulse leaves those waiting
 * suspended for good, their owner destroys them. One thread.
 */

#ifndef ROOFTREE_PULSE_H
#define ROOFTREE_PULSE_H

#include <coroutine>
#include <cstddef>

namespace Rooftree {
class Pulse {
  struct Link {
    Link* Prev = this;
    Link* Next = this;

    Link() = default;
    Link(Link const&) = delete;
    Link& operator=(Link const&) = delete;
    ~Link() { Unlink(); }

    bool IsLinked() const { return Next != this; }
    void LinkBefore(Link& next) {
      Prev = next.Prev;
      Next = &next;
      next.Prev->Next = this;
      next.Prev = this;
    }
    void Unlink() {
      Prev->Next = Next;
      Next->Prev = Prev;
      Prev = Next = this;
    }
  };

 public:
  // What waits for the next Fire: Wait()'s awaiter, or an asio operation (GameClockAsio.h). Linked
  // while it waits; destroying it takes it out
  class Waiter : Link {
   protected:
    Waiter() = default;
    ~Waiter() = default;

    void Start(Pulse& pulse) { LinkBefore(pulse._waiting); }
    void Cancel() { Unlink(); }
    bool IsWaiting() const { return IsLinked(); }

   private:
    friend class Pulse;
    // Taken out of the pulse first: may wait again, or destroy itself
    virtual void Fired() = 0;
  };

  Pulse() = default;
  Pulse(Pulse const&) = delete;
  Pulse& operator=(Pulse const&) = delete;
  ~Pulse() {
    while (_waiting.IsLinked())
      _waiting.Next->Unlink();
  }

  bool Empty() const { return !_waiting.IsLinked(); }

  // Resumes those waiting now, in the order they started; how many it resumed
  std::size_t Fire() {
    // Taken out first: one that waits again while these go on waits for the next Fire
    Link woken;
    if (_waiting.IsLinked()) {
      woken.Next = _waiting.Next;
      woken.Prev = _waiting.Prev;
      woken.Next->Prev = &woken;
      woken.Prev->Next = &woken;
      _waiting.Prev = _waiting.Next = &_waiting;
    }

    std::size_t resumed = 0;
    while (woken.IsLinked()) {
      auto* waiter = static_cast<Waiter*>(woken.Next);
      waiter->Unlink();
      ++resumed;
      waiter->Fired();
    }
    return resumed;
  }

  // co_await: goes on at the next Fire
  [[nodiscard]] auto Wait() {
    class Awaiter final : Waiter {
     public:
      explicit Awaiter(Pulse& pulse) : _pulse(pulse) {}

      bool await_ready() const noexcept { return false; }
      void await_suspend(std::coroutine_handle<> coroutine) {
        _coroutine = coroutine;
        Start(_pulse);
      }
      void await_resume() const noexcept {}

     private:
      void Fired() override { _coroutine.resume(); }

      Pulse& _pulse;
      std::coroutine_handle<> _coroutine;
    };

    return Awaiter(*this);
  }

 private:
  Link _waiting;
};
}  // namespace Rooftree

#endif  // ROOFTREE_PULSE_H
