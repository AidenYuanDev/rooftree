/*
 * This file is part of Rooftree, under the GNU GPL, version 3 or later: see COPYING.
 */

#include "ServerSession.h"

#include "Log.h"
#include "SessionMgr.h"

namespace Rooftree::Server {
Session::Session(SessionMgr& sessionMgr, std::string key, boost::asio::ip::address remoteAddress)
    : _sessionMgr(sessionMgr),
      _key(std::move(key)),
      _remoteAddress(std::move(remoteAddress)),
      _lastActivity(TimePoint::clock::now()),
      _coroutines([this](std::exception_ptr error) {
        RT_LOG_ERROR(
            "server", "Session {}: a coroutine threw: {}", GetKey(), DescribeException(error));
      }) {}

Session::~Session() = default;

std::string const& Session::GetSessionClass() const {
  return _sessionMgr.GetClass(*this).Name;
}

void Session::PostWork(std::function<void()> work) {
  _sessionMgr._workers->PostWork(std::move(work));
}

void Session::PostCompletion(std::function<void(Session&)> completion) {
  _sessionMgr._completions.add({.Target = this, .Callback = std::move(completion)});
}

std::string DescribeException(std::exception_ptr error) {
  try {
    std::rethrow_exception(error);
  } catch (std::exception const& e) {
    return e.what();
  } catch (...) {
    return "not a std::exception";
  }
}
}  // namespace Rooftree::Server
