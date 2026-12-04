/*
 * This file is part of Rooftree, under the GNU GPL, version 3 or later: see COPYING.
 */

#include "CoroutineScope.h"

namespace Rooftree {
// What Spawn() runs: nobody awaits it, the scope holds it and it takes itself out when it ends
class CoroutineScope::Spawned {
 public:
  struct promise_type : Link {
    promise_type(CoroutineScope& scope, Task<void> const&) : Owner(scope) {
      Link& head = scope._spawned;
      Prev = head.Prev;
      Next = &head;
      head.Prev->Next = this;
      head.Prev = this;
    }

    // At its end or destroyed while it waits
    ~promise_type() {
      Prev->Next = Next;
      Next->Prev = Prev;
    }

    Spawned get_return_object() {
      return {std::coroutine_handle<promise_type>::from_promise(*this)};
    }
    std::suspend_always initial_suspend() noexcept { return {}; }

    auto final_suspend() noexcept {
      struct Finish {
        bool await_ready() noexcept { return false; }
        void await_resume() noexcept {}

        void await_suspend(std::coroutine_handle<promise_type> self) noexcept { self.destroy(); }
      };
      return Finish{};
    }

    void return_void() noexcept {}

    void unhandled_exception() noexcept {
      if (Owner._onError)
        Owner._onError(std::current_exception());
    }

    CoroutineScope& Owner;
  };

  std::coroutine_handle<promise_type> Handle;
};

CoroutineScope::Spawned CoroutineScope::Run(CoroutineScope& /*scope*/, Task<void> task) {
  co_await task;
}

void CoroutineScope::Spawn(Task<void> task) {
  Run(*this, std::move(task)).Handle.resume();
}

void CoroutineScope::DestroyAll() {
  // One at a time from the head: destroying one may let another one go on (a WhenCalled whose
  // callback it held) and end, which takes that one out of the list
  using Promise = Spawned::promise_type;
  while (_spawned.Next != &_spawned)
    std::coroutine_handle<Promise>::from_promise(*static_cast<Promise*>(_spawned.Next)).destroy();
}
}  // namespace Rooftree
