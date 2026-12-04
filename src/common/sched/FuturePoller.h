/*
 * This file is part of Rooftree, under the GNU GPL, version 3 or later: see COPYING.
 *
 * Coroutines waiting for what another thread finishes (a database query's std::future), resumed by
 * the thread that polls this: Poll() once an update resumes those whose future is ready, on that
 * thread, so what they touch needs no locks.
 *
 *   PreparedQueryResult result = co_await poller.WhenReady(Database.AsyncQuery(stmt));
 *
 * What the future holds comes out of the co_await, an exception it holds too. A waiting coroutine
 * is linked into the poller through its awaiter, in its frame: nothing is allocated. Destroying the
 * coroutine while it waits takes it out; destroying the poller leaves those still waiting suspended
 * for good, their owner destroys them (CoroutineScope). The work itself isn't cancelled: a write
 * whose waiter went is done all the same.
 *
 * One thread: WhenReady and Poll on the one that owns the poller.
 */

#ifndef ROOFTREE_FUTURE_POLLER_H
#define ROOFTREE_FUTURE_POLLER_H

#include <chrono>
#include <coroutine>
#include <cstddef>
#include <future>
#include <utility>

namespace Rooftree {
class FuturePoller {
  struct Link {
    Link* Prev = this;
    Link* Next = this;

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
  // What waits: a future and the coroutine to resume once it is ready
  class Waiter : Link {
   public:
    Waiter(Waiter const&) = delete;
    Waiter& operator=(Waiter const&) = delete;

   protected:
    explicit Waiter(FuturePoller& poller) : _poller(poller) {}
    // The coroutine destroyed while it waits: out of whichever list it is in
    ~Waiter() { Unlink(); }

    void Suspend(std::coroutine_handle<> coroutine) {
      _coroutine = coroutine;
      LinkBefore(_poller._waiting);
    }

   private:
    friend class FuturePoller;
    virtual bool IsReady() const = 0;

    FuturePoller& _poller;
    std::coroutine_handle<> _coroutine;
  };

  FuturePoller() = default;
  FuturePoller(FuturePoller const&) = delete;
  FuturePoller& operator=(FuturePoller const&) = delete;
  ~FuturePoller();

  // co_await: the future's value, on the polling thread. Without suspending if it is ready already
  template <typename T>
  [[nodiscard]] auto WhenReady(std::future<T> future);

  // Resumes the coroutines whose future is ready, in the order they started waiting. One that waits
  // again while this runs is polled from the next call on
  void Poll();

  bool Empty() const { return !_waiting.IsLinked(); }
  // Walks the list: for stats and limits, it is short
  std::size_t Size() const;

 private:
  Link _waiting;
};

template <typename T>
auto FuturePoller::WhenReady(std::future<T> future) {
  class Awaiter final : public Waiter {
   public:
    Awaiter(FuturePoller& poller, std::future<T>&& future)
        : Waiter(poller), _future(std::move(future)) {}

    bool await_ready() const { return IsReady(); }
    void await_suspend(std::coroutine_handle<> coroutine) { Suspend(coroutine); }
    T await_resume() { return _future.get(); }

   private:
    bool IsReady() const override {
      return _future.wait_for(std::chrono::seconds::zero()) == std::future_status::ready;
    }

    std::future<T> _future;
  };

  return Awaiter(*this, std::move(future));
}
}  // namespace Rooftree

#endif  // ROOFTREE_FUTURE_POLLER_H
