/*
 * This file is part of Rooftree, under the GNU GPL, version 3 or later: see COPYING.
 *
 * The x-ui panel's clients for the admin (GET /api/admin/xui, /zh/proxy), their links' QR codes
 * (GET /api/admin/xui/qr) and the home profiles anyone with a client's subId fetches
 * (GET /sub/{subId}/{profile}): see Xui.h.
 *
 * What the panel answered is kept for Blog.Xui.CacheLifetime; when it can't be reached, the last
 * answer is used however old it is, so a subscription keeps updating while the panel restarts.
 */

#include "BlogSession.h"
#include "BlogWorld.h"
#include "Xui.h"

namespace http = boost::beast::http;

using Rooftree::Server::Session;

namespace Blog {
namespace {
constexpr std::size_t MaxQrText = 1024;

// The panel's lists, fresh or as fetched now; the stale ones when it can't be reached. Main thread
Rooftree::Task<Rooftree::Result<Xui::Panel>> LoadPanel(Session& session) {
  Xui::Cache& cache = sWorld->GetXuiCache();
  BlogSettings const& settings = sWorld->GetSettings();
  if (cache.IsPanelFresh(settings.XuiCacheLifetime))
    co_return *cache.GetPanel();

  Rooftree::Result<Xui::Panel> panel =
      co_await session.OnWorker([settings]() { return Xui::FetchPanel(settings); });
  if (panel) {
    cache.SetPanel(*panel);
    co_return panel;
  }
  RT_LOG_WARN("blog.xui", "x-ui's lists: {}", panel.error());
  if (Xui::Panel const* stale = cache.GetPanel())
    co_return *stale;
  co_return panel;
}

std::string const& GetPublicOrigin() {
  return sWorld->GetSettings().PublicOrigin;
}

// The node an inbound runs on, by name; empty for the panel's own machine
std::string NodeName(Xui::Panel const& panel, Xui::Inbound const& inbound) {
  if (!inbound.NodeId)
    return {};
  auto itr = panel.Nodes.find(inbound.NodeId);
  return itr != panel.Nodes.end() ? itr->second : std::to_string(inbound.NodeId);
}
}  // namespace

Rooftree::Task<void> AdminXui(Session& session, ApiRequest request) {
  BlogSettings const& settings = sWorld->GetSettings();
  boost::json::value const* panelUrl = sWorld->GetSiteProfile().if_contains("xuiUrl");
  std::string const panelLink =
      panelUrl && panelUrl->is_string() ? std::string(panelUrl->get_string()) : std::string();

  flatbuffers::FlatBufferBuilder builder;
  if (settings.XuiApiUrl.empty()) {
    builder.Finish(
        Admin::CreateXuiDirect(builder, false, panelLink.c_str(), settings.XuiHomeInbound.c_str()));
    co_return request->Respond(builder);
  }

  Rooftree::Result<Xui::Panel> panel = co_await LoadPanel(session);
  if (!panel)
    co_return request->RespondError(http::status::bad_gateway, "xui_unavailable", panel.error());

  std::vector<flatbuffers::Offset<Admin::XuiClient>> clients;
  for (Xui::Client const& client : panel->Clients) {
    std::vector<flatbuffers::Offset<Admin::XuiInbound>> inbounds;
    for (uint32 id : client.InboundIds) {
      if (Xui::Inbound const* inbound = panel->FindInbound(id)) {
        inbounds.push_back(
            Admin::CreateXuiInboundDirect(
                builder, inbound->Id, inbound->Remark.c_str(), inbound->Protocol.c_str(),
                inbound->Port, NodeName(*panel, *inbound).c_str(), inbound->Enable));
      }
    }
    std::vector<flatbuffers::Offset<Admin::XuiLink>> links;
    for (Xui::Link const& link : Xui::GetLinks(
             settings, GetPublicOrigin(), client,
             client.Enable && panel->IsOn(client, settings.XuiHomeInbound))) {
      links.push_back(Admin::CreateXuiLinkDirect(builder, link.Kind.c_str(), link.Url.c_str()));
    }
    clients.push_back(
        Admin::CreateXuiClientDirect(
            builder,
            client.Email.c_str(),
            client.Comment.c_str(),
            client.Enable,
            client.Up,
            client.Down,
            client.Total,
            client.ExpiryTime,
            client.LastOnline,
            &inbounds,
            &links));
  }
  builder.Finish(
      Admin::CreateXuiDirect(
          builder, true, panelLink.c_str(), settings.XuiHomeInbound.c_str(), &clients));
  request->Respond(builder);
}

Rooftree::Task<void> AdminXuiQr(Session& /*session*/, ApiRequest request) {
  Admin::XuiQrRequest const& in = request->Get<Admin::XuiQrRequest>();
  std::string text = in.text() ? in.text()->str() : std::string();
  Optional<std::string> svg;
  if (!text.empty() && text.size() <= MaxQrText)
    svg = Xui::RenderQrSvg(text);
  if (!svg) {
    co_return request->RespondError(
        http::status::bad_request, "validation_failed", {}, {{"text", "invalid"}});
  }

  flatbuffers::FlatBufferBuilder builder;
  builder.Finish(Admin::CreateXuiQrDirect(builder, svg->c_str()));
  request->Respond(builder);
}

Rooftree::Task<void> BlogSession::HandleXuiProfile(Request request) {
  BlogSettings const& settings = sWorld->GetSettings();
  std::string const subId(request->GetPathParameter("subId"));
  Optional<Xui::Profile> profile = Xui::FindProfile(request->GetPathParameter("profile"));
  // Nothing says whether the feature is on, nor whether a subId is the panel's
  if (settings.XuiApiUrl.empty() || !profile || subId.empty())
    co_return request->RespondError(http::status::not_found, "not_found");

  Rooftree::Result<Xui::Panel> panel = co_await LoadPanel(*this);
  if (!panel)
    co_return request->RespondError(http::status::bad_gateway, "xui_unavailable");
  Xui::Client const* client = panel->FindBySubId(subId);
  if (!client || !client->Enable || !panel->IsOn(*client, settings.XuiHomeInbound))
    co_return request->RespondError(http::status::not_found, "not_found");

  Xui::Cache& cache = sWorld->GetXuiCache();
  std::string const key = subId + "/" + std::string(Xui::GetProfileName(*profile));
  std::string body;
  Xui::Cache::Entry const* cached = cache.FindProfile(key);
  if (cached && std::chrono::steady_clock::now() - cached->FetchedAt < settings.XuiCacheLifetime) {
    body = cached->Body;
  } else {
    Rooftree::Result<std::string> built =
        co_await OnWorker([settings, profile = *profile, subId, origin = settings.PublicOrigin]() {
          return Xui::BuildProfile(settings, profile, subId, origin);
        });
    if (built) {
      body = *built;
      sWorld->GetXuiCache().SetProfile(key, std::move(*built));
    } else {
      RT_LOG_WARN("blog.xui", "The {} profile: {}", Xui::GetProfileName(*profile), built.error());
      // Looked up again: the cache may have changed while the worker ran
      Xui::Cache::Entry const* stale = sWorld->GetXuiCache().FindProfile(key);
      if (!stale)
        co_return request->RespondError(http::status::bad_gateway, "xui_unavailable");
      body = stale->Body;
    }
  }

  Rooftree::Net::Http::Response& response = request->GetResponse();
  response.result(http::status::ok);
  response.set(http::field::content_type, Xui::GetContentType(*profile));
  // Clash clients name the profile after it, and fetch it again daily
  response.set(
      http::field::content_disposition,
      Rooftree::StringFormat("attachment; filename*=UTF-8''{}", Xui::GetProfileFile(*profile)));
  response.set("profile-update-interval", "24");
  response.set(http::field::cache_control, "no-store");
  response.body() = std::move(body);
  request->Respond();
}
}  // namespace Blog
