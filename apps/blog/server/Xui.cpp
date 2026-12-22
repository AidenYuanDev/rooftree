/*
 * This file is part of Rooftree, under the GNU GPL, version 3 or later: see COPYING.
 */

#include "Xui.h"

#include "BlogSettings.h"
#include "HttpClient.h"
#include "StringFormat.h"

#include <boost/json.hpp>
#include <qrencode.h>
#include <yaml-cpp/yaml.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <memory>

namespace Blog::Xui {
namespace {
namespace json = boost::json;

// What Moonlight connects to on 127.0.0.1, all to the Sunshine host's same port
struct Forward {
  std::string_view Name;
  std::string_view Network;  // tcp or udp
  uint16 Port;
};
constexpr Forward SunshineForwards[] = {
    {"sunshine-47984", "tcp", 47984}, {"sunshine-47989", "tcp", 47989},
    {"sunshine-48010", "tcp", 48010}, {"sunshine-47998", "udp", 47998},
    {"sunshine-47999", "udp", 47999}, {"sunshine-48000", "udp", 48000},
};
// The router's page, on 127.0.0.1:10080
constexpr uint16 RouterPort = 10080;
// v2rayN's system proxy (its PAC included) points at it
constexpr uint16 ProxyPort = 10808;

// Moonlight's RTSP through Xray: see Xui.h
json::object RtspPolicy() {
  return {{"handshake", 4}, {"connIdle", 300}, {"uplinkOnly", 0}, {"downlinkOnly", 30}};
}

int64 Int(json::object const& object, std::string_view key) {
  json::value const* value = object.if_contains(key);
  if (!value)
    return 0;
  if (value->is_int64())
    return value->get_int64();
  if (value->is_uint64())
    return int64(value->get_uint64());
  if (value->is_double())
    return int64(value->get_double());
  return 0;
}

std::string Str(json::object const& object, std::string_view key) {
  json::value const* value = object.if_contains(key);
  return value && value->is_string() ? std::string(value->get_string()) : std::string();
}

bool Bool(json::object const& object, std::string_view key, bool fallback) {
  json::value const* value = object.if_contains(key);
  return value && value->is_bool() ? value->get_bool() : fallback;
}

// GET of the panel's API: its obj, an array
Rooftree::Result<json::array> GetList(BlogSettings const& settings, std::string_view path) {
  std::string url = settings.XuiApiUrl + std::string(path);
  Rooftree::Server::HttpClientResponse response = Rooftree::Server::HttpFetch(
      {.Url = url,
       .Headers =
           {{"Authorization", "Bearer " + settings.XuiApiToken}, {"Accept", "application/json"}},
       .MaxResponseSize = 16 * 1024 * 1024});
  if (response.Status != 200) {
    return std::unexpected(
        response.Status ? Rooftree::StringFormat("x-ui answered {} to {}", response.Status, path)
                        : response.Error);
  }

  boost::system::error_code error;
  json::value body = json::parse(response.Body, error);
  if (error || !body.is_object())
    return std::unexpected(Rooftree::StringFormat("x-ui didn't answer JSON to {}", path));
  json::object const& object = body.get_object();
  if (!Bool(object, "success", false)) {
    return std::unexpected(Rooftree::StringFormat("x-ui refused {}: {}", path, Str(object, "msg")));
  }
  json::value const* list = object.if_contains("obj");
  if (!list || list->is_null())
    return json::array();
  if (!list->is_array())
    return std::unexpected(Rooftree::StringFormat("x-ui's {} isn't a list", path));
  return list->get_array();
}

// A GET of the subscription server: the body
Rooftree::Result<std::string> GetSubscription(
    BlogSettings const& settings,
    std::string_view kind,
    std::string const& subId) {
  Rooftree::Server::HttpClientResponse response = Rooftree::Server::HttpFetch(
      {.Url = Rooftree::StringFormat("{}/{}/{}", settings.XuiSubUrl, kind, subId),
       .MaxResponseSize = 16 * 1024 * 1024});
  if (response.Status != 200) {
    return std::unexpected(
        response.Status ? Rooftree::StringFormat(
                              "x-ui's subscription answered {} to /{}/", response.Status, kind)
                        : response.Error);
  }
  return std::move(response.Body);
}

// The panel names a node's entry by its inbound's remark, or the remark and more ("Home-reality",
// "Home-reality-me"), depending on its remark template
bool IsNamed(std::string_view name, std::string_view remark) {
  return name == remark ||
         (name.starts_with(remark) && name.size() > remark.size() && name[remark.size()] == '-');
}

// The panel's /json/: a full Xray config per node, the home one's proxy outbound kept with our
// forwards, routing and policy around it
Rooftree::Result<std::string> BuildV2rayN(BlogSettings const& settings, std::string const& subId) {
  Rooftree::Result<std::string> body = GetSubscription(settings, "json", subId);
  if (!body)
    return std::unexpected(body.error());

  boost::system::error_code error;
  json::value configs = json::parse(*body, error);
  if (error)
    return std::unexpected("x-ui's /json/ isn't JSON");
  if (configs.is_object())
    configs = json::array{configs};
  if (!configs.is_array())
    return std::unexpected("x-ui's /json/ isn't a list");

  json::object const* proxy = nullptr;
  for (json::value const& config : configs.get_array()) {
    if (!config.is_object() ||
        !IsNamed(Str(config.get_object(), "remarks"), settings.XuiHomeInbound))
      continue;
    if (json::value const* outbounds = config.get_object().if_contains("outbounds");
        outbounds && outbounds->is_array()) {
      for (json::value const& outbound : outbounds->get_array()) {
        if (outbound.is_object() && Str(outbound.get_object(), "tag") == "proxy")
          proxy = &outbound.get_object();
      }
    }
    if (proxy)
      break;
  }
  if (!proxy)
    return std::unexpected(
        Rooftree::StringFormat("x-ui's /json/ has no {}", settings.XuiHomeInbound));

  json::array inbounds{json::object{
      {"tag", "socks"},
      {"listen", "127.0.0.1"},
      {"port", ProxyPort},
      {"protocol", "mixed"},
      {"settings", {{"auth", "noauth"}, {"udp", true}}},
      {"sniffing", {{"enabled", true}, {"destOverride", {"http", "tls"}}, {"routeOnly", true}}}}};
  json::array forwarded;
  auto forward = [&](std::string_view tag, std::string_view network, uint16 port,
                     std::string const& host, uint16 hostPort) {
    inbounds.push_back(
        json::object{
            {"tag", tag},
            {"listen", "127.0.0.1"},
            {"port", port},
            {"protocol", "dokodemo-door"},
            {"settings", {{"address", host}, {"port", hostPort}, {"network", network}}}});
    forwarded.push_back(json::string(tag));
  };
  for (Forward const& sunshine : SunshineForwards)
    forward(sunshine.Name, sunshine.Network, sunshine.Port, settings.XuiHomeHost, sunshine.Port);
  forward("router-web", "tcp", RouterPort, settings.XuiHomeRouter, 80);

  // The panel's outbounds use a level of their own (8), its policy short timeouts: both get ours
  json::object levels{{"0", RtspPolicy()}, {"8", RtspPolicy()}};
  if (json::value const* outboundSettings = proxy->if_contains("settings");
      outboundSettings && outboundSettings->is_object()) {
    int64 level = Int(outboundSettings->get_object(), "level");
    levels[std::to_string(level)] = RtspPolicy();
  }

  json::object config{
      {"remarks", "Home-sunshine"},
      {"log", {{"loglevel", "warning"}}},
      {"inbounds", std::move(inbounds)},
      {"outbounds",
       {*proxy, json::object{{"tag", "direct"}, {"protocol", "freedom"}},
        json::object{{"tag", "block"}, {"protocol", "blackhole"}}}},
      {"routing",
       {{"domainStrategy", "AsIs"},
        {"rules",
         {json::object{{"type", "field"}, {"inboundTag", forwarded}, {"outboundTag", "proxy"}},
          json::object{{"type", "field"}, {"ip", {settings.XuiHomeLan}}, {"outboundTag", "proxy"}},
          json::object{{"type", "field"}, {"network", "tcp,udp"}, {"outboundTag", "direct"}}}}}},
      {"policy", {{"levels", std::move(levels)}}}};
  // A list, as the panel's /json/ answers: v2rayN imports each as a custom config
  return json::serialize(json::array{std::move(config)});
}

// The panel's /clash/: its proxies, the home one kept in our Clash.Meta config. A node of the panel's
// own rather than a proxy-provider of its subscription: any Clash client reads it
// The rules after the home LAN, in both profiles: the LAN and China direct, the rest through the node
// picked in PROXY. Mihomo's geo data from jsDelivr, which answers in China where GitHub may not
constexpr std::string_view GeoBase =
    "https://testingcf.jsdelivr.net/gh/MetaCubeX/meta-rules-dat@release";
constexpr std::array<std::string_view, 6> PrivateRanges = {"10.0.0.0/8",     "172.16.0.0/12",
                                                           "192.168.0.0/16", "100.64.0.0/10",
                                                           "127.0.0.0/8",    "169.254.0.0/16"};

// All the client's nodes from the panel's /clash/: HOME the home inbound's, for the home LAN and
// Sunshine's ports; PROXY every one, for the rest
// The client's nodes from the panel's /clash/, and the names of the home inbound's among them
struct ClashNodes {
  std::vector<YAML::Node> Proxies;
  std::vector<std::string> Names;
  std::vector<std::string> HomeNames;
};

Rooftree::Result<ClashNodes> LoadClashNodes(
    BlogSettings const& settings,
    std::string const& subId) {
  Rooftree::Result<std::string> body = GetSubscription(settings, "clash", subId);
  if (!body)
    return std::unexpected(body.error());

  ClashNodes nodes;
  try {
    YAML::Node clash = YAML::Load(*body);
    for (YAML::Node const& node : clash["proxies"]) {
      if (!node["name"])
        continue;
      std::string name = node["name"].as<std::string>();
      if (IsNamed(name, settings.XuiHomeInbound))
        nodes.HomeNames.push_back(name);
      nodes.Names.push_back(std::move(name));
      nodes.Proxies.push_back(YAML::Clone(node));
    }
  } catch (YAML::Exception const& e) {
    return std::unexpected(Rooftree::StringFormat("x-ui's /clash/ isn't YAML: {}", e.what()));
  }
  if (nodes.HomeNames.empty())
    return std::unexpected(
        Rooftree::StringFormat("x-ui's /clash/ has no {}", settings.XuiHomeInbound));
  return nodes;
}

Rooftree::Result<std::string> BuildMihomo(BlogSettings const& settings, std::string const& subId) {
  Rooftree::Result<ClashNodes> loaded = LoadClashNodes(settings, subId);
  if (!loaded)
    return std::unexpected(loaded.error());
  auto& [proxies, names, homeNames] = *loaded;

  YAML::Emitter out;
  out << YAML::BeginMap;
  out << YAML::Key << "mixed-port" << YAML::Value << 7890;
  out << YAML::Key << "allow-lan" << YAML::Value << false;
  out << YAML::Key << "mode" << YAML::Value << "rule";
  out << YAML::Key << "log-level" << YAML::Value << "warning";
  out << YAML::Key << "ipv6" << YAML::Value << false;
  out << YAML::Key << "geodata-mode" << YAML::Value << true;
  out << YAML::Key << "geo-auto-update" << YAML::Value << true;
  out << YAML::Key << "geo-update-interval" << YAML::Value << 168;
  out << YAML::Key << "geox-url" << YAML::Value << YAML::BeginMap;
  for (auto [key, file] :
       {std::pair{"geoip", "geoip.dat"}, std::pair{"geosite", "geosite.dat"},
        std::pair{"mmdb", "country.mmdb"}})
    out << YAML::Key << key << YAML::Value << Rooftree::StringFormat("{}/{}", GeoBase, file);
  out << YAML::EndMap;
  out << YAML::Key << "proxies" << YAML::Value << YAML::BeginSeq;
  for (YAML::Node const& proxy : proxies)
    out << proxy;
  out << YAML::EndSeq;
  out << YAML::Key << "proxy-groups" << YAML::Value << YAML::BeginSeq;
  auto group = [&](std::string_view name, std::vector<std::string> const& members) {
    out << YAML::BeginMap << YAML::Key << "name" << YAML::Value << std::string(name) << YAML::Key
        << "type" << YAML::Value << "select" << YAML::Key << "proxies" << YAML::Value << YAML::Flow
        << members << YAML::EndMap;
  };
  std::vector<std::string> all = names;
  all.emplace_back("DIRECT");
  group("PROXY", all);
  group("HOME", homeNames);
  out << YAML::EndSeq;
  out << YAML::Key << "listeners" << YAML::Value << YAML::BeginSeq;
  auto listener = [&](std::string_view name, std::string_view network, uint16 port,
                      std::string const& target) {
    out << YAML::Flow << YAML::BeginMap;
    out << YAML::Key << "name" << YAML::Value << std::string(name);
    out << YAML::Key << "type" << YAML::Value << "tunnel";
    out << YAML::Key << "listen" << YAML::Value << "127.0.0.1";
    out << YAML::Key << "port" << YAML::Value << port;
    out << YAML::Key << "network" << YAML::Value << YAML::Flow << YAML::BeginSeq
        << std::string(network) << YAML::EndSeq;
    out << YAML::Key << "target" << YAML::Value << target;
    out << YAML::Key << "proxy" << YAML::Value << "HOME";
    out << YAML::EndMap;
  };
  for (Forward const& sunshine : SunshineForwards) {
    listener(
        sunshine.Name, sunshine.Network, sunshine.Port,
        Rooftree::StringFormat("{}:{}", settings.XuiHomeHost, sunshine.Port));
  }
  listener("router-web", "tcp", RouterPort, settings.XuiHomeRouter + ":80");
  out << YAML::EndSeq;
  out << YAML::Key << "rules" << YAML::Value << YAML::BeginSeq;
  out << Rooftree::StringFormat("IP-CIDR,{},HOME,no-resolve", settings.XuiHomeLan);
  for (std::string_view range : PrivateRanges)
    out << Rooftree::StringFormat("IP-CIDR,{},DIRECT,no-resolve", range);
  out << "GEOSITE,private,DIRECT" << "GEOSITE,cn,DIRECT" << "GEOIP,CN,DIRECT" << "MATCH,PROXY";
  out << YAML::EndSeq;
  out << YAML::EndMap;
  if (!out.good())
    return std::unexpected(Rooftree::StringFormat("the mihomo profile: {}", out.GetLastError()));
  return Rooftree::StringFormat(
      "# The home LAN through {}, Sunshine's ports on 127.0.0.1; China direct, the rest through "
      "the node picked in PROXY\n{}\n",
      homeNames.front(), out.c_str());
}

// The host of a URL: "https://a.example.com:2096/x" -> "a.example.com"
std::string_view GetHost(std::string_view url) {
  if (size_t scheme = url.find("://"); scheme != std::string_view::npos)
    url.remove_prefix(scheme + 3);
  return url.substr(0, url.find_first_of(":/"));
}

// A Clash config, which Shadowrocket imports with its nodes (its own .conf has none, and no
// policy-path, Surge's, to download them): every node of the client, HOME the home inbound's for the
// home LAN, the rest to PROXY, Shadowrocket's own policy for the node selected on its home page (no
// group of that name, which would hide it). Without support-x25519mlkem768: with it Shadowrocket's
// REALITY handshake fails. Its rule types: no GEOSITE, so DOMAIN-SUFFIX cn; MATCH becomes FINAL
Rooftree::Result<std::string> BuildShadowrocket(
    BlogSettings const& settings,
    std::string const& subId,
    std::string const& publicOrigin) {
  Rooftree::Result<ClashNodes> loaded = LoadClashNodes(settings, subId);
  if (!loaded)
    return std::unexpected(loaded.error());
  for (YAML::Node& proxy : loaded->Proxies) {
    if (YAML::Node reality = proxy["reality-opts"]; reality && reality.IsMap())
      reality.remove("support-x25519mlkem768");
  }

  YAML::Emitter out;
  out << YAML::BeginMap;
  out << YAML::Key << "proxies" << YAML::Value << YAML::BeginSeq;
  for (YAML::Node const& proxy : loaded->Proxies)
    out << proxy;
  out << YAML::EndSeq;
  out << YAML::Key << "proxy-groups" << YAML::Value << YAML::BeginSeq << YAML::BeginMap << YAML::Key
      << "name" << YAML::Value << "HOME" << YAML::Key << "type" << YAML::Value << "select"
      << YAML::Key << "proxies" << YAML::Value << YAML::Flow << loaded->HomeNames << YAML::EndMap
      << YAML::EndSeq;
  out << YAML::Key << "rules" << YAML::Value << YAML::BeginSeq;
  // The subscriptions' servers direct, not through a node they may be updating
  std::vector<std::string_view> hosts;
  for (std::string_view host : {GetHost(publicOrigin), GetHost(settings.XuiSubUrl)}) {
    if (!host.empty() && std::ranges::find(hosts, host) == hosts.end()) {
      hosts.push_back(host);
      out << Rooftree::StringFormat("DOMAIN,{},DIRECT", host);
    }
  }
  out << Rooftree::StringFormat("IP-CIDR,{},HOME,no-resolve", settings.XuiHomeLan);
  for (std::string_view range : PrivateRanges)
    out << Rooftree::StringFormat("IP-CIDR,{},DIRECT,no-resolve", range);
  out << "DOMAIN-SUFFIX,cn,DIRECT" << "GEOIP,CN,DIRECT" << "MATCH,PROXY";
  out << YAML::EndSeq;
  out << YAML::EndMap;
  if (!out.good())
    return std::unexpected(
        Rooftree::StringFormat("the Shadowrocket profile: {}", out.GetLastError()));
  return Rooftree::StringFormat(
      "# Shadowrocket, imported on its config page: the home LAN through {}; China direct, the rest "
      "through the node selected on the home page\n{}\n",
      loaded->HomeNames.front(), out.c_str());
}
}  // namespace

Inbound const* Panel::FindInbound(uint32 id) const {
  auto itr = std::ranges::find(Inbounds, id, &Inbound::Id);
  return itr != Inbounds.end() ? &*itr : nullptr;
}

bool Panel::IsOn(Client const& client, std::string_view remark) const {
  return std::ranges::any_of(client.InboundIds, [&](uint32 id) {
    Inbound const* inbound = FindInbound(id);
    return inbound && inbound->Remark == remark;
  });
}

Client const* Panel::FindBySubId(std::string_view subId) const {
  if (subId.empty())
    return nullptr;
  auto itr = std::ranges::find(Clients, subId, &Client::SubId);
  return itr != Clients.end() ? &*itr : nullptr;
}

std::string_view GetProfileName(Profile profile) {
  switch (profile) {
    case Profile::V2rayN:
      return "v2rayn";
    case Profile::Mihomo:
      return "mihomo";
    case Profile::Shadowrocket:
      return "shadowrocket";
  }
  return {};
}

std::string_view GetProfilePath(Profile profile) {
  switch (profile) {
    case Profile::V2rayN:
      return "v2rayn.json";
    case Profile::Mihomo:
      return "mihomo.yaml";
    case Profile::Shadowrocket:
      return "shadowrocket.yaml";
  }
  return {};
}

std::string_view GetProfileFile(Profile profile) {
  return profile == Profile::V2rayN ? "home-sunshine.json" : "home-sunshine.yaml";
}

Optional<Profile> FindProfile(std::string_view path) {
  for (Profile profile : Profiles) {
    if (GetProfilePath(profile) == path || GetProfileName(profile) == path)
      return profile;
  }
  return {};
}

std::string_view GetContentType(Profile profile) {
  switch (profile) {
    case Profile::V2rayN:
      return "application/json; charset=utf-8";
    case Profile::Mihomo:
      return "text/yaml; charset=utf-8";
    case Profile::Shadowrocket:
      return "text/yaml; charset=utf-8";
  }
  return "text/plain; charset=utf-8";
}

Rooftree::Result<Panel> FetchPanel(BlogSettings const& settings) {
  Rooftree::Result<json::array> clients = GetList(settings, "/panel/api/clients/list");
  if (!clients)
    return std::unexpected(clients.error());
  Rooftree::Result<json::array> inbounds = GetList(settings, "/panel/api/inbounds/list/slim");
  if (!inbounds)
    return std::unexpected(inbounds.error());
  Rooftree::Result<json::array> nodes = GetList(settings, "/panel/api/nodes/list");
  if (!nodes)
    return std::unexpected(nodes.error());

  Panel panel;
  for (json::value const& value : *clients) {
    if (!value.is_object())
      continue;
    json::object const& row = value.get_object();
    Client client{
        .Email = Str(row, "email"),
        .Comment = Str(row, "comment"),
        .SubId = Str(row, "subId"),
        .Enable = Bool(row, "enable", true),
        .Total = uint64(std::max<int64>(0, Int(row, "totalGB"))),  // bytes, whatever its name
        .ExpiryTime = Int(row, "expiryTime")};
    if (json::value const* traffic = row.if_contains("traffic"); traffic && traffic->is_object()) {
      json::object const& used = traffic->get_object();
      client.Up = uint64(std::max<int64>(0, Int(used, "up")));
      client.Down = uint64(std::max<int64>(0, Int(used, "down")));
      client.LastOnline = Int(used, "lastOnline");
    }
    if (json::value const* ids = row.if_contains("inboundIds"); ids && ids->is_array()) {
      for (json::value const& id : ids->get_array()) {
        if (id.is_int64() || id.is_uint64())
          client.InboundIds.push_back(uint32(id.to_number<uint64>()));
      }
    }
    panel.Clients.push_back(std::move(client));
  }
  for (json::value const& value : *inbounds) {
    if (!value.is_object())
      continue;
    json::object const& row = value.get_object();
    panel.Inbounds.push_back(
        {.Id = uint32(Int(row, "id")),
         .Remark = Str(row, "remark"),
         .Protocol = Str(row, "protocol"),
         .Port = uint32(Int(row, "port")),
         .NodeId = uint32(std::max<int64>(0, Int(row, "nodeId"))),
         .Enable = Bool(row, "enable", true)});
  }
  for (json::value const& value : *nodes) {
    if (value.is_object())
      panel.Nodes[uint32(Int(value.get_object(), "id"))] = Str(value.get_object(), "name");
  }
  return panel;
}

Rooftree::Result<std::string> BuildProfile(
    BlogSettings const& settings,
    Profile profile,
    std::string const& subId,
    std::string const& publicOrigin) {
  switch (profile) {
    case Profile::V2rayN:
      return BuildV2rayN(settings, subId);
    case Profile::Mihomo:
      return BuildMihomo(settings, subId);
    case Profile::Shadowrocket:
      return BuildShadowrocket(settings, subId, publicOrigin);
  }
  return std::unexpected("no such profile");
}

std::vector<Link> GetLinks(
    BlogSettings const& settings,
    std::string const& publicOrigin,
    Client const& client,
    bool home) {
  std::vector<Link> links;
  if (client.SubId.empty())
    return links;
  if (!settings.XuiSubUrl.empty()) {
    for (std::string_view kind : {"sub", "clash", "json"}) {
      links.push_back(
          {std::string(kind),
           Rooftree::StringFormat("{}/{}/{}", settings.XuiSubUrl, kind, client.SubId)});
    }
  }
  if (home) {
    for (Profile profile : Profiles) {
      links.push_back(
          {std::string(GetProfileName(profile)),
           Rooftree::StringFormat(
               "{}/sub/{}/{}", publicOrigin, client.SubId, GetProfilePath(profile))});
    }
  }
  return links;
}

Optional<std::string> RenderQrSvg(std::string const& text) {
  std::unique_ptr<QRcode, decltype(&QRcode_free)> code(
      QRcode_encodeString(text.c_str(), 0, QR_ECLEVEL_M, QR_MODE_8, 1), &QRcode_free);
  if (!code)
    return {};

  // A module a unit, the quiet zone of four around it
  int const width = code->width;
  int const size = width + 8;
  std::string path;
  for (int y = 0; y < width; ++y) {
    for (int x = 0; x < width; ++x) {
      if (code->data[y * width + x] & 1)
        path += Rooftree::StringFormat("M{} {}h1v1h-1z", x + 4, y + 4);
    }
  }
  return Rooftree::StringFormat(
      "<svg xmlns=\"http://www.w3.org/2000/svg\" viewBox=\"0 0 {0} {0}\" shape-rendering=\"crispEdges\">"
      "<rect width=\"{0}\" height=\"{0}\" fill=\"#fff\"/><path fill=\"#000\" d=\"{1}\"/></svg>",
      size, path);
}

bool Cache::IsPanelFresh(Seconds lifetime) const {
  return _panel && std::chrono::steady_clock::now() - _panelFetchedAt < lifetime;
}

void Cache::SetPanel(Panel panel) {
  _panel = std::move(panel);
  _panelFetchedAt = std::chrono::steady_clock::now();
}

Cache::Entry const* Cache::FindProfile(std::string const& key) const {
  auto itr = _profiles.find(key);
  return itr != _profiles.end() ? &itr->second : nullptr;
}

void Cache::SetProfile(std::string key, std::string body) {
  _profiles[std::move(key)] = {std::chrono::steady_clock::now(), std::move(body)};
}

void Cache::Clear() {
  _panel.reset();
  _profiles.clear();
}
}  // namespace Blog::Xui
