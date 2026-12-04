/*
 * This file is part of Rooftree, under the GNU GPL, version 3 or later: see COPYING.
 */

#include "FuturePoller.h"

namespace Rooftree {
FuturePoller::~FuturePoller() {
  // Those still waiting stay suspended: their awaiters mustn't reach back into this
  while (_waiting.IsLinked())
    _waiting.Next->Unlink();
}

void FuturePoller::Poll() {
  // The ready ones out first: resuming one may start another wait (to _waiting, for the next call)
  // or destroy another waiter, ready or not (it unlinks itself from the list it is in)
  Link ready;
  for (Link* link = _waiting.Next; link != &_waiting;) {
    Link* next = link->Next;
    if (static_cast<Waiter*>(link)->IsReady()) {
      link->Unlink();
      link->LinkBefore(ready);
    }
    link = next;
  }

  while (ready.IsLinked()) {
    auto* waiter = static_cast<Waiter*>(ready.Next);
    waiter->Unlink();
    waiter->_coroutine.resume();
  }
}

std::size_t FuturePoller::Size() const {
  std::size_t size = 0;
  for (Link const* link = _waiting.Next; link != &_waiting; link = link->Next)
    ++size;
  return size;
}
}  // namespace Rooftree
