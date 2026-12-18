/*
 * This file is part of Rooftree, under the GNU GPL, version 3 or later: see COPYING.
 */

#pragma once

#include <concepts>
#include <type_traits>

namespace Rooftree {
// Callable with Args, giving something that converts to R
template <typename Callable, typename R, typename... Args>
concept invocable_r = std::is_invocable_r_v<R, Callable, Args...>;
}  // namespace Rooftree
