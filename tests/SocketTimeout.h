/*
 * SO_RCVTIMEO and SO_SNDTIMEO on an Asio socket: its blocking reads or writes fail after the timeout.
 * Shared by tests/ and benchmarks/.
 */

#pragma once

#include <boost/asio/detail/socket_types.hpp>

#include <chrono>

namespace Rooftree::Test {
// option: SO_RCVTIMEO or SO_SNDTIMEO
template <typename Socket>
void SetSocketTimeout(Socket& socket, int option, std::chrono::milliseconds timeout) {
#ifdef _WIN32
  DWORD value = DWORD(timeout.count());
#else
  timeval value{
      .tv_sec = time_t(timeout.count() / 1000),
      .tv_usec = suseconds_t(timeout.count() % 1000 * 1000)};
#endif
  setsockopt(
      socket.native_handle(), SOL_SOCKET, option, reinterpret_cast<char const*>(&value),
      sizeof(value));
}
}  // namespace Rooftree::Test
