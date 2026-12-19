/*
 * This file is part of Rooftree, under the GNU GPL, version 3 or later: see COPYING.
 */

#include "TimerResolution.h"

#ifdef _WIN32
#include <windows.h>
// After windows.h
#include <timeapi.h>

namespace Rooftree {
// The system counts them
TimerResolution::TimerResolution() {
  timeBeginPeriod(1);
}

TimerResolution::~TimerResolution() {
  timeEndPeriod(1);
}
}  // namespace Rooftree
#endif
