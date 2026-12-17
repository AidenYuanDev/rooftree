/*
 * This file is part of Rooftree, under the GNU GPL, version 3 or later: see COPYING.
 *
 * Something one coroutine waits for and other code sets, once: a trade partner's answer, a player's
 * pick in a dialog. Waiting for it, with or without a time limit in game time:
 *
 *   Rooftree::Signal<bool> answer;   // the trade's, set by the partner's packet handler
 *
 *   bool accepted = co_await answer.Wait();
 *   std::optional<bool> accepted = co_await answer.WaitFor(clock, 30s);   // nothing: 30 s passed
 *
 * Set() resumes those waiting, in the order they started, before it returns, each with the value it
 * was given; it stays set (a wait after it goes on at once) until Reset(). A WaitFor that runs out
 * goes on inside the clock's Update with nothing, and is no longer waiting for the signal: whichever
 * comes first, the other one is off.
 *
 * Destroying a waiting coroutine takes it out of both. Destroying the signal leaves those waiting for
 * it suspended for good, also those with a time limit (they are taken off the clock), their owner
 * destroys them.
 *
 * One thread: the coroutines', Set's and the clock's.
 */

#ifndef ROOFTREE_SIGNAL_H
#define ROOFTREE_SIGNAL_H

#include "GameClock.h"

#include <coroutine>
#include <optional>
#include <type_traits>
#include <utility>
#include <variant>

namespace Rooftree {
template <typename T = std::monostate>
class Signal {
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
    // All of from's, in their order, after this one's own
    void TakeAll(Link& from) {
      while (from.IsLinked()) {
        Link* first = from.Next;
        first->Unlink();
        first->LinkBefore(*this);
      }
    }
  };

  // What waits for the signal: told when it is set or when the signal goes
  class Waiter : public Link {
   public:
    virtual void Signaled(T const& value) = 0;
    virtual void SignalGone() {}

   protected:
    ~Waiter() = default;
  };

 public:
  Signal() = default;
  Signal(Signal const&) = delete;
  Signal& operator=(Signal const&) = delete;
  ~Signal() {
    while (_waiting.IsLinked()) {
      auto* waiter = static_cast<Waiter*>(_waiting.Next);
      waiter->Unlink();
      waiter->SignalGone();
    }
  }

  bool IsSet() const { return _value.has_value(); }
  T const& Value() const { return *_value; }

  // Resumes those waiting, in the order they started, each with value, before it returns
  void Set(T value) {
    _value.emplace(std::move(value));
    // What they get, also if one of them resets or sets this again meanwhile
    T const given = *_value;
    // Those waiting now: one that waits again while these go on waits for the next Set
    Link woken;
    woken.TakeAll(_waiting);
    while (woken.IsLinked()) {
      auto* waiter = static_cast<Waiter*>(woken.Next);
      waiter->Unlink();
      waiter->Signaled(given);
    }
  }
  void Set()
    requires std::is_same_v<T, std::monostate>
  {
    Set(T{});
  }

  void Reset() { _value.reset(); }

  // co_await: the value, at once if it is set already
  [[nodiscard]] auto Wait() {
    class Awaiter final : public Waiter {
     public:
      explicit Awaiter(Signal& signal) : _signal(signal) {}

      bool await_ready() const noexcept { return _signal.IsSet(); }
      void await_suspend(std::coroutine_handle<> coroutine) {
        _coroutine = coroutine;
        this->LinkBefore(_signal._waiting);
      }
      T await_resume() {
        if (_result)
          return std::move(*_result);
        return _signal.Value();
      }

     private:
      void Signaled(T const& value) override {
        _result.emplace(value);
        _coroutine.resume();
      }

      Signal& _signal;
      std::coroutine_handle<> _coroutine;
      std::optional<T> _result;
    };

    return Awaiter(*this);
  }

  // co_await: the value, or nothing once timeout of clock's game time passed without it
  [[nodiscard]] auto WaitFor(GameClock& clock, Milliseconds timeout) {
    class Awaiter final : public Waiter, public GameClock::Waiter {
     public:
      Awaiter(Signal& signal, GameClock& clock, Milliseconds timeout)
          : GameClock::Waiter(clock), _signal(signal), _timeout(timeout) {}

      bool await_ready() const noexcept { return _signal.IsSet(); }
      void await_suspend(std::coroutine_handle<> coroutine) {
        _coroutine = coroutine;
        _suspended = true;
        Start(_timeout);
        this->LinkBefore(_signal._waiting);
      }
      std::optional<T> await_resume() {
        if (!_suspended)
          return _signal.Value();
        return std::move(_result);
      }

     private:
      void Signaled(T const& value) override {
        Cancel();
        _result.emplace(value);
        _coroutine.resume();
      }
      void SignalGone() override { Cancel(); }
      // Timed out: off the signal, goes on with nothing
      void Due() override {
        this->Unlink();
        _coroutine.resume();
      }

      Signal& _signal;
      Milliseconds _timeout;
      std::coroutine_handle<> _coroutine;
      std::optional<T> _result;
      bool _suspended = false;
    };

    return Awaiter(*this, clock, timeout);
  }

 private:
  std::optional<T> _value;
  Link _waiting;
};
}  // namespace Rooftree

#endif  // ROOFTREE_SIGNAL_H
