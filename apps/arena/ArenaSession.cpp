/*
 * This file is part of Rooftree, under the GNU GPL, version 3 or later: see COPYING.
 */

#include "ArenaSession.h"

#include "ArenaConnection.h"
#include "ArenaDatabase.h"
#include "CombatMap.h"
#include "Field.h"
#include "Log.h"
#include "Player.h"
#include "PreparedStatement.h"
#include "QueryResult.h"
#include "Random.h"
#include "ServerSession.h"
#include "SpellInfo.h"
#include "Util.h"
#include "World.h"

#include <utf8.h>

#include <algorithm>
#include <cmath>
#include <unordered_map>

namespace {
// Unanswered messages a client may have queued before it is disconnected, the world thread runs
// them all every tick, so a well-behaved client never has more than a handful
constexpr uint32 MaxQueuedMessages = 200;

// The opcode table: opcode -> status it is valid in + handler, a coroutine given the opcode's table
struct MessageHandler {
  SessionStatus Status;
  void (*Call)(ArenaSession& session, std::unique_ptr<ClientMessage> message);
};

template <class Table, Rooftree::Task<void> (ArenaSession::*Handler)(ClientPacket<Table>)>
void CallHandler(ArenaSession& session, std::unique_ptr<ClientMessage> message) {
  session.Spawn((session.*Handler)(ClientPacket<Table>(std::move(message))));
}

std::unordered_map<Arena::Opcode, MessageHandler> const MessageHandlers = {
    {Arena::Opcode::Ping, {STATUS_LOADING, &CallHandler<Arena::Ping, &ArenaSession::HandlePing>}},
    {Arena::Opcode::Input,
     {STATUS_IN_GAME, &CallHandler<Arena::Input, &ArenaSession::HandleInput>}},
    {Arena::Opcode::Chat, {STATUS_IN_GAME, &CallHandler<Arena::Chat, &ArenaSession::HandleChat>}},
    {Arena::Opcode::SetTarget,
     {STATUS_IN_GAME, &CallHandler<Arena::SetTarget, &ArenaSession::HandleSetTarget>}},
    {Arena::Opcode::CastSpell,
     {STATUS_IN_GAME, &CallHandler<Arena::CastSpell, &ArenaSession::HandleCastSpell>}},
    {Arena::Opcode::CancelCast,
     {STATUS_IN_GAME, &CallHandler<Arena::CancelCast, &ArenaSession::HandleCancelCast>}},
    {Arena::Opcode::Attack,
     {STATUS_IN_GAME, &CallHandler<Arena::Attack, &ArenaSession::HandleAttack>}},
};

// The client hears the combat core's reasons by their numbers
static_assert(
    uint8(CastResult::NoComboPoints) == uint8(Arena::CastError::NoComboPoints) &&
    uint8(Arena::CastError::MAX) == uint8(CastResult::NoComboPoints));
static_assert(
    uint8(UnitClass::Rogue) == uint8(Arena::PlayerClass::Rogue) &&
    uint8(Arena::PlayerClass::MAX) == uint8(UnitClass::Rogue));
static_assert(
    uint8(PowerType::Energy) == uint8(Arena::PowerType::Energy) &&
    uint8(Arena::PowerType::MAX) == uint8(PowerType::Energy));

std::string_view Trim(std::string_view text) {
  std::size_t begin = text.find_first_not_of(" \t\r\n");
  if (begin == std::string_view::npos)
    return {};
  return text.substr(begin, text.find_last_not_of(" \t\r\n") - begin + 1);
}
}  // namespace

ArenaSession::ArenaSession(
    uint32 accountId,
    std::string name,
    uint8 unitClass,
    std::shared_ptr<ArenaConnection> connection)
    : _accountId(accountId),
      _name(std::move(name)),
      _class(unitClass),
      _connection(std::move(connection)),
      _coroutines([this](std::exception_ptr error) {
        RT_LOG_ERROR(
            "arena.session", "{}: a handler threw: {}; kicked", _name,
            Rooftree::Server::DescribeException(error));
        KickPlayer("server error", Rooftree::Net::WebSocket::CloseCode::InternalError);
      }) {}

ArenaSession::~ArenaSession() {
  if (_connection && _connection->IsConnectionOpen())
    _connection->Disconnect(Rooftree::Net::WebSocket::CloseCode::Normal, {});
}

bool ArenaSession::QueueMessage(std::unique_ptr<ClientMessage> message) {
  if (++_queuedMessages > MaxQueuedMessages)
    return false;

  _recvQueue.Enqueue(message.release());
  return true;
}

bool ArenaSession::Update(uint32 diff) {
  // The connection closed (client left, kicked, network error): World removes us
  if (!_connection->IsConnectionOpen() || _kicked)
    return false;

  _idleTime += diff;
  _chatCooldown -= std::min(_chatCooldown, diff);

  ClientMessage* raw;
  while (!_kicked && _recvQueue.Dequeue(raw)) {
    std::unique_ptr<ClientMessage> message(raw);
    --_queuedMessages;
    _idleTime = 0;

    // ArenaPackets.cpp's client opcodes, each has one
    auto itr = MessageHandlers.find(message->Opcode);
    if (itr == MessageHandlers.end()) {
      RT_LOG_ERROR("arena.session", "{}: no handler for {}", _name, GetOpcodeName(message->Opcode));
      continue;
    }

    // STATUS_LOADING handlers are valid in game too
    if (itr->second.Status == STATUS_IN_GAME && _status != STATUS_IN_GAME) {
      RT_LOG_DEBUG(
          "arena.session", "{}: {} before the player is loaded, ignored", _name,
          GetOpcodeName(message->Opcode));
      continue;
    }

    itr->second.Call(*this, std::move(message));
  }

  _futures.Poll();

  if (Milliseconds(_idleTime) > sWorld->GetSettings().IdleTimeout) {
    RT_LOG_INFO("arena.session", "{} timed out", _name);
    KickPlayer("timed out");
    return false;
  }

  return !_kicked;
}

void ArenaSession::LoadPlayer() {
  Spawn(LoadPlayerRow());

  ArenaDatabasePreparedStatement* stmt = ArenaDatabase.GetPreparedStatement(ARENA_UPD_LAST_LOGIN);
  stmt->setUInt32(0, _accountId);
  ArenaDatabase.Execute(stmt);
}

Rooftree::Task<void> ArenaSession::LoadPlayerRow() {
  ArenaDatabasePreparedStatement* stmt = ArenaDatabase.GetPreparedStatement(ARENA_SEL_PLAYER);
  stmt->setUInt32(0, _accountId);
  // Goes on in Update(), on the world thread
  PreparedQueryResult result = co_await WhenReady(ArenaDatabase.AsyncQuery(stmt));
  if (_kicked)
    co_return;
  if (!result) {
    RT_LOG_ERROR("arena.session", "{} (account {}) has no player row", _name, _accountId);
    co_return KickPlayer("account has no player");
  }

  Field* fields = result->Fetch();
  OnPlayerLoaded(
      std::make_unique<Player>(_accountId, _name, fields[0].GetUInt32(), fields[1].GetUInt32()),
      false);
}

void ArenaSession::TakeOverPlayer(std::unique_ptr<Player> player) {
  OnPlayerLoaded(std::move(player), true);
}

std::unique_ptr<Player> ArenaSession::ReleasePlayer() {
  return std::move(_player);
}

void ArenaSession::OnPlayerLoaded(std::unique_ptr<Player> player, bool takenOver) {
  WorldSettings const& settings = sWorld->GetSettings();

  _player = std::move(player);
  _player->SetInput(0, 0);
  if (!takenOver) {
    _player->SetClass(UnitClass(_class));
    _player->Relocate(
        frand(Player::Radius, settings.Width - Player::Radius),
        frand(Player::Radius, settings.Height - Player::Radius));
  }
  _status = STATUS_IN_GAME;
  // Taken over on a relog it is in already
  sWorld->GetCombatMap().AddUnit(*_player);

  flatbuffers::FlatBufferBuilder builder;
  builder.Finish(
      Arena::CreateWelcomeDirect(
          builder,
          _accountId,
          _name.c_str(),
          settings.Width,
          settings.Height,
          Player::Radius,
          _player->GetTotalCoins(),
          settings.Motd.c_str(),
          Arena::PlayerClass(_player->GetClass().Class),
          Arena::PowerType(_player->GetClass().Power)));
  Send({Arena::Opcode::Welcome, builder});
  SendSpells();

  sWorld->SendSystemMessage(Rooftree::StringFormat("{} joined", _name));
}

void ArenaSession::SendSpells() {
  flatbuffers::FlatBufferBuilder builder;
  std::vector<flatbuffers::Offset<Arena::SpellData>> spells;
  for (uint32 spellId : _player->GetClass().Spells) {
    SpellInfo const& spell = *SpellStore::GetSpell(spellId);
    spells.push_back(
        Arena::CreateSpellDataDirect(
            builder,
            spell.Id,
            std::string(spell.Name).c_str(),
            spell.Target == SpellTarget::Self ? Arena::SpellTargetType::Self
                                              : Arena::SpellTargetType::Enemy,
            uint32(spell.CastTime.count()),
            uint32(spell.Cooldown.count()),
            spell.TriggersGcd,
            spell.ManaCost,
            spell.Range,
            spell.Finisher));
  }

  builder.Finish(
      Arena::CreateSpellsDirect(builder, &spells, uint32(SpellStore::GlobalCooldown.count())));
  Send({Arena::Opcode::Spells, builder});
}

void ArenaSession::Send(ServerPacket const& packet, bool unreliable /*= false*/) {
  _connection->Write(packet, unreliable);
}

void ArenaSession::KickPlayer(
    std::string_view reason,
    Rooftree::Net::WebSocket::CloseCode code /*= PolicyViolation*/) {
  if (_kicked)
    return;

  _kicked = true;
  _connection->Disconnect(code, reason);
}

bool ArenaSession::IsSocketOpen() const {
  return _connection->IsConnectionOpen();
}

Rooftree::Task<void> ArenaSession::HandlePing(ClientPacket<Arena::Ping> ping) {
  // Echo the client's timestamp so it can show its round trip time
  flatbuffers::FlatBufferBuilder builder;
  builder.Finish(Arena::CreatePong(builder, ping->t()));
  Send({Arena::Opcode::Pong, builder});
  co_return;
}

Rooftree::Task<void> ArenaSession::HandleInput(ClientPacket<Arena::Input> packet) {
  Arena::Input const& input = *packet;
  // Any direction, or else the eight of dx, dy. Not a number or infinite is no direction
  float x = input.x();
  float y = input.y();
  if (std::isfinite(x) && std::isfinite(y) && (x != 0.0f || y != 0.0f)) {
    _player->SetInput(std::clamp(x, -1e6f, 1e6f), std::clamp(y, -1e6f, 1e6f));
  } else {
    _player->SetInput(
        float(std::clamp<int32>(input.dx(), -1, 1)), float(std::clamp<int32>(input.dy(), -1, 1)));
  }
  if (std::isfinite(input.facing()))
    _player->SetClientFacing(input.facing());
  co_return;
}

Rooftree::Task<void> ArenaSession::HandleChat(ClientPacket<Arena::Chat> chat) {
  if (!chat->text())
    co_return;

  // A packet's string may be any bytes, the page's JSON is UTF-8 already
  std::string text(Trim(chat->text()->string_view()));
  if (text.empty() || !utf8::is_valid(text.begin(), text.end()))
    co_return;

  WorldSettings const& settings = sWorld->GetSettings();
  if (_chatCooldown) {
    Send(MakeSystemMessage("You are sending messages too fast."));
    co_return;
  }
  _chatCooldown = uint32(settings.ChatInterval.count());

  Rooftree::Utf8Truncate(text, settings.MaxChatLength);
  RT_LOG_INFO("arena.chat", "{}: {}", _name, text);
  flatbuffers::FlatBufferBuilder builder;
  builder.Finish(Arena::CreateChatMessageDirect(builder, _name.c_str(), text.c_str()));
  sWorld->SendGlobalMessage({Arena::Opcode::ChatMessage, builder});
}

Rooftree::Task<void> ArenaSession::HandleSetTarget(ClientPacket<Arena::SetTarget> setTarget) {
  _player->SetTargetId(sWorld->GetCombatMap().FindUnit(setTarget->id()) ? setTarget->id() : 0);
  co_return;
}

Rooftree::Task<void> ArenaSession::HandleCastSpell(ClientPacket<Arena::CastSpell> castSpell) {
  CastResult result = _player->CastSpell(castSpell->spell(), castSpell->target());
  if (result == CastResult::Ok)
    co_return;

  flatbuffers::FlatBufferBuilder builder;
  builder.Finish(
      Arena::CreateCastFailed(
          builder, castSpell->castId(), castSpell->spell(), Arena::CastError(result)));
  Send({Arena::Opcode::CastFailed, builder});
}

Rooftree::Task<void> ArenaSession::HandleAttack(ClientPacket<Arena::Attack> attack) {
  // A refusal needs no answer: UnitInfo.attackTarget stays as it was
  if (!attack->target()) {
    _player->StopAttack();
  } else {
    _player->StartAttack(attack->target());
  }
  co_return;
}

Rooftree::Task<void> ArenaSession::HandleCancelCast(
    ClientPacket<Arena::CancelCast> /*cancelCast*/) {
  _player->CancelCast();
  co_return;
}
