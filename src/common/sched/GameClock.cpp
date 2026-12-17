/*
 * This file is part of Rooftree, under the GNU GPL, version 3 or later: see COPYING.
 */

#include "GameClock.h"

#include "Errors.h"

#include <algorithm>
#include <utility>

namespace Rooftree {
void GameClock::Waiter::Start(Milliseconds delay) {
  ASSERT(!IsWaiting());
  GameClock& clock = *_clock;
  _order = ++clock._order;
  if (delay <= 0ms && clock._updating) {
    _due = clock._now;
    _inNext = true;
    _slot = clock._next.size();
    clock._next.push_back(this);
    return;
  }
  _due = clock._now + std::max(delay, 0ms);
  clock.Push(*this);
}

void GameClock::Waiter::Cancel() noexcept {
  if (IsWaiting())
    _clock->Remove(*this);
}

GameClock::~GameClock() {
  // Those still waiting stay suspended: their awaiters mustn't reach back into this
  for (Waiter* waiter : _heap)
    waiter->_slot = Waiter::NotWaiting;
  for (Waiter* waiter : _next) {
    waiter->_slot = Waiter::NotWaiting;
    waiter->_inNext = false;
  }
}

void GameClock::Update(Milliseconds elapsed) {
  ASSERT(!_updating, "GameClock::Update from inside an update");

  // The waits of 0 of the last update are due now, still in the order they started
  for (Waiter* waiter : _next) {
    waiter->_inNext = false;
    waiter->_due = _now;
    Push(*waiter);
  }
  _next.clear();

  struct Updating {
    explicit Updating(bool& flag) : Flag(flag) { Flag = true; }
    ~Updating() { Flag = false; }
    bool& Flag;
  };

  Milliseconds until = _now + elapsed;
  {
    Updating updating(_updating);
    while (!_heap.empty() && _heap.front()->_due <= until) {
      Waiter& waiter = PopFirst();
      // The waiter's own time: what it waits for next counts from there
      _now = waiter._due;
      waiter.Due();
    }
  }
  _now = until;
}

bool GameClock::Before(Waiter const& a, Waiter const& b) noexcept {
  if (a._due != b._due)
    return a._due < b._due;
  return a._order < b._order;
}

void GameClock::Place(std::size_t slot, Waiter* waiter) noexcept {
  _heap[slot] = waiter;
  waiter->_slot = slot;
}

void GameClock::Push(Waiter& waiter) {
  _heap.push_back(&waiter);
  waiter._slot = _heap.size() - 1;
  SiftUp(waiter._slot);
}

GameClock::Waiter& GameClock::PopFirst() noexcept {
  Waiter& first = *_heap.front();
  Remove(first);
  return first;
}

void GameClock::Remove(Waiter& waiter) noexcept {
  std::size_t slot = std::exchange(waiter._slot, Waiter::NotWaiting);
  if (waiter._inNext) {
    // Order among these is kept by _order, not by place: the last one fills the gap
    waiter._inNext = false;
    Waiter* last = _next.back();
    _next.pop_back();
    if (last != &waiter) {
      _next[slot] = last;
      last->_slot = slot;
    }
    return;
  }

  Waiter* last = _heap.back();
  _heap.pop_back();
  if (last == &waiter)
    return;
  Place(slot, last);
  SiftUp(slot);
  SiftDown(last->_slot);
}

void GameClock::SiftUp(std::size_t slot) noexcept {
  Waiter* waiter = _heap[slot];
  while (slot > 0) {
    std::size_t parent = (slot - 1) / 2;
    if (!Before(*waiter, *_heap[parent]))
      break;
    Place(slot, _heap[parent]);
    slot = parent;
  }
  Place(slot, waiter);
}

void GameClock::SiftDown(std::size_t slot) noexcept {
  Waiter* waiter = _heap[slot];
  std::size_t size = _heap.size();
  for (;;) {
    std::size_t child = slot * 2 + 1;
    if (child >= size)
      break;
    if (child + 1 < size && Before(*_heap[child + 1], *_heap[child]))
      ++child;
    if (!Before(*_heap[child], *waiter))
      break;
    Place(slot, _heap[child]);
    slot = child;
  }
  Place(slot, waiter);
}
}  // namespace Rooftree
