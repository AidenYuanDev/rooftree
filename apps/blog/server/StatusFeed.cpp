/*
 * This file is part of Rooftree, under the GNU GPL, version 3 or later: see COPYING.
 */

#include "StatusFeed.h"

#include "BlogWebSocket.h"
#include "ServerStatus.h"

namespace Blog {
namespace {
// The first push repeats this many of the newest samples: the page loaded the day by the API a
// moment before, and one may have been taken in between
constexpr std::size_t RepeatedSamples = 5;
// Not sent anything yet
constexpr int64 NotSent = -1;
}  // namespace

void StatusFeed::Watch(
    std::shared_ptr<Rooftree::Server::WorldWebSocket> const& socket,
    std::string loginHash) {
  Watcher& watcher = _watchers[socket.get()];
  // Another connection at a freed address, or this one logged in again: from the start
  if (watcher.Socket.lock() != socket || watcher.LoginHash != loginHash)
    watcher = Watcher{.Socket = socket, .LoginHash = std::move(loginHash), .Since = NotSent};
}

void StatusFeed::Unwatch(Rooftree::Server::WorldWebSocket const* socket) {
  _watchers.erase(socket);
}

void StatusFeed::Push(ServerStatus const& status, Presence const& presence) {
  std::deque<StatusSample> const& samples = status.GetSamples();
  int64 newest = samples.empty() ? 0 : samples.back().At;
  std::deque<StatusSample> const& recent = status.GetRecent();
  int64 newestRecent = recent.empty() ? 0 : recent.back().At;
  for (auto it = _watchers.begin(); it != _watchers.end();) {
    Watcher& watcher = it->second;
    std::shared_ptr<Rooftree::Server::WorldWebSocket> socket = watcher.Socket.lock();
    // Closed, or logged out (or in as someone else) since its page said it watches
    if (!socket || static_cast<BlogWebSocket const&>(*socket).GetLoginHash() != watcher.LoginHash) {
      it = _watchers.erase(it);
      continue;
    }
    if (watcher.Since == NotSent) {
      watcher.Since =
          samples.size() > RepeatedSamples ? samples[samples.size() - RepeatedSamples - 1].At : 0;
    }
    socket->SendJson("status", status.ToJson(watcher.Since, watcher.RecentSince, presence));
    watcher.Since = newest;
    watcher.RecentSince = newestRecent;
    ++it;
  }
}
}  // namespace Blog
