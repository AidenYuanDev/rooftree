/*
 * This file is part of Rooftree, under the GNU GPL, version 3 or later: see COPYING.
 *
 * The coroutines an object started and nobody awaits: Spawn() runs a Task right away, up to its
 * first co_await that waits, and keeps it until it ends. Destroying the scope (or DestroyAll)
 * destroys those still waiting, with whatever their frames hold: they never go on. So a coroutine
 * may use its owner freely, it never outlives it.
 *
 * What a coroutine lets out goes to the scope's error handler, the owner goes on. One thread: the
 * owner's.
 */

#ifndef ROOFTREE_COROUTINE_SCOPE_H
#define ROOFTREE_COROUTINE_SCOPE_H

#include "Task.h"

#include <exception>
#include <functional>

namespace Rooftree {
class CoroutineScope {
 public:
  using ErrorHandler = std::function<void(std::exception_ptr error)>;

  explicit CoroutineScope(ErrorHandler onError) : _onError(std::move(onError)) {}
  CoroutineScope(CoroutineScope const&) = delete;
  CoroutineScope& operator=(CoroutineScope const&) = delete;
  ~CoroutineScope() { DestroyAll(); }

  // Runs task now, up to its first co_await that waits
  void Spawn(Task<void> task);

  // Those still running, from the oldest: destroying one may let another one go on and end
  void DestroyAll();

  bool Empty() const { return _spawned.Next == &_spawned; }

 private:
  // What Spawn() runs is linked in through its promise, from its start to its end: no hashing nor a
  // node to allocate
  struct Link {
    Link* Prev = this;
    Link* Next = this;
  };

  class Spawned;
  static Spawned Run(CoroutineScope& scope, Task<void> task);

  ErrorHandler _onError;
  Link _spawned;
};
}  // namespace Rooftree

#endif  // ROOFTREE_COROUTINE_SCOPE_H
