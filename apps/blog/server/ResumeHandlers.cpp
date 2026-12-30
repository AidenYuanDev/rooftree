/*
 * This file is part of Rooftree, under the GNU GPL, version 3 or later: see COPYING.
 *
 * Accounts' resumes: one each, a Markdown text per language, written on /resume. Its owner works on
 * a copy of it; others see what was published last, and only once the owner opens it, to everyone
 * (/u/<username>/resume) or to whoever has its link (/r/<token>). The phone number, the address and
 * the photo are apart from the text, each shown to nobody, to those with the link or to everyone.
 *
 * What isn't shown answers 404, as if there were none. Nobody else reads a private one, the admin
 * included; the admin's list has the public ones, and denying an account "resume" (DenyResume)
 * takes its down.
 */

#include "ApiCall.h"
#include "Avatar.h"
#include "BlogDatabase.h"
#include "BlogSession.h"
#include "BlogWorld.h"
#include "Field.h"
#include "Log.h"
#include "PreparedStatement.h"
#include "QueryResult.h"
#include "Reader_generated.h"
#include "SecurityUtils.h"
#include "StringFormat.h"
#include "Validation.h"

#include <algorithm>
#include <span>

namespace Blog {
namespace http = boost::beast::http;
using http::status;
using Rooftree::Server::Session;

namespace {
constexpr std::size_t MaxNameLength = 80;
constexpr std::size_t MaxHeadlineLength = 160;
constexpr std::size_t MaxResumeLength = 20000;
constexpr std::size_t MaxPhoneLength = 40;
constexpr std::size_t MaxPhotoSize = 300 * 1024;
constexpr std::size_t LinkTokenLength = 32;  // GenerateToken(24)
constexpr uint32 ResumesPerPage = 50;

constexpr std::string_view ShowNever = "never";
constexpr std::string_view ShowLink = "link";
constexpr std::string_view ShowPublic = "public";

struct Settings {
  std::string Template = "classic";
  std::string Font = "blog";
  bool Public = false;
  std::string Link;
  std::string Phone;
  std::string Email;
  std::string ShowPhone{ShowNever};
  std::string ShowEmail{ShowNever};
  std::string ShowPhoto{ShowNever};
  Optional<SystemTimePoint> PhotoAt;  // none: no photo
};

// The columns of BLOG_RESUME_TEXT_COLUMNS
struct Text {
  std::string Lang;
  std::string Name;
  std::string Headline;
  std::string Body;
  uint64 Version = 0;
  SystemTimePoint UpdatedAt;
  Optional<SystemTimePoint> PublishedAt;
  bool Changed = false;

  static Text FromFields(Field const* fields) {
    Text text;
    text.Lang = fields[0].GetString();
    text.Name = fields[1].GetString();
    text.Headline = fields[2].GetString();
    text.Body = fields[3].GetString();
    text.Version = fields[4].GetUInt64();
    text.UpdatedAt = fields[5].GetDate();
    if (!fields[6].IsNull())
      text.PublishedAt = fields[6].GetDate();
    text.Changed = fields[7].GetBool();
    return text;
  }
};

struct Photo {
  std::string Mime;
  std::string Data;
};

// The address changes with the picture, so a page shows the new one
std::string PhotoUrl(std::string_view path, SystemTimePoint at) {
  return Rooftree::StringFormat(
      "{}?v={}", path,
      std::chrono::duration_cast<std::chrono::seconds>(at.time_since_epoch()).count());
}

Settings WorkerSettings(uint32 userId) {
  Settings settings;
  BlogDatabasePreparedStatement* stmt = BlogDatabase.GetPreparedStatement(BLOG_SEL_RESUME);
  stmt->setUInt32(0, userId);
  PreparedQueryResult row = BlogDatabase.Query(stmt);
  if (!row)
    return settings;

  Field* fields = row->Fetch();
  settings.Template = fields[0].GetString();
  settings.Public = fields[1].GetBool();
  settings.Link = fields[2].GetStringOrNull().value_or("");
  settings.Phone = fields[3].GetString();
  settings.Email = fields[4].GetString();
  settings.ShowPhone = fields[5].GetString();
  settings.ShowEmail = fields[6].GetString();
  settings.ShowPhoto = fields[7].GetString();
  if (!fields[8].IsNull())
    settings.PhotoAt = fields[8].GetDate();
  settings.Font = fields[9].GetString();
  return settings;
}

// The row the others hang from
void WorkerEnsureResume(uint32 userId) {
  BlogDatabasePreparedStatement* stmt = BlogDatabase.GetPreparedStatement(BLOG_INS_RESUME);
  stmt->setUInt32(0, userId);
  BlogDatabase.DirectExecute(stmt);
}

// What a request changes of the settings: none, as it is
struct SettingsChange {
  Optional<std::string> Template;
  Optional<std::string> Font;
  Optional<bool> Public;
  Optional<std::string> Phone;
  Optional<std::string> Email;
  Optional<std::string> ShowPhone;
  Optional<std::string> ShowEmail;
  Optional<std::string> ShowPhoto;
  Optional<std::string> Link;  // off, on (the one there is, else a new one), new
};

void WorkerChangeSettings(uint32 userId, SettingsChange const& change) {
  WorkerEnsureResume(userId);
  BlogDatabasePreparedStatement* stmt = BlogDatabase.GetPreparedStatement(BLOG_UPD_RESUME);
  auto set = [stmt](uint8 index, Optional<std::string> const& value) {
    if (value)
      stmt->setString(index, *value);
    else
      stmt->setNull(index);
  };
  set(0, change.Template);
  if (change.Public)
    stmt->setBool(1, *change.Public);
  else
    stmt->setNull(1);
  set(2, change.Phone);
  set(3, change.Email);
  set(4, change.ShowPhone);
  set(5, change.ShowEmail);
  set(6, change.ShowPhoto);
  set(7, change.Font);
  set(8, change.Link);
  std::string token = Rooftree::Server::GenerateToken(24);
  stmt->setString(9, token);
  stmt->setString(10, token);
  stmt->setUInt32(11, userId);
  BlogDatabase.DirectExecute(stmt);
}

Optional<Text> OneText(PreparedQueryResult const& row) {
  if (!row)
    return {};
  return Text::FromFields(row->Fetch());
}

flatbuffers::Offset<Reader::ResumeText> TextTable(
    flatbuffers::FlatBufferBuilder& builder,
    Text const& text) {
  auto lang = builder.CreateString(text.Lang);
  auto name = builder.CreateString(text.Name);
  auto headline = builder.CreateString(text.Headline);
  auto body = builder.CreateString(text.Body);
  auto updatedAt = TimeString(builder, text.UpdatedAt);
  auto publishedAt = TimeString(builder, text.PublishedAt);
  return Reader::CreateResumeText(
      builder,
      lang,
      name,
      headline,
      body,
      text.Version,
      updatedAt,
      publishedAt,
      text.Changed);
}

// Worker: a ResumeMine's bytes. Someone without a resume gets the defaults
std::string WorkerMine(uint32 userId) {
  Settings settings = WorkerSettings(userId);
  flatbuffers::FlatBufferBuilder builder;
  std::vector<flatbuffers::Offset<Reader::ResumeText>> texts;
  BlogDatabasePreparedStatement* stmt = BlogDatabase.GetPreparedStatement(BLOG_SEL_RESUME_TEXTS);
  stmt->setUInt32(0, userId);
  if (PreparedQueryResult rows = BlogDatabase.Query(stmt)) {
    do {
      texts.push_back(TextTable(builder, Text::FromFields(rows->Fetch())));
    } while (rows->NextRow());
  }

  auto look = builder.CreateString(settings.Template);
  auto link = settings.Link.empty() ? 0 : builder.CreateString(settings.Link);
  auto phone = builder.CreateString(settings.Phone);
  auto email = builder.CreateString(settings.Email);
  auto showPhone = builder.CreateString(settings.ShowPhone);
  auto showEmail = builder.CreateString(settings.ShowEmail);
  auto showPhoto = builder.CreateString(settings.ShowPhoto);
  auto font = builder.CreateString(settings.Font);
  auto table = Reader::CreateResumeSettings(
      builder,
      look,
      settings.Public,
      link,
      phone,
      email,
      showPhone,
      showEmail,
      showPhoto,
      font);
  auto textList = builder.CreateVector(texts);
  auto photo =
      settings.PhotoAt ? builder.CreateString(PhotoUrl("/api/resume/photo", *settings.PhotoAt)) : 0;
  builder.Finish(Reader::CreateResumeMine(builder, table, textList, photo));
  return Bytes(builder);
}

// Whether the login may change its resume, else answers
bool CheckMayWrite(ApiRequest const& request) {
  UserRow const& user = request->GetAuth().User;
  if (!user.EmailVerified) {
    request->RespondError(status::forbidden, "email_unverified");
    return false;
  }
  if (user.IsDenied(DenyResume)) {
    request->RespondError(status::forbidden, "not_allowed");
    return false;
  }
  return true;
}

// The language of a path, none for another
Optional<std::string> PathLang(flatbuffers::String const* lang) {
  if (!lang || !IsValidLang(lang->string_view()))
    return {};
  return lang->str();
}

bool IsLinkToken(std::string_view token) {
  return token.size() == LinkTokenLength && std::ranges::all_of(token, [](char c) {
           return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
                  c == '-' || c == '_';
         });
}

// Who is looking at someone's resume: anyone at a public one, or someone with its link
enum class Viewer { Public, Link };

bool IsShown(std::string_view show, Viewer viewer) {
  return show == ShowPublic || (show == ShowLink && viewer == Viewer::Link);
}

// Worker: the rows of BLOG_RESUME_SHOWN_SELECT, key a user name or a token
PreparedQueryResult WorkerShown(Viewer viewer, std::string const& key) {
  BlogDatabasePreparedStatement* stmt = BlogDatabase.GetPreparedStatement(
      viewer == Viewer::Public ? BLOG_SEL_RESUME_PUBLIC : BLOG_SEL_RESUME_LINKED);
  stmt->setString(0, key);
  return BlogDatabase.Query(stmt);
}

Rooftree::Task<void> RespondShown(
    Session& session,
    ApiRequest request,
    Viewer viewer,
    std::string key,
    std::string lang) {
  struct Shown {
    std::vector<std::string> Langs;
    std::string Answer;  // empty: not in lang
  };
  Shown shown = co_await session.OnWorker([viewer, key, lang] {
    Shown shown;
    PreparedQueryResult rows = WorkerShown(viewer, key);
    if (!rows)
      return shown;

    Optional<Text> text;
    std::string username, look, font, phone, email, photo;
    do {
      Field* fields = rows->Fetch();
      shown.Langs.push_back(fields[9].GetString());
      if (shown.Langs.back() != lang)
        continue;
      username = fields[1].GetString();
      look = fields[2].GetString();
      if (IsShown(fields[5].GetString(), viewer))
        phone = fields[3].GetString();
      if (IsShown(fields[6].GetString(), viewer))
        email = fields[4].GetString();
      if (!fields[8].IsNull() && IsShown(fields[7].GetString(), viewer)) {
        photo = PhotoUrl(
            viewer == Viewer::Public ? "/api/people/" + username + "/resume/photo"
                                     : "/api/resume-links/" + key + "/photo",
            fields[8].GetDate());
      }
      text.emplace();
      text->Name = fields[10].GetString();
      text->Headline = fields[11].GetString();
      text->Body = fields[12].GetString();
      text->PublishedAt = fields[13].GetDate();
      font = fields[14].GetString();
    } while (rows->NextRow());
    if (!text)
      return shown;

    flatbuffers::FlatBufferBuilder builder;
    auto orNone = [&](std::string const& value) {
      return value.empty() ? flatbuffers::Offset<flatbuffers::String>()
                           : builder.CreateString(value);
    };
    auto usernameString = builder.CreateString(username);
    auto langString = builder.CreateString(lang);
    auto langs = StringList(builder, shown.Langs);
    auto lookString = builder.CreateString(look);
    auto name = builder.CreateString(text->Name);
    auto headline = builder.CreateString(text->Headline);
    auto body = builder.CreateString(text->Body);
    auto phoneString = orNone(phone);
    auto emailString = orNone(email);
    auto photoString = orNone(photo);
    auto publishedAt = TimeString(builder, text->PublishedAt);
    auto fontString = builder.CreateString(font);
    builder.Finish(
        Reader::CreateResume(
            builder,
            usernameString,
            langString,
            langs,
            lookString,
            name,
            headline,
            body,
            phoneString,
            emailString,
            photoString,
            publishedAt,
            fontString));
    shown.Answer = Bytes(builder);
    return shown;
  });
  if (shown.Langs.empty())
    co_return RespondNotFound(request);
  if (shown.Answer.empty())
    co_return RespondNotInLang(request, shown.Langs);
  request->Respond(std::move(shown.Answer));
}

Optional<Photo> WorkerPhoto(uint32 userId) {
  BlogDatabasePreparedStatement* stmt = BlogDatabase.GetPreparedStatement(BLOG_SEL_RESUME_PHOTO);
  stmt->setUInt32(0, userId);
  PreparedQueryResult row = BlogDatabase.Query(stmt);
  if (!row)
    return {};
  std::vector<uint8> data = row->Fetch()[1].GetBinary();
  return Photo{row->Fetch()[0].GetString(), std::string(data.begin(), data.end())};
}

Optional<Photo> WorkerShownPhoto(Viewer viewer, std::string const& key) {
  PreparedQueryResult rows = WorkerShown(viewer, key);
  if (!rows || !IsShown(rows->Fetch()[7].GetString(), viewer))
    return {};
  return WorkerPhoto(rows->Fetch()[0].GetUInt32());
}

// Never kept by a browser: once no longer shown, it is asked for in vain
void RespondPhoto(BlogSession::Request const& request, Optional<Photo> photo) {
  if (!photo)
    return RespondNotFound(request);
  http::response<http::string_body>& response = request->GetResponse();
  response.result(status::ok);
  response.set(http::field::content_type, photo->Mime);
  response.set(http::field::cache_control, "private, no-store");
  response.set("X-Content-Type-Options", "nosniff");
  response.set("X-Robots-Tag", "noindex");
  response.set(http::field::content_security_policy, "sandbox; frame-ancestors 'self'");
  response.body() = std::move(photo->Data);
  request->Respond();
}
}  // namespace

// GET /api/resume
Rooftree::Task<void> GetMyResume(Session& session, ApiRequest request) {
  request->Respond(co_await session.OnWorker([userId = request->GetAuth().User.Id] {
    return WorkerMine(userId);
  }));
}

// PATCH /api/resume
Rooftree::Task<void> SetResumeSettings(Session& session, ApiRequest request) {
  if (!CheckMayWrite(request))
    co_return;

  Reader::ResumeSettingsRequest const& in = request->Get<Reader::ResumeSettingsRequest>();
  TableFields fields(request->GetErrors());
  std::vector<std::string_view> const shows{ShowNever, ShowLink, ShowPublic};
  std::string look =
      fields.Choice("template", in.template_(), {"classic", "modern", "blog"}, false);
  std::string font = fields.Choice("font", in.font(), {"blog", "sans", "kai"}, false);
  std::string phone = fields.Text("phone", in.phone(), 0, MaxPhoneLength, false);
  std::string email;
  if (in.email() && in.email()->size())
    email = fields.Email("email", in.email());
  std::string showPhone = fields.Choice("showPhone", in.showPhone(), shows, false);
  std::string showEmail = fields.Choice("showEmail", in.showEmail(), shows, false);
  std::string showPhoto = fields.Choice("showPhoto", in.showPhoto(), shows, false);
  if (!fields.IsValid())
    co_return RespondValidation(request, fields.TakeErrors());

  auto sent = [](std::string value) {
    return value.empty() ? Optional<std::string>() : Optional<std::string>(std::move(value));
  };
  SettingsChange change;
  change.Template = sent(std::move(look));
  change.Font = sent(std::move(font));
  change.ShowPhone = sent(std::move(showPhone));
  change.ShowEmail = sent(std::move(showEmail));
  change.ShowPhoto = sent(std::move(showPhoto));
  // "" clears these
  if (in.phone())
    change.Phone = std::move(phone);
  if (in.email())
    change.Email = std::move(email);
  if (in.public_())
    change.Public = *in.public_();
  if (in.link())
    change.Link = *in.link() ? "on" : "off";

  std::string answer =
      co_await session.OnWorker([userId = request->GetAuth().User.Id, change = std::move(change)] {
        WorkerChangeSettings(userId, change);
        return WorkerMine(userId);
      });
  sWorld->GetReadCache().Invalidate();
  request->Respond(std::move(answer));
}

// POST /api/resume/link: another one, the old one ends
Rooftree::Task<void> RenewResumeLink(Session& session, ApiRequest request) {
  if (!CheckMayWrite(request))
    co_return;
  request->Respond(co_await session.OnWorker([userId = request->GetAuth().User.Id] {
    SettingsChange change;
    change.Link = "new";
    WorkerChangeSettings(userId, change);
    return WorkerMine(userId);
  }));
}

// PUT /api/resume/texts/{lang}: the working copy, others see it once published
Rooftree::Task<void> SaveResume(Session& session, ApiRequest request) {
  if (!CheckMayWrite(request))
    co_return;

  Reader::ResumeSaveRequest const& in = request->Get<Reader::ResumeSaveRequest>();
  Optional<std::string> lang = PathLang(in.lang());
  if (!lang)
    co_return RespondNotFound(request);
  TableFields fields(request->GetErrors());
  std::string name = fields.Text("name", in.name(), 1, MaxNameLength);
  std::string headline = fields.Text("headline", in.headline(), 0, MaxHeadlineLength, false);
  std::string body = fields.Text("body", in.body(), 1, MaxResumeLength, true, true);
  if (!fields.IsValid())
    co_return RespondValidation(request, fields.TakeErrors());

  uint32 userId = request->GetAuth().User.Id;
  Optional<Text> text = co_await session.OnWorker([=, lang = *lang, version = in.version()] {
    BlogDatabasePreparedStatement* stmt = nullptr;
    if (!version) {
      WorkerEnsureResume(userId);
      stmt = BlogDatabase.GetPreparedStatement(BLOG_INS_RESUME_TEXT);
      stmt->setUInt32(0, userId);
      stmt->setString(1, lang);
      stmt->setString(2, name);
      stmt->setString(3, headline);
      stmt->setString(4, body);
    } else {
      stmt = BlogDatabase.GetPreparedStatement(BLOG_UPD_RESUME_TEXT);
      stmt->setString(0, name);
      stmt->setString(1, headline);
      stmt->setString(2, body);
      stmt->setUInt32(3, userId);
      stmt->setString(4, lang);
      stmt->setUInt64(5, version);
    }
    return OneText(BlogDatabase.Query(stmt));
  });
  if (!text)
    co_return request->RespondError(status::conflict, "resume_changed");

  flatbuffers::FlatBufferBuilder builder;
  builder.Finish(TextTable(builder, *text));
  request->Respond(builder);
}

// POST /api/resume/texts/{lang}/publish
Rooftree::Task<void> PublishResume(Session& session, ApiRequest request) {
  if (!CheckMayWrite(request))
    co_return;

  Reader::ResumePublishRequest const& in = request->Get<Reader::ResumePublishRequest>();
  Optional<std::string> lang = PathLang(in.lang());
  if (!lang)
    co_return RespondNotFound(request);

  uint32 userId = request->GetAuth().User.Id;
  Optional<Text> text = co_await session.OnWorker([userId, lang = *lang, version = in.version()] {
    BlogDatabasePreparedStatement* stmt =
        BlogDatabase.GetPreparedStatement(BLOG_UPD_RESUME_PUBLISH);
    stmt->setUInt32(0, userId);
    stmt->setString(1, lang);
    stmt->setUInt64(2, version);
    Optional<Text> text = OneText(BlogDatabase.Query(stmt));
    if (text) {
      text->Changed = false;
      stmt = BlogDatabase.GetPreparedStatement(BLOG_DEL_RESUME_OLD_REVISIONS);
      stmt->setUInt32(0, userId);
      stmt->setString(1, lang);
      stmt->setUInt32(2, userId);
      stmt->setString(3, lang);
      BlogDatabase.DirectExecute(stmt);
    }
    return text;
  });
  if (!text)
    co_return request->RespondError(status::conflict, "resume_changed");

  sWorld->GetReadCache().Invalidate();
  flatbuffers::FlatBufferBuilder builder;
  builder.Finish(TextTable(builder, *text));
  request->Respond(builder);
}

// DELETE /api/resume/texts/{lang}: with its versions. Also for an account that may not write one
Rooftree::Task<void> DeleteResumeText(Session& session, ApiRequest request) {
  Optional<std::string> lang = PathLang(request->Get<Reader::ResumeLangRequest>().lang());
  if (!lang)
    co_return RespondNotFound(request);
  co_await session.OnWorker([userId = request->GetAuth().User.Id, lang = *lang] {
    BlogDatabasePreparedStatement* stmt = BlogDatabase.GetPreparedStatement(BLOG_DEL_RESUME_TEXT);
    stmt->setUInt32(0, userId);
    stmt->setString(1, lang);
    BlogDatabase.DirectExecute(stmt);
  });
  sWorld->GetReadCache().Invalidate();
  RespondOk(request);
}

// DELETE /api/resume: all of it, the photo and the link too
Rooftree::Task<void> DeleteResume(Session& session, ApiRequest request) {
  uint32 userId = request->GetAuth().User.Id;
  co_await session.OnWorker([userId] {
    BlogDatabasePreparedStatement* stmt = BlogDatabase.GetPreparedStatement(BLOG_DEL_RESUME);
    stmt->setUInt32(0, userId);
    BlogDatabase.DirectExecute(stmt);
  });
  sWorld->GetReadCache().Invalidate();
  RT_LOG_INFO("blog.resume", "User {} deleted the resume", userId);
  RespondOk(request);
}

namespace {
flatbuffers::Offset<Reader::ResumeRevision> RevisionTable(
    flatbuffers::FlatBufferBuilder& builder,
    Field const* fields) {
  auto lang = builder.CreateString(fields[1].GetString());
  auto name = builder.CreateString(fields[2].GetString());
  auto headline = builder.CreateString(fields[3].GetString());
  auto body = builder.CreateString(fields[4].GetString());
  auto createdAt = TimeString(builder, fields[5].GetDate());
  return Reader::CreateResumeRevision(
      builder, fields[0].GetUInt64(), lang, name, headline, body, createdAt);
}
}  // namespace

// GET /api/resume/texts/{lang}/revisions
Rooftree::Task<void> ListResumeRevisions(Session& session, ApiRequest request) {
  Optional<std::string> lang = PathLang(request->Get<Reader::ResumeLangRequest>().lang());
  if (!lang)
    co_return RespondNotFound(request);
  request->Respond(co_await session.OnWorker([userId = request->GetAuth().User.Id, lang = *lang] {
    flatbuffers::FlatBufferBuilder builder;
    std::vector<flatbuffers::Offset<Reader::ResumeRevision>> revisions;
    BlogDatabasePreparedStatement* stmt =
        BlogDatabase.GetPreparedStatement(BLOG_SEL_RESUME_REVISIONS);
    stmt->setUInt32(0, userId);
    stmt->setString(1, lang);
    if (PreparedQueryResult rows = BlogDatabase.Query(stmt)) {
      do {
        revisions.push_back(RevisionTable(builder, rows->Fetch()));
      } while (rows->NextRow());
    }
    builder.Finish(Reader::CreateResumeRevisions(builder, builder.CreateVector(revisions)));
    return Bytes(builder);
  }));
}

// GET /api/resume/revisions/{id}: one of its own, to put back into the editor
Rooftree::Task<void> GetResumeRevision(Session& session, ApiRequest request) {
  uint64 id = request->Get<Reader::ResumeRevisionRequest>().id().value_or(0);
  std::string answer = co_await session.OnWorker([userId = request->GetAuth().User.Id, id] {
    BlogDatabasePreparedStatement* stmt =
        BlogDatabase.GetPreparedStatement(BLOG_SEL_RESUME_REVISION);
    stmt->setUInt32(0, userId);
    stmt->setUInt64(1, id);
    PreparedQueryResult row = BlogDatabase.Query(stmt);
    if (!row)
      return std::string();
    flatbuffers::FlatBufferBuilder builder;
    builder.Finish(RevisionTable(builder, row->Fetch()));
    return Bytes(builder);
  });
  if (answer.empty())
    co_return RespondNotFound(request);
  request->Respond(std::move(answer));
}

// POST /api/resume/photo: cropped and encoded by the browser, which drops what the file carried
// (where it was taken)
Rooftree::Task<void> SetResumePhoto(Session& session, ApiRequest request) {
  if (!CheckMayWrite(request))
    co_return;
  flatbuffers::Vector<uint8> const* file = request->Get<Reader::ResumePhotoRequest>().file();
  if (!file || !file->size())
    co_return RespondValidation(request, {{"file", "required"}});
  if (file->size() > MaxPhotoSize)
    co_return RespondValidation(request, {{"file", "too_long"}});
  std::string data(reinterpret_cast<char const*>(file->data()), file->size());
  Optional<ImageType> type = DetectImage(data);
  if (!type || AvatarExtension(data).empty())
    co_return RespondValidation(request, {{"file", "unsupported_type"}});

  request->Respond(
      co_await session.OnWorker([userId = request->GetAuth().User.Id, data = std::move(data),
                                 mime = std::string(type->Mime)] {
        WorkerEnsureResume(userId);
        BlogDatabasePreparedStatement* stmt =
            BlogDatabase.GetPreparedStatement(BLOG_UPS_RESUME_PHOTO);
        stmt->setUInt32(0, userId);
        stmt->setString(1, mime);
        stmt->setBinary(
            2, std::span<uint8 const>(reinterpret_cast<uint8 const*>(data.data()), data.size()));
        BlogDatabase.DirectExecute(stmt);
        return WorkerMine(userId);
      }));
}

// DELETE /api/resume/photo
Rooftree::Task<void> DeleteResumePhoto(Session& session, ApiRequest request) {
  request->Respond(co_await session.OnWorker([userId = request->GetAuth().User.Id] {
    BlogDatabasePreparedStatement* stmt = BlogDatabase.GetPreparedStatement(BLOG_DEL_RESUME_PHOTO);
    stmt->setUInt32(0, userId);
    BlogDatabase.DirectExecute(stmt);
    return WorkerMine(userId);
  }));
}

// GET /api/people/{username}/resume
Rooftree::Task<void> GetPersonResume(Session& session, ApiRequest request) {
  Reader::ResumeOfPersonRequest const& in = request->Get<Reader::ResumeOfPersonRequest>();
  std::string username = ReadText(in.username());
  if (!IsValidUsername(username))
    co_return RespondNotFound(request);
  co_await RespondShown(session, request, Viewer::Public, username, ReadLang(in.lang()));
}

// GET /api/resume-links/{token}
Rooftree::Task<void> GetLinkedResume(Session& session, ApiRequest request) {
  Reader::ResumeByLinkRequest const& in = request->Get<Reader::ResumeByLinkRequest>();
  std::string token = ReadText(in.token());
  if (!IsLinkToken(token))
    co_return RespondNotFound(request);
  co_await RespondShown(session, request, Viewer::Link, token, ReadLang(in.lang()));
}

Rooftree::Task<void> BlogSession::HandleMyResumePhoto(Request request) {
  Optional<AuthInfo> login = co_await RequireUser(request);
  if (!login)
    co_return;
  RespondPhoto(
      request, co_await OnWorker([userId = login->User.Id] { return WorkerPhoto(userId); }));
}

Rooftree::Task<void> BlogSession::HandlePersonResumePhoto(Request request) {
  std::string username(request->GetPathParameter("username"));
  if (!IsValidUsername(username))
    co_return RespondNotFound(request);
  RespondPhoto(request, co_await OnWorker([username] {
                 return WorkerShownPhoto(Viewer::Public, username);
               }));
}

Rooftree::Task<void> BlogSession::HandleLinkedResumePhoto(Request request) {
  std::string token(request->GetPathParameter("token"));
  if (!IsLinkToken(token))
    co_return RespondNotFound(request);
  RespondPhoto(
      request, co_await OnWorker([token] { return WorkerShownPhoto(Viewer::Link, token); }));
}

// GET /api/admin/resumes: the public ones, changed last first; those taken down too
Rooftree::Task<void> AdminListResumes(Session& session, ApiRequest request) {
  uint32 page =
      std::clamp(request->Get<Admin::ResumesListRequest>().page().value_or(1), 1u, 100000u);
  request->Respond(co_await session.OnWorker([page] {
    flatbuffers::FlatBufferBuilder builder;
    std::vector<flatbuffers::Offset<Admin::ResumeItem>> resumes;
    bool hasMore = false;
    BlogDatabasePreparedStatement* stmt = BlogDatabase.GetPreparedStatement(BLOG_SEL_ADMIN_RESUMES);
    stmt->setUInt32(0, ResumesPerPage + 1);
    stmt->setUInt32(1, (page - 1) * ResumesPerPage);
    if (PreparedQueryResult rows = BlogDatabase.Query(stmt)) {
      do {
        if (resumes.size() == ResumesPerPage) {
          hasMore = true;
          break;
        }
        Field* fields = rows->Fetch();
        auto username = builder.CreateString(fields[1].GetString());
        auto displayName = builder.CreateString(fields[2].GetString());
        auto name = builder.CreateString(fields[3].GetString());
        auto langs = StringList(builder, SplitList(fields[4].GetString()));
        auto updatedAt = TimeString(builder, fields[5].GetDate());
        std::vector<std::string> denied = SplitList(fields[6].GetString());
        resumes.push_back(
            Admin::CreateResumeItem(
                builder, fields[0].GetUInt32(), username, displayName, name, langs, updatedAt,
                std::ranges::find(denied, DenyResume) != denied.end()));
      } while (rows->NextRow());
    }
    builder.Finish(Admin::CreateResumesList(builder, builder.CreateVector(resumes), hasMore));
    return Bytes(builder);
  }));
}
}  // namespace Blog
