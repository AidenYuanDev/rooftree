/*
 * Environment variables for the tests: setenv, which Windows doesn't have.
 */

#pragma once

#include <cstdlib>

namespace Rooftree::Test {
// nullptr takes the variable away
inline void SetEnvironment(char const* name, char const* value) {
#ifdef _WIN32
  _putenv_s(name, value ? value : "");
#else
  value ? ::setenv(name, value, 1) : ::unsetenv(name);
#endif
}
}  // namespace Rooftree::Test
