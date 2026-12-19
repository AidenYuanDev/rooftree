/*
 * This file is part of Rooftree, under the GNU GPL, version 3 or later: see COPYING.
 *
 * While one lives, timers and sleeps of this process are good to a millisecond. On Windows they
 * otherwise end at the system's tick, up to 16 ms late; elsewhere this is nothing. What runs every
 * millisecond or so has one: TickThread, ClockPump, UpdateLoop.
 */

#pragma once

namespace Rooftree {
class TimerResolution {
 public:
#ifdef _WIN32
  TimerResolution();
  ~TimerResolution();
#else
  TimerResolution() {}
#endif
  TimerResolution(TimerResolution const&) = delete;
  TimerResolution& operator=(TimerResolution const&) = delete;
};
}  // namespace Rooftree
