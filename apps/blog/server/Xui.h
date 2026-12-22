/*
 * This file is part of Rooftree, under the GNU GPL, version 3 or later: see COPYING.
 *
 * The x-ui panel (3x-ui) the admin runs its proxies with, read for /zh/proxy (XuiHandlers.cpp):
 *
 *  - its clients, inbounds and nodes, from its API with a bearer token (Blog.Xui.ApiToken). The
 *    panel's tokens that may list clients may change everything too, so only GETs are sent;
 *  - each client's subscription links on its subscription server (Blog.Xui.SubUrl): sub, clash, json;
 *  - for the clients of the home inbound (Blog.Xui.Home.Inbound), three profiles of our own, served
 *    at /sub/<subId>/<profile>, the subId being the secret like the panel's own links. They open the
 *    home LAN through that inbound and leave the rest direct, and forward Sunshine's ports on
 *    127.0.0.1 for Moonlight, which can't use a proxy:
 *      v2rayn        a full Xray config (the panel's /json/ outbound), imported as a custom config
 *      mihomo        a Clash.Meta config (the panel's /clash/ proxy), with listeners
 *      shadowrocket  rules only, the node from the panel's /sub/ (policy-path); the phone's VPN
 *                    carries Moonlight without forwards
 *
 * Moonlight's RTSP needs two of Xray's policy timeouts changed, which the v2rayn profile sets:
 * uplinkOnly 0, so the server's close after each answer reaches Moonlight at once (it reads until
 * then), and downlinkOnly 30, so an answer still comes after Moonlight half-closes its side.
 *
 * The fetches block: workers only. The cache is the main thread's.
 */

#pragma once

#include "Define.h"
#include "Duration.h"
#include "Optional.h"
#include "Result.h"

#include <map>
#include <string>
#include <string_view>
#include <vector>

namespace Blog {
struct BlogSettings;
}

namespace Blog::Xui {
struct Inbound {
  uint32 Id = 0;
  std::string Remark;
  std::string Protocol;
  uint32 Port = 0;
  uint32 NodeId = 0;  // 0: the panel's own machine
  bool Enable = true;
};

struct Client {
  std::string Email;
  std::string Comment;
  std::string SubId;
  bool Enable = true;
  uint64 Up = 0;
  uint64 Down = 0;
  uint64 Total = 0;      // bytes, 0: no limit
  int64 ExpiryTime = 0;  // unix milliseconds, 0: never
  int64 LastOnline = 0;  // unix milliseconds
  std::vector<uint32> InboundIds;
};

struct Panel {
  std::vector<Client> Clients;
  std::vector<Inbound> Inbounds;
  std::map<uint32, std::string> Nodes;  // by id, their names

  Inbound const* FindInbound(uint32 id) const;
  // Whether client is on the inbound named remark
  bool IsOn(Client const& client, std::string_view remark) const;
  Client const* FindBySubId(std::string_view subId) const;
};

enum class Profile { V2rayN, Mihomo, Shadowrocket };
inline constexpr Profile Profiles[] = {Profile::V2rayN, Profile::Mihomo, Profile::Shadowrocket};
std::string_view GetProfileName(Profile profile);  // its link kind and cache key
// Its path segment and the file name a client keeps it as, both with its format's extension:
// Shadowrocket takes a config's format from its name, a .yaml one as Clash's, any other as its own
// .conf (which fails)
std::string_view GetProfilePath(Profile profile);
std::string_view GetProfileFile(Profile profile);
// By its path segment, or by its name, which the links had before
Optional<Profile> FindProfile(std::string_view path);
std::string_view GetContentType(Profile profile);

// Worker: the panel's clients, inbounds and nodes
Rooftree::Result<Panel> FetchPanel(BlogSettings const& settings);

// Worker: the profile of the client with subId, its node read from the subscription server.
// publicOrigin: where the profile itself is served, for Shadowrocket's update-url
Rooftree::Result<std::string> BuildProfile(
    BlogSettings const& settings,
    Profile profile,
    std::string const& subId,
    std::string const& publicOrigin);

// The links of a client: the panel's three, and the home profiles when it is an enabled client of the
// home inbound (home), the only ones /sub/ answers
struct Link {
  std::string Kind;
  std::string Url;
};
std::vector<Link> GetLinks(
    BlogSettings const& settings,
    std::string const& publicOrigin,
    Client const& client,
    bool home);

// An SVG of text as a QR code; none if it doesn't fit one
Optional<std::string> RenderQrSvg(std::string const& text);

// Main thread: what was fetched last, kept for Blog.Xui.CacheLifetime, then still answered while the
// panel can't be reached
class Cache {
 public:
  struct Entry {
    TimePoint FetchedAt;
    std::string Body;
  };

  Panel const* GetPanel() const { return _panel ? &*_panel : nullptr; }
  bool IsPanelFresh(Seconds lifetime) const;
  void SetPanel(Panel panel);

  Entry const* FindProfile(std::string const& key) const;
  void SetProfile(std::string key, std::string body);

  // Settings changed (SIGHUP): another panel, maybe
  void Clear();

 private:
  Optional<Panel> _panel;
  TimePoint _panelFetchedAt;
  std::map<std::string, Entry, std::less<>> _profiles;  // "<subId>/<profile>"
};
}  // namespace Blog::Xui
