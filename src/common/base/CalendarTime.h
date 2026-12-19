/*
 * This file is part of Rooftree, under the GNU GPL, version 3 or later: see COPYING.
 *
 * time_t to a calendar's fields, any thread: localtime_r and gmtime_r, which Windows spells
 * differently.
 */

#pragma once

#include <ctime>

namespace Rooftree {
inline std::tm ToLocalTime(std::time_t time) {
  std::tm fields{};
#ifdef _WIN32
  localtime_s(&fields, &time);
#else
  localtime_r(&time, &fields);
#endif
  return fields;
}

inline std::tm ToUtcTime(std::time_t time) {
  std::tm fields{};
#ifdef _WIN32
  gmtime_s(&fields, &time);
#else
  gmtime_r(&time, &fields);
#endif
  return fields;
}
}  // namespace Rooftree
