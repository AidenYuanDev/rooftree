/*
 * This file is part of Rooftree, under the GNU GPL, version 3 or later: see COPYING.
 *
 * So many bytes a second, shared by whoever reserves from the same one: Reserve says how long to
 * wait before passing the bytes on. The waits queue up behind each other, so the total is kept
 * however many ask. Up to Burst of unused time is kept for later.
 */

#pragma once

#include "Define.h"
#include "Duration.h"

#include <algorithm>

namespace Tunnel {
class RateLimiter {
 public:
  static constexpr Milliseconds Burst = 100ms;

  // 0: no limit
  explicit RateLimiter(uint64 bytesPerSecond) : _rate(bytesPerSecond) {}

  TimePoint::duration Reserve(std::size_t bytes, TimePoint now) {
    if (!_rate)
      return {};
    _next = std::max(_next, now - Burst);
    _next += std::chrono::duration_cast<TimePoint::duration>(
        std::chrono::duration<double>(double(bytes) / double(_rate)));
    return std::max(_next - now, TimePoint::duration());
  }

 private:
  uint64 _rate;
  TimePoint _next;  // when everything reserved has passed
};
}  // namespace Tunnel
