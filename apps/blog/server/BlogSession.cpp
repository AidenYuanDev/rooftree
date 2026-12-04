/*
 * This file is part of Rooftree, under the GNU GPL, version 3 or later: see COPYING.
 */

#include "BlogSession.h"

#include "ApiJson.h"
#include "ApiOperations.h"
#include "BlogDatabase.h"
#include "BlogWorld.h"
#include "Field.h"
#include "HttpRequestUtils.h"
#include "Log.h"
#include "PreparedStatement.h"
#include "QueryResult.h"
#include "SecurityUtils.h"

namespace http = boost::beast::http;
using Rooftree::Server::Sha256Hex;

namespace Blog {
namespace {
// GenerateToken(32): 43 characters of base64url
constexpr std::size_t SessionTokenLength = 43;

void SetSessionCookie(BlogSession::Request const& request, std::string_view token, Seconds maxAge) {
  BlogSettings const& settings = sWorld->GetSettings();
  Rooftree::Net::Http::SetCookie(
      request->GetResponse(), {
                                  .Name = settings.CookieName,
                                  .Value = std::string(token),
                                  .MaxAge = maxAge,
                                  .Secure = settings.CookieSecure,
                              });
}

void RespondBanned(BlogSession::Request const& request, UserRow const& user) {
  request->RespondJson(http::status::forbidden, ErrorToJson(BannedError(user)));
}

// A copy of the cache's login, which stays only while nothing else runs
Optional<AuthInfo> FindCachedAuth(std::string const& sessionHash) {
  if (AuthInfo const* auth = sWorld->FindAuth(sessionHash))
    return *auth;
  return {};
}

// Extends a session that wasn't seen for SessionRenewAfter, so active readers stay logged in
void RenewIfDue(BlogSession::Request const& request, AuthInfo const& auth, std::string_view token) {
  BlogSettings const& settings = sWorld->GetSettings();
  SystemTimePoint now = SystemTimePoint::clock::now();
  if (now - auth.LastSeenAt < settings.SessionRenewAfter)
    return;

  SystemTimePoint expiresAt = now + settings.SessionLifetime;
  BlogDatabasePreparedStatement* stmt = BlogDatabase.GetPreparedStatement(BLOG_UPD_SESSION_SEEN);
  stmt->setDate(0, expiresAt);
  stmt->setString(1, auth.SessionHash);
  BlogDatabase.Execute(stmt);

  AuthInfo renewed = auth;
  renewed.LastSeenAt = now;
  renewed.ExpiresAt = expiresAt;
  sWorld->CacheAuth(std::move(renewed));
  SetSessionCookie(request, token, settings.SessionLifetime);
}
}  // namespace

void RespondValidation(BlogSession::Request const& request, boost::json::object fields) {
  request->RespondError(http::status::bad_request, "validation_failed", {}, std::move(fields));
}

void RespondNotFound(BlogSession::Request const& request) {
  request->RespondError(http::status::not_found, "not_found");
}

void RespondInternalError(BlogSession::Request const& request) {
  request->RespondError(http::status::internal_server_error, "internal_error");
}

Rooftree::Task<void> BlogSession::RunOperation(Request request, ApiOperation const& operation) {
  Optional<AuthInfo> auth;
  switch (operation.Access) {
    case ApiAccess::Anyone:
      if (operation.CheckOrigin && !Rooftree::Server::IsSafeMethod(request->GetMethod()) &&
          !CheckOrigin(request))
        co_return;
      auth = co_await Authenticate(request);
      break;
    case ApiAccess::User:
    case ApiAccess::UserEvenBanned:
      auth = co_await RequireUser(request, operation.Access == ApiAccess::UserEvenBanned);
      if (!auth)
        co_return;
      break;
    case ApiAccess::Moderator:
      auth = co_await RequireModerator(request);
      if (!auth)
        co_return;
      break;
    case ApiAccess::Admin:
      auth = co_await RequireAdmin(request);
      if (!auth)
        co_return;
      break;
  }

  JsonRequest json = RequestFromJson(
      operation, request->GetBody(), request->GetHeader(http::field::content_type),
      request->GetTarget(), request->GetPathParameters());
  if (!json.Code.empty())
    co_return request->RespondError(json.Status, json.Code);

  co_await operation.Op(
      *this,
      std::make_shared<ApiCall>(
          ApiCall::Params{
              .Auth = std::move(auth),
              .Opcode = operation.Opcode.Value,
              .Request = std::move(json.Request),
              .Errors = std::move(json.Errors),
              .ClientAddress = request->GetClientAddress(),
              .UserAgent = std::string(request->GetHeader(http::field::user_agent))},
          [request,
           &operation](http::status status, std::string payload, LoginChange const& login) {
            // Logged out, or a new session for the same account (a password change)
            if (login.Ended) {
              SetSessionCookie(request, "", 0s);
            } else if (login.NewExpiresAt) {
              SetSessionCookie(
                  request, login.NewToken,
                  std::chrono::duration_cast<Seconds>(
                      *login.NewExpiresAt - SystemTimePoint::clock::now()));
            }

            uint32 retryAfter = 0;
            boost::json::value json = AnswerToJson(operation, status, payload, &retryAfter);
            if (retryAfter)
              request->GetResponse().set(http::field::retry_after, std::to_string(retryAfter));
            // A moved one's new place
            if (unsigned(status) >= 300 && unsigned(status) < 400) {
              if (boost::json::value const* location =
                      json.at("error").as_object().if_contains("location"))
                request->GetResponse().set(http::field::location, location->as_string());
            }
            request->RespondJson(status, std::move(json));
          }));
}

Rooftree::Task<Optional<AuthInfo>> BlogSession::Authenticate(Request request) {
  Optional<std::string_view> cookie = request->GetCookie(sWorld->GetSettings().CookieName);
  if (!cookie || cookie->size() != SessionTokenLength)
    co_return {};

  std::string token(*cookie);
  std::string hash = Sha256Hex(token);
  Optional<AuthInfo> auth = co_await FindLogin(hash);
  if (!auth) {
    // Expired or logged out elsewhere: drop the cookie too
    SetSessionCookie(request, "", 0s);
    co_return {};
  }

  RenewIfDue(request, *auth, token);
  co_return FindCachedAuth(hash);
}

Rooftree::Task<Optional<AuthInfo>> BlogSession::FindLogin(std::string sessionHash) {
  if (AuthInfo const* auth = sWorld->FindAuth(sessionHash))
    co_return *auth;

  if (sWorld->IsKnownInvalidSession(sessionHash))
    co_return {};

  BlogDatabasePreparedStatement* stmt = BlogDatabase.GetPreparedStatement(BLOG_SEL_SESSION);
  stmt->setString(0, sessionHash);
  PreparedQueryResult result = co_await WhenReady(BlogDatabase.AsyncQuery(stmt));
  if (!result) {
    sWorld->CacheInvalidSession(sessionHash);
    co_return {};
  }

  Field* fields = result->Fetch();
  AuthInfo info;
  info.SessionHash = sessionHash;
  info.CsrfToken = fields[0].GetString();
  info.ExpiresAt = fields[1].GetDate();
  info.LastSeenAt = fields[2].GetDate();
  info.User = UserRow::FromFields(fields + 3);
  sWorld->CacheAuth(std::move(info));
  co_return FindCachedAuth(sessionHash);
}

Rooftree::Task<Optional<AuthInfo>> BlogSession::RequireUser(Request request, bool allowBanned) {
  Optional<AuthInfo> auth = co_await Authenticate(request);
  if (!auth) {
    request->RespondError(http::status::unauthorized, "unauthenticated");
    co_return {};
  }

  if (!Rooftree::Server::IsSafeMethod(request->GetMethod()) &&
      (!Rooftree::Server::CheckOrigin(
           request->GetRequest(), sWorld->GetSettings().AllowedOrigins) ||
       !Rooftree::Server::CheckCsrfToken(request->GetRequest(), auth->CsrfToken))) {
    RT_LOG_INFO(
        "blog.auth", "{} {}: CSRF check failed for {}", request->GetClientAddress().to_string(),
        request->GetTarget(), auth->User.Username);
    request->RespondError(http::status::forbidden, "csrf_failed");
    co_return {};
  }

  if (!allowBanned && auth->User.IsBanned()) {
    RespondBanned(request, auth->User);
    co_return {};
  }

  co_return auth;
}

Rooftree::Task<Optional<AuthInfo>> BlogSession::RequireAdmin(Request request) {
  Optional<AuthInfo> auth = co_await RequireUser(request);
  if (auth && !auth->User.IsAdmin()) {
    request->RespondError(http::status::forbidden, "forbidden");
    co_return {};
  }
  co_return auth;
}

Rooftree::Task<Optional<AuthInfo>> BlogSession::RequireModerator(Request request) {
  Optional<AuthInfo> auth = co_await RequireUser(request);
  if (auth && !auth->User.CanModerate()) {
    request->RespondError(http::status::forbidden, "forbidden");
    co_return {};
  }
  co_return auth;
}

bool BlogSession::CheckOrigin(Request const& request) {
  if (Rooftree::Server::CheckOrigin(request->GetRequest(), sWorld->GetSettings().AllowedOrigins))
    return true;

  RT_LOG_INFO(
      "blog.auth", "{} {}: refused, Origin {} is not ours", request->GetClientAddress().to_string(),
      request->GetTarget(), Rooftree::Server::GetRequestOrigin(request->GetRequest()));
  request->RespondError(http::status::forbidden, "origin_denied");
  return false;
}

std::string BlogSession::StartAuthSession(
    Request const& request,
    UserRow const& user,
    std::string const& token,
    std::string const& sessionHash,
    std::string const& csrfToken,
    SystemTimePoint expiresAt) {
  AuthInfo info;
  info.SessionHash = sessionHash;
  info.CsrfToken = csrfToken;
  info.ExpiresAt = expiresAt;
  info.LastSeenAt = SystemTimePoint::clock::now();
  info.User = user;
  sWorld->CacheAuth(std::move(info));

  SetSessionCookie(
      request, token,
      std::chrono::duration_cast<Seconds>(expiresAt - SystemTimePoint::clock::now()));
  return csrfToken;
}
}  // namespace Blog
