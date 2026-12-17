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
  GameClock& root = *clock._root;
  _order = ++root._order;
  _deferredIn = 0;
  if (delay <= 0ms && root._updating) {
    _due = clock.Now();
    if (&clock == &root) {
      _inNext = true;
      _slot = root._next.size();
      root._next.push_back(this);
      return;
    }
    _deferredIn = root._updates;
    clock.Add(*this);
    return;
  }
  _due = clock.Now() + std::max(delay, 0ms);
  clock.Add(*this);
}

void GameClock::Waiter::Cancel() noexcept {
  if (!IsWaiting())
    return;
  GameClock& clock = *_clock;
  bool first = !_inNext && _slot == 0;
  clock.Remove(*this);
  if (first && clock._parent)
    clock.Follow();
}

GameClock::GameClock(GameClock& parent)
    : _root(parent._root),
      _parent(&parent),
      _offset(0ms),
      _firstDue(std::in_place, parent, *this),
      _delayEnd(std::in_place, parent, *this) {
  ++parent._children;
}

GameClock::~GameClock() {
  ASSERT(!_children, "A GameClock destroyed before the clocks under it");
  // Those still waiting stay suspended: their awaiters mustn't reach back into this
  for (Waiter* waiter : _heap)
    waiter->_slot = Waiter::NotWaiting;
  for (Waiter* waiter : _next) {
    waiter->_slot = Waiter::NotWaiting;
    waiter->_inNext = false;
  }
  if (_parent)
    --_parent->_children;
  // _firstDue and _delayEnd leave the parent as members, after this
}

Milliseconds GameClock::Now() const {
  if (!_parent)
    return _now;
  if (_pauses)
    return _stoppedAt;
  return _parent->Now() - _offset;
}

std::optional<Milliseconds> GameClock::NextDue() const {
  ASSERT(!_parent, "GameClock::NextDue of a clock under another: its root's covers it");
  ASSERT(!_updating, "GameClock::NextDue from inside an update");
  if (!_next.empty())
    return 0ms;
  if (_heap.empty())
    return std::nullopt;
  return std::max(_heap.front()->_due - _now, 0ms);
}

Milliseconds GameClock::Until() const {
  if (!_parent)
    return _updating ? _until : _now;
  if (_pauses)
    return _stoppedAt;
  return _parent->Until() - _offset;
}

void GameClock::Update(Milliseconds elapsed) {
  ASSERT(!_parent, "GameClock::Update of a clock under another: its root moves it");
  ASSERT(!_updating, "GameClock::Update from inside an update");
  ++_updates;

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

  _until = _now + elapsed;
  {
    Updating updating(_updating);
    while (!_heap.empty() && _heap.front()->_due <= _until) {
      Waiter& waiter = PopFirst();
      // The waiter's own time: what it waits for next counts from there
      _now = waiter._due;
      waiter.Due();
    }
  }
  _now = _until;
}

void GameClock::Pause() {
  ASSERT(_parent, "GameClock::Pause of the root: it moves only by Update");
  if (_pauses++ == 0) {
    _stoppedAt = _parent->Now() - _offset;
    _firstDue->Cancel();
  }
}

void GameClock::Resume() {
  ASSERT(_pauses, "GameClock::Resume without a Pause");
  if (--_pauses == 0) {
    _offset = _parent->Now() - _stoppedAt;
    Follow();
  }
}

void GameClock::Delay(Milliseconds delay) {
  ASSERT(_parent, "GameClock::Delay of the root: it moves only by Update");
  if (delay <= 0ms)
    return;
  if (_delayEnd->IsWaiting()) {
    Milliseconds left = _delayEnd->GetDue() - _parent->Now();
    _delayEnd->Cancel();
    _delayEnd->Start(left + delay);
    return;
  }
  Pause();
  _delayEnd->Start(delay);
}

bool GameClock::IsDeferred(Waiter const& waiter) const {
  return _root->_updating && waiter._deferredIn == _root->_updates;
}

void GameClock::Add(Waiter& waiter) {
  Push(waiter);
  if (_parent && _heap.front() == &waiter)
    Follow();
}

void GameClock::Follow() {
  FirstDue& firstDue = *_firstDue;
  firstDue.Cancel();
  if (_pauses || _heap.empty())
    return;

  // In the parent with the first one's order, so the whole tree keeps one order
  Waiter const& first = *_heap.front();
  GameClock& parent = *_parent;
  firstDue._order = first._order;
  firstDue._deferredIn = 0;
  if (IsDeferred(first)) {
    // A wait of 0 started in this update: in the parent's next one too
    firstDue._due = parent.Now();
    if (!parent._parent) {
      firstDue._inNext = true;
      firstDue._slot = parent._next.size();
      parent._next.push_back(&firstDue);
      return;
    }
    firstDue._deferredIn = first._deferredIn;
    parent.Add(firstDue);
    return;
  }
  // Not before the parent's now: a clock that stood still doesn't move time back
  firstDue._due = std::max(first._due + _offset, parent.Now());
  parent.Add(firstDue);
}

void GameClock::FirstIsDue() {
  // The parent's now is the first one's time, in this clock's
  Waiter& first = PopFirst();
  Follow();
  first.Due();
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
