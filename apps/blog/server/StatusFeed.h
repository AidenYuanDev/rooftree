/*
 * This file is part of Rooftree, under the GNU GPL, version 3 or later: see COPYING.
 *
 * The status page's numbers pushed as they change, instead of the page asking: an admin's page that
 * watches "status" (its "page" message, BlogWebSocket.h) is told every Blog.Status.PushInterval
 *
 *   server -> {"type": "status", "now": {...}, "interval": 60, "series": {...}}
 *
 * the same as GET /api/status?since= (ServerStatus::ToJson), the series only with the samples it
 * wasn't sent yet. The page loads the day by the API first; the first push repeats the last few
 * samples, which the page already has and leaves out (web/app/lib/status.ts).
 *
 * Only the admin's: the page's "status" is taken when the connection's login is the admin's, and the
 * login is looked at again before each push, so a logout on that connection stops it. A page that no
 * longer watches it, or a closed connection, is forgotten.
 *
 * Main thread only, like everything in BlogWorld; the sends go out on the network threads.
 */

#pragma once

#include "Define.h"

#include <memory>
#include <string>
#include <unordered_map>

namespace Rooftree::Server {
class WorldWebSocket;
}

namespace Blog {
class Presence;
class ServerStatus;

class StatusFeed {
 public:
  // What a page watches for it
  static constexpr char const* Target = "status";

  // socket's page watches the status, logged in as the admin with loginHash; again (the page's
  // heartbeat) keeps where it was
  void Watch(
      std::shared_ptr<Rooftree::Server::WorldWebSocket> const& socket,
      std::string loginHash);
  // It doesn't any more
  void Unwatch(Rooftree::Server::WorldWebSocket const* socket);

  // To every page watching: status now, and the samples and live points after the ones each was sent
  void Push(ServerStatus const& status, Presence const& presence);

  std::size_t GetWatcherCount() const { return _watchers.size(); }

 private:
  struct Watcher {
    std::weak_ptr<Rooftree::Server::WorldWebSocket> Socket;
    std::string LoginHash;
    int64 Since = 0;        // the newest sample sent; ToJson's since
    int64 RecentSince = 0;  // the newest live point sent; 0: all of them, the first push
  };

  // By the connection; the weak pointer tells whether it's still the same one
  std::unordered_map<Rooftree::Server::WorldWebSocket const*, Watcher> _watchers;
};
}  // namespace Blog
