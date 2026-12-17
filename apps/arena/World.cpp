/*
 * This file is part of Rooftree, under the GNU GPL, version 3 or later: see COPYING.
 */

#include "World.h"

#include "ArenaDatabase.h"
#include "ArenaPackets.h"
#include "ArenaSession.h"
#include "ArenaSocket.h"
#include "Config.h"
#include "KcpProtocol.h"
#include "Log.h"
#include "Player.h"
#include "Random.h"
#include "ServerSession.h"
#include "SpellInfo.h"
#include "Transaction.h"
#include "Unit.h"

namespace {
constexpr float CoinRadius = 10.0f;

// The client hears the combat core's numbers as they are
static_assert(
    uint8(CombatEventType::Swing) == uint8(Arena::CombatEventType::Swing) &&
    uint8(Arena::CombatEventType::MAX) == uint8(CombatEventType::Swing));
static_assert(
    uint8(InterruptReason::OutOfRange) == uint8(Arena::InterruptReason::OutOfRange) &&
    uint8(Arena::InterruptReason::MAX) == uint8(InterruptReason::OutOfRange));

Milliseconds GetDuration(Config const& config, std::string_view path, Milliseconds def) {
  return Milliseconds(config.Get<uint32>(path, uint32(def.count())));
}
}  // namespace

World* World::instance() {
  static World instance;
  return &instance;
}

void World::LoadConfigSettings(Config const& config) {
  WorldSettings settings;
  settings.Width = config.Get<float>("Arena.World.Width", settings.Width);
  settings.Height = config.Get<float>("Arena.World.Height", settings.Height);
  settings.PlayerSpeed = config.Get<float>("Arena.World.PlayerSpeed", settings.PlayerSpeed);
  settings.ViewDistance = config.Get<float>("Arena.World.ViewDistance", settings.ViewDistance);
  settings.MaxVisible = config.Get<uint32>("Arena.World.MaxVisible", settings.MaxVisible);
  settings.MaxCoins = config.Get<uint32>("Arena.Coins.Max", settings.MaxCoins);
  settings.CoinSpawnInterval =
      GetDuration(config, "Arena.Coins.SpawnInterval", settings.CoinSpawnInterval);
  settings.GoldRushInterval =
      GetDuration(config, "Arena.GoldRush.Interval", settings.GoldRushInterval);
  settings.GoldRushDuration =
      GetDuration(config, "Arena.GoldRush.Duration", settings.GoldRushDuration);
  settings.GoldRushCoinValue =
      config.Get<uint32>("Arena.GoldRush.CoinValue", settings.GoldRushCoinValue);
  settings.SaveInterval = GetDuration(config, "Arena.SaveInterval", settings.SaveInterval);
  settings.IdleTimeout = GetDuration(config, "Arena.IdleTimeout", settings.IdleTimeout);
  settings.MaxChatLength = config.Get<uint32>("Arena.Chat.MaxLength", settings.MaxChatLength);
  settings.ChatInterval = GetDuration(config, "Arena.Chat.Interval", settings.ChatInterval);
  settings.RespawnTime = GetDuration(config, "Arena.Combat.RespawnTime", settings.RespawnTime);
  settings.LingerTime = GetDuration(config, "Arena.LingerTime", settings.LingerTime);
  settings.TickInterval = GetDuration(config, "Arena.TickInterval", settings.TickInterval);
  settings.TickMaxCatchUp = config.Get<uint32>("Arena.TickMaxCatchUp", settings.TickMaxCatchUp);
  BossSettings& boss = settings.Boss;
  boss.Enabled = config.Get<bool>("Arena.Boss.Enabled", boss.Enabled);
  boss.Name = config.Get<std::string>("Arena.Boss.Name", boss.Name);
  boss.MaxHealth = config.Get<uint32>("Arena.Boss.MaxHealth", boss.MaxHealth);
  boss.MaxMana = config.Get<uint32>("Arena.Boss.MaxMana", boss.MaxMana);
  boss.ManaRegen = config.Get<uint32>("Arena.Boss.ManaRegen", boss.ManaRegen);
  boss.Speed = config.Get<float>("Arena.Boss.Speed", boss.Speed);
  boss.AggroRange = config.Get<float>("Arena.Boss.AggroRange", boss.AggroRange);
  boss.FireballInterval = GetDuration(config, "Arena.Boss.FireballInterval", boss.FireballInterval);
  boss.PoisonInterval = GetDuration(config, "Arena.Boss.PoisonInterval", boss.PoisonInterval);
  boss.HammerInterval = GetDuration(config, "Arena.Boss.HammerInterval", boss.HammerInterval);
  boss.RespawnTime = GetDuration(config, "Arena.Boss.RespawnTime", boss.RespawnTime);
  boss.Reward = config.Get<uint32>("Arena.Boss.Reward", boss.Reward);
  settings.Motd = config.Get<std::string>("Arena.Motd", settings.Motd);

  // The field can't shrink under the players while they are on it
  if (!_sessions.empty() &&
      (settings.Width != _settings.Width || settings.Height != _settings.Height)) {
    RT_LOG_WARN(
        "arena.world", "Arena.World.Width/Height can't change while the server runs, keeping {}x{}",
        _settings.Width, _settings.Height);
    settings.Width = _settings.Width;
    settings.Height = _settings.Height;
  }
  // Nor the clients' tick under them
  if (!_sessions.empty() && settings.TickInterval != _settings.TickInterval) {
    RT_LOG_WARN(
        "arena.world", "Arena.TickInterval can't change while players are online, keeping {} ms",
        _settings.TickInterval.count());
    settings.TickInterval = _settings.TickInterval;
  }

  _settings = std::move(settings);
  _combat.SetField(_settings.Width, _settings.Height);
  _frames.SetInterval(_settings.TickInterval);
  _frames.SetMaxCatchUp(_settings.TickMaxCatchUp);
}

void World::SetInitialWorldSettings() {
  _coroutines.Spawn(SpawnCoins());
  _coroutines.Spawn(SavePlayersEvery());
  _coroutines.Spawn(KeepDatabaseAlive());
  _coroutines.Spawn(LogUpdateStatsEvery());
  _coroutines.Spawn(GoldRushes());
  _coroutines.Spawn(RunFrames());
  if (_settings.Boss.Enabled)
    SpawnBoss();
}

void World::SpawnBoss() {
  if (!_boss) {
    _boss = std::make_unique<Boss>(
        _settings.Boss, _clock, _frames, _frameStart,
        [this](Boss const& boss, float range) { return FindBossTarget(boss, range); });
    _combat.AddUnit(*_boss);
  }
  _boss->Spawn(_settings.Width / 2, _settings.Height / 2);
  RT_LOG_INFO(
      "arena.world", "{} spawned at {}, {}", _boss->GetName(), _boss->GetX(), _boss->GetY());
}

Rooftree::Task<void> World::RespawnBossLater() {
  co_await _clock.Wait(_settings.Boss.RespawnTime);
  SpawnBoss();
  SendSystemMessage(Rooftree::StringFormat("{} has returned", _boss->GetName()));
}

Rooftree::Task<void> World::RunFrames() {
  for (;;) {
    co_await _frames.Next();
    // What waited for this frame first: what it changes goes out in it
    _frameStart.Fire();
    // One that throws is logged, the next one runs: the world stays up
    try {
      Frame(uint32(_frames.GetInterval().count()));
    } catch (...) {
      RT_LOG_ERROR(
          "arena.world", "A frame threw: {}",
          Rooftree::Server::DescribeException(std::current_exception()));
    }
  }
}

Rooftree::Task<void> World::SpawnCoins() {
  for (;;) {
    // Three times as many coins during a gold rush, and the first one as soon as it starts
    Milliseconds interval = _goldRush ? _settings.CoinSpawnInterval / 3
                                      : _settings.CoinSpawnInterval;
    _goldRushStarted.Reset();
    co_await _goldRushStarted.WaitFor(_clock, interval);
    SpawnCoin();
  }
}

Rooftree::Task<void> World::SavePlayersEvery() {
  for (;;) {
    co_await _clock.Wait(_settings.SaveInterval);
    SavePlayers();
  }
}

// Pings the connections so an idle server's database connections don't time out
Rooftree::Task<void> World::KeepDatabaseAlive() {
  for (;;) {
    co_await _clock.Wait(10min);
    ArenaDatabase.KeepAlive();
  }
}

Rooftree::Task<void> World::LogUpdateStatsEvery() {
  for (;;) {
    co_await _clock.Wait(10s);
    LogUpdateStats();
  }
}

Rooftree::Task<void> World::GoldRushes() {
  for (;;) {
    co_await _clock.Wait(_settings.GoldRushInterval);
    _goldRush = true;
    SendSystemMessage(
        Rooftree::StringFormat(
            "Gold rush! New coins are worth {} for {} seconds.", _settings.GoldRushCoinValue,
            std::chrono::duration_cast<Seconds>(_settings.GoldRushDuration).count()));
    // SpawnCoins spawns the first rush coin now, instead of after the normal interval
    _goldRushStarted.Set();

    co_await _clock.Wait(_settings.GoldRushDuration);
    _goldRush = false;
    SendSystemMessage("The gold rush is over.");
  }
}

// By account: after a relog it is the new session's, while lingering still the old one
Rooftree::Task<void> World::RespawnLater(uint32 accountId) {
  co_await _clock.Wait(_settings.RespawnTime);
  Respawn(accountId);
}

// The coroutine that threw is over (a loop of them: that event stops), the world goes on
void World::OnCoroutineError(std::exception_ptr error) {
  RT_LOG_ERROR(
      "arena.world", "A world coroutine threw: {}", Rooftree::Server::DescribeException(error));
}

void World::AddSession(std::shared_ptr<ArenaSession> session) {
  _addSessionQueue.add(std::move(session));
}

void World::Update(uint32 diff) {
  // A quiet point: no session or player is being updated, so the settings change all at once
  if (_reloadRequested.exchange(false)) {
    if (Rooftree::Result<> reloaded = sConfigMgr->Reload()) {
      sLog->LoadFromConfig();
      LoadConfigSettings(*sConfigMgr->GetConfig());
      RT_LOG_INFO("arena.world", "Config reloaded");
    } else {
      RT_LOG_ERROR(
          "arena.world", "Config reload failed, keeping the current one: {}", reloaded.error());
    }
  }

  _clock.Update(Milliseconds(diff));
}

void World::Frame(uint32 diff) {
  auto start = std::chrono::steady_clock::now();

  AddQueuedSessions();
  UpdateSessions(diff);
  UpdateLingering(diff);
  UpdatePlayers(diff);
  UpdateVisibility();
  UpdateCombat(diff);
  SendFrames();

  auto took = std::chrono::duration_cast<std::chrono::microseconds>(
      std::chrono::steady_clock::now() - start);
  ++_updateStats.Updates;
  _updateStats.Total += took;
  _updateStats.Max = std::max(_updateStats.Max, took);
}

void World::LogUpdateStats() {
  UpdateStats stats = std::exchange(_updateStats, {});
  Rooftree::Ticker::Stats ticks = _frames.TakeStats();
  if (_sessions.empty() || !stats.Updates)
    return;

  RT_LOG_INFO(
      "arena.world",
      "{} players, {} frames in 10 s: {} us on average, {} us at most, {} combat events, {} "
      "frames dropped (behind)",
      _sessions.size(), stats.Updates, stats.Total.count() / stats.Updates, stats.Max.count(),
      stats.CombatEvents, ticks.Dropped);
  if (stats.Frames) {
    RT_LOG_INFO(
        "arena.world",
        "Frames: {} units and {} bytes in one on average, {}% sent reliably (over a "
        "datagram); {} bytes of Units a frame",
        stats.FrameUnits / stats.Frames, stats.FrameBytes / stats.Frames,
        stats.FramesReliable * 100 / stats.Frames, stats.UnitsBytes / stats.Frames);
  }
}

void World::AddQueuedSessions() {
  std::shared_ptr<ArenaSession> session;
  while (_addSessionQueue.next(session)) {
    auto [itr, inserted] = _sessions.try_emplace(session->GetAccountId(), session);
    if (inserted) {
      // Back while its player still lingers: that one, as it is
      auto lingering = _lingering.find(session->GetAccountId());
      if (lingering != _lingering.end()) {
        RT_LOG_INFO("arena.world", "{} is back", session->GetName());
        std::unique_ptr<Player> player = std::move(lingering->second.Character);
        _lingering.erase(lingering);
        session->TakeOverPlayer(std::move(player));
      } else {
        session->LoadPlayer();
      }
      continue;
    }

    // Logged in again while the old connection is still there: the new one takes over the player,
    // with whatever it collected and not saved yet, the old one kicked
    std::shared_ptr<ArenaSession> old = std::exchange(itr->second, session);
    RT_LOG_INFO(
        "arena.world", "{} logged in again, closing the previous connection", session->GetName());
    old->KickPlayer("logged in from another place");
    if (std::unique_ptr<Player> player = old->ReleasePlayer()) {
      session->TakeOverPlayer(std::move(player));
    } else {
      session->LoadPlayer();
    }
  }
}

void World::UpdateSessions(uint32 diff) {
  for (auto itr = _sessions.begin(); itr != _sessions.end();) {
    if (!itr->second->Update(diff)) {
      RemoveSession(*itr->second);
      itr = _sessions.erase(itr);
    } else {
      ++itr;
    }
  }
}

void World::RemoveSession(ArenaSession& session) {
  std::unique_ptr<Player> player = session.ReleasePlayer();
  if (!player)
    return;

  // Standing, doing nothing, in the world and the combat map as it was
  RT_LOG_INFO("arena.world", "{} disconnected, lingering", session.GetName());
  player->SetInput(0.0f, 0.0f);
  player->CancelCast();
  player->StopAttack();
  _lingering[session.GetAccountId()] = {std::move(player), _settings.LingerTime};
}

void World::UpdateLingering(uint32 diff) {
  for (auto itr = _lingering.begin(); itr != _lingering.end();) {
    Lingering& lingering = itr->second;
    lingering.Left -= std::min(lingering.Left, Milliseconds(diff));
    if (lingering.Left > 0ms) {
      ++itr;
      continue;
    }
    RemovePlayer(*lingering.Character);
    itr = _lingering.erase(itr);
  }
}

void World::RemovePlayer(Player& player) {
  RT_LOG_INFO("arena.world", "{} left with {} coins", player.GetName(), player.GetScore());
  // A cast at it fails, its auras on others run out
  _combat.RemoveUnit(player);

  ArenaDatabaseTransaction trans = ArenaDatabase.BeginTransaction();
  player.SaveToDB(trans);
  ArenaDatabase.CommitTransaction(trans);

  SendSystemMessage(Rooftree::StringFormat("{} left", player.GetName()));
}

Player* World::FindPlayer(uint32 id) const {
  if (auto session = _sessions.find(id); session != _sessions.end())
    return session->second->GetPlayer();
  if (auto lingering = _lingering.find(id); lingering != _lingering.end())
    return lingering->second.Character.get();
  return nullptr;
}

Unit* World::FindUnit(uint32 id) const {
  if (_boss && id == Boss::Id)
    return _boss.get();
  return FindPlayer(id);
}

std::string_view World::GetUnitName(uint32 id) const {
  if (_boss && id == Boss::Id)
    return _boss->GetName();
  if (Player* player = FindPlayer(id))
    return player->GetName();
  return {};
}

Unit* World::FindBossTarget(Boss const& boss, float range) const {
  Unit* nearest = nullptr;
  float nearestDistance = range;
  for (auto& [id, session] : _sessions) {
    Player* player = session->GetPlayer();
    if (!player || !player->IsAlive() || session->GetStatus() != STATUS_IN_GAME)
      continue;
    float distance = boss.GetDistance(*player);
    if (distance <= nearestDistance) {
      nearest = player;
      nearestDistance = distance;
    }
  }
  return nearest;
}

void World::UpdatePlayers(uint32 diff) {
  for (auto& [id, session] : _sessions) {
    Player* player = session->GetPlayer();
    if (!player)
      continue;

    player->UpdateMovement(diff, _settings.PlayerSpeed, _settings.Width, _settings.Height);
    if (!player->IsAlive())
      continue;

    std::erase_if(_coins, [player](Coin const& coin) {
      float dx = coin.X - player->GetX();
      float dy = coin.Y - player->GetY();
      float reach = Player::Radius + CoinRadius;
      if (dx * dx + dy * dy > reach * reach)
        return false;

      player->AddCoins(coin.Value);
      return true;
    });
  }
}

void World::UpdateVisibility() {
  std::vector<VisibilityPoint> points;
  points.reserve(_sessions.size() + _lingering.size() + 1);
  // Sees nothing either, as nobody plays it
  if (_boss)
    points.push_back({_boss->GetId(), _boss->GetX(), _boss->GetY()});
  for (auto& [id, session] : _sessions) {
    if (Player* player = session->GetPlayer())
      points.push_back({player->GetId(), player->GetX(), player->GetY()});
  }
  // Seen where they stand; they see nothing, nobody is there to be sent it
  for (auto& [id, lingering] : _lingering) {
    points.push_back(
        {lingering.Character->GetId(), lingering.Character->GetX(), lingering.Character->GetY()});
  }
  _visibility.Update(points, _settings.ViewDistance, _settings.MaxVisible);
}

void World::UpdateCombat(uint32 diff) {
  _combat.Update(diff);

  // What happened since the last update, casts started by this update's messages too
  std::vector<CombatEvent> events = _combat.TakeEvents();
  if (events.empty())
    return;
  _updateStats.CombatEvents += events.size();

  // To each client the events whose caster or target its player sees, in order: one packet each
  std::unordered_map<uint32, std::vector<std::size_t>> heard;
  for (std::size_t i = 0; i < events.size(); ++i) {
    for (uint32 unit : {events[i].Caster, events[i].Target}) {
      for (uint32 viewer : _visibility.GetViewers(unit)) {
        std::vector<std::size_t>& indexes = heard[viewer];
        if (indexes.empty() || indexes.back() != i)
          indexes.push_back(i);
      }
    }
  }

  for (auto& [viewer, indexes] : heard) {
    auto session = _sessions.find(viewer);
    if (session == _sessions.end() || session->second->GetStatus() != STATUS_IN_GAME)
      continue;

    flatbuffers::FlatBufferBuilder builder;
    std::vector<flatbuffers::Offset<Arena::CombatEvent>> log;
    log.reserve(indexes.size());
    for (std::size_t i : indexes) {
      CombatEvent const& event = events[i];
      log.push_back(
          Arena::CreateCombatEvent(
              builder,
              Arena::CombatEventType(event.Type),
              event.Caster,
              event.Target,
              event.Spell,
              event.Amount,
              event.Duration,
              event.Crit,
              event.Periodic,
              Arena::InterruptReason(event.Reason)));
    }
    builder.Finish(Arena::CreateCombatLogDirect(builder, &log));
    session->second->Send({Arena::Opcode::CombatLog, builder});
  }

  // After the log: who killed whom is told once the death is
  for (CombatEvent const& event : events) {
    if (event.Type == CombatEventType::Death)
      OnDeath(event.Target, event.Caster);
  }
}

void World::OnDeath(uint32 victimId, uint32 killerId) {
  if (_boss && victimId == Boss::Id) {
    _boss->OnDeath();
    if (Player* killer = FindPlayer(killerId)) {
      killer->AddKill();
      killer->AddCoins(_settings.Boss.Reward);
      SendSystemMessage(
          Rooftree::StringFormat(
              "{} has slain {} (+{} coins)", killer->GetName(), _boss->GetName(),
              _settings.Boss.Reward));
    } else {
      SendSystemMessage(Rooftree::StringFormat("{} has fallen", _boss->GetName()));
    }
    _coroutines.Spawn(RespawnBossLater());
    return;
  }

  Player* victim = FindPlayer(victimId);
  if (!victim)
    return;

  victim->AddDeath();
  if (Player* killer = FindPlayer(killerId))
    killer->AddKill();
  if (std::string_view killer = GetUnitName(killerId); !killer.empty() && killerId != victimId) {
    SendSystemMessage(Rooftree::StringFormat("{} was slain by {}", victim->GetName(), killer));
  } else {
    SendSystemMessage(Rooftree::StringFormat("{} died", victim->GetName()));
  }

  _coroutines.Spawn(RespawnLater(victimId));
}

void World::Respawn(uint32 accountId) {
  Player* player = FindPlayer(accountId);
  if (!player || player->IsAlive())
    return;

  player->Revive();
  player->Relocate(
      frand(Player::Radius, _settings.Width - Player::Radius),
      frand(Player::Radius, _settings.Height - Player::Radius));
}

void World::SpawnCoin() {
  if (_coins.size() >= _settings.MaxCoins)
    return;

  _coins.push_back({
      .Id = _nextCoinId++,
      .X = frand(CoinRadius, _settings.Width - CoinRadius),
      .Y = frand(CoinRadius, _settings.Height - CoinRadius),
      .Value = _goldRush ? _settings.GoldRushCoinValue : 1,
  });
}

void World::SavePlayers() {
  // One transaction for everyone, queued to the async worker: the world thread doesn't wait
  ArenaDatabaseTransaction trans = ArenaDatabase.BeginTransaction();
  for (auto& [id, session] : _sessions) {
    if (Player* player = session->GetPlayer(); player && player->IsSaveNeeded())
      player->SaveToDB(trans);
  }
  for (auto& [id, lingering] : _lingering) {
    if (lingering.Character->IsSaveNeeded())
      lingering.Character->SaveToDB(trans);
  }

  if (trans->GetSize())
    ArenaDatabase.CommitTransaction(trans);
}

void World::SaveAllPlayersDirect() {
  ArenaDatabaseTransaction trans = ArenaDatabase.BeginTransaction();
  for (auto& [id, session] : _sessions) {
    if (Player* player = session->GetPlayer())
      player->SaveToDB(trans);
  }
  for (auto& [id, lingering] : _lingering)
    lingering.Character->SaveToDB(trans);

  if (trans->GetSize())
    ArenaDatabase.DirectCommitTransaction(trans);
}

void World::KickAll(std::string_view reason) {
  for (auto& [id, session] : _sessions)
    session->KickPlayer(reason, Rooftree::Net::WebSocket::CloseCode::GoingAway);
}

bool World::AreAllSocketsClosed() const {
  // Kicked sessions close their socket once the close frame is written
  for (auto& [id, session] : _sessions) {
    if (session->IsSocketOpen())
      return false;
  }
  return true;
}

void World::ClearSessions() {
  _sessions.clear();
  _lingering.clear();

  std::shared_ptr<ArenaSession> session;
  while (_addSessionQueue.next(session))
    ;
}

void World::SendSystemMessage(std::string_view text) {
  SendGlobalMessage(MakeSystemMessage(text));
}

void World::SendGlobalMessage(ServerPacket const& packet, bool unreliable /*= false*/) {
  for (auto& [id, session] : _sessions) {
    if (session->GetStatus() == STATUS_IN_GAME)
      session->Send(packet, unreliable);
  }
}

void World::SendFrames() {
  ++_tick;
  float const range = _settings.ViewDistance * _settings.ViewDistance;
  std::vector<Arena::UnitMotion> motions;
  std::vector<Arena::CoinSpot> coins;
  std::vector<flatbuffers::Offset<Arena::UnitInfo>> infos;
  std::vector<uint32> gone;

  // Each client its own: what its player sees
  for (auto& [id, session] : _sessions) {
    Player* viewer = session->GetPlayer();
    if (!viewer || session->GetStatus() != STATUS_IN_GAME)
      continue;

    std::vector<uint32> const& visible = _visibility.GetVisible(viewer->GetId());
    std::unordered_map<uint32, ArenaSession::SentUnitInfo>& sent = session->GetSentUnits();
    flatbuffers::FlatBufferBuilder unitsBuilder;
    motions.clear();
    infos.clear();
    gone.clear();
    for (uint32 visibleId : visible) {
      Unit* unit = FindUnit(visibleId);
      if (!unit)
        continue;
      motions.emplace_back(
          unit->GetId(), unit->GetX(), unit->GetY(), unit->GetFacing(), unit->GetHealth(),
          unit->GetMana());

      ArenaSession::SentUnitInfo info{
          .MaxHealth = unit->GetMaxHealth(),
          .MaxMana = unit->GetMaxMana(),
          .Power = uint8(unit->GetClass().Power),
          .Class = uint8(unit->GetClass().Class),
          .Target = unit->GetTargetId(),
          .AttackTarget = unit->GetAttackTargetId(),
          .ComboPoints = uint8(unit->GetComboPoints()),
      };
      Player* player = FindPlayer(visibleId);
      if (player) {
        info.Speed = _settings.PlayerSpeed * player->GetSpeedMultiplier();
        info.Score = player->GetScore();
        info.Total = player->GetTotalCoins();
        info.Kills = player->GetKills();
        info.Deaths = player->GetDeaths();
      } else {
        info.Speed = _boss->GetSpeed() * unit->GetSpeedMultiplier();
        info.Boss = true;
      }
      auto [known, added] = sent.try_emplace(visibleId, info);
      if (!added && known->second == info)
        continue;
      known->second = info;
      infos.push_back(
          Arena::CreateUnitInfoDirect(
              unitsBuilder,
              unit->GetId(),
              std::string(GetUnitName(visibleId)).c_str(),
              info.MaxHealth,
              info.MaxMana,
              Arena::PowerType(info.Power),
              Arena::PlayerClass(info.Class),
              info.Target,
              info.AttackTarget,
              info.ComboPoints,
              info.Speed,
              info.Score,
              info.Total,
              info.Kills,
              info.Deaths,
              info.Boss));
    }

    // Out of sight, or gone from the world: forgotten, all of it is sent again if it comes back
    std::erase_if(sent, [&](auto const& entry) {
      if (std::ranges::any_of(motions, [&](Arena::UnitMotion const& motion) {
            return motion.id() == entry.first;
          }))
        return false;
      gone.push_back(entry.first);
      return true;
    });

    // First, reliably: KCP flushes it before the unreliable Frame, which then rarely comes first
    if (!infos.empty() || !gone.empty()) {
      unitsBuilder.Finish(Arena::CreateUnitsDirect(unitsBuilder, &infos, &gone));
      ServerPacket units(Arena::Opcode::Units, unitsBuilder);
      _updateStats.UnitsBytes += units.GetPacket().size();
      session->Send(units);
    }

    coins.clear();
    for (Coin const& coin : _coins) {
      float dx = coin.X - viewer->GetX();
      float dy = coin.Y - viewer->GetY();
      if (dx * dx + dy * dy <= range)
        coins.emplace_back(coin.Id, coin.X, coin.Y, coin.Value);
    }

    flatbuffers::FlatBufferBuilder builder;
    builder.Finish(Arena::CreateFrameDirect(builder, _tick, &motions, &coins, _goldRush));
    ServerPacket frame(Arena::Opcode::Frame, builder);
    ++_updateStats.Frames;
    _updateStats.FrameBytes += frame.GetPacket().size();
    _updateStats.FrameUnits += motions.size();
    if (frame.GetPacket().size() > Rooftree::Net::Kcp::MaxBodySize)
      ++_updateStats.FramesReliable;

    // Every tick, the next one replaces it: over KCP it
    // may be lost rather than hold up the ones after it
    session->Send(frame, true);
  }
}
