/*
 * This file is part of Rooftree, under the GNU GPL, version 3 or later: see COPYING.
 *
 * The world thread's state: the sessions, the coins on the field, the
 * combat between the players and the timed world events. Everything here runs on the world thread
 * (main.cpp's update loop) except AddSession, StopNow and RequestReload, which other
 * threads use to hand work to it.
 *
 * One clock moves the world: Update(diff), whenever the clock has something due (main.cpp's
 * ClockPump; Arena.MinUpdateDiff of real time apart at least), reloads the config if SIGHUP asked
 * for it (nothing else runs, so cached settings need no lock) and moves the GameClock by diff. Everything else is a coroutine waiting on that clock, resumed in the order of
 * its time: the coin spawns, gold rushes, saves and respawns, and every Arena.TickInterval a frame
 * (a Ticker on the clock, at most Arena.TickMaxCatchUp of them in one update):
 *   1. add the sessions the network threads logged in, update every session (run its messages)
 *   2. move the players, collect coins, work out who sees whom (combat/Visibility.h), run the
 *      combat (casts, auras) and send what happened in it
 *   3. send every client its Frame: where what it sees
 *      is now (and before it, Units: what else changed)
 * Whatever is due at a frame's time goes before it (it waited longer). co_await NextFrame() goes
 * on as the next frame starts, before its messages: what it changes goes out in that frame.
 *
 * A boss (combat/Boss.h, Arena.Boss) stands in the middle of the field: a unit like the players,
 * seen and hit like them, run by its own coroutines; its spells on its own clock under the world's,
 * which stands still while it is stunned. Whoever kills it gets Arena.Boss.Reward coins; it comes
 * back after Arena.Boss.RespawnTime.
 *
 * A player whose connection went stays in the world for Arena.LingerTime, standing, still to be
 * hit: a login in that time takes it over as it was (hurt, dead, on cooldown), so a relog heals or
 * revives nothing. After it, it is saved and goes.
 *
 * A client hears only of what its player sees: the Frame lists the players within
 * Arena.World.ViewDistance (Arena.World.MaxVisible of them at most, the nearest) and the coins in
 * that distance, the combat log the events whose caster or target it sees.
 * System messages still go to all.
 *
 * The Frame goes every tick unreliably and holds only what changes all the time (position, facing,
 * health, mana) in structs, to fit one datagram; the rest of a unit goes reliably in Units once
 * when the client starts seeing it and again whenever it changes. Each session keeps what it was
 * told (ArenaSession::GetSentUnits) to know what changed.
 */

#ifndef ARENA_WORLD_H
#define ARENA_WORLD_H

#include "Boss.h"
#include "CombatMap.h"
#include "CoroutineScope.h"
#include "Define.h"
#include "Duration.h"
#include "GameClock.h"
#include "LockedQueue.h"
#include "Pulse.h"
#include "Signal.h"
#include "Task.h"
#include "Ticker.h"
#include "Visibility.h"

#include <atomic>
#include <exception>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

class ArenaSession;
class Config;
class Player;
class ServerPacket;

// Arena.* of the config, reloadable
struct WorldSettings {
  float Width = 1000.0f;
  float Height = 700.0f;
  float PlayerSpeed = 220.0f;   // per second
  float ViewDistance = 600.0f;  // a player sees this far
  uint32 MaxVisible = 30;       // players in one Frame at most, itself too; 0 for no limit
  uint32 MaxCoins = 15;
  Milliseconds CoinSpawnInterval = 1s;
  Milliseconds GoldRushInterval = 60s;
  Milliseconds GoldRushDuration = 10s;
  uint32 GoldRushCoinValue = 3;
  Milliseconds SaveInterval = 30s;
  Milliseconds IdleTimeout = 30s;
  uint32 MaxChatLength = 200;         // characters
  Milliseconds ChatInterval = 500ms;  // between two lines of one player
  Milliseconds RespawnTime = 5s;
  Milliseconds LingerTime = 30s;     // a disconnected player stays in the world
  Milliseconds TickInterval = 50ms;  // between two frames
  uint32 TickMaxCatchUp = 3;         // frames in one update at most, behind
  BossSettings Boss;                 // Arena.Boss.*
  std::string Motd;
};

class World {
 public:
  static World* instance();

  World(World const&) = delete;
  World& operator=(World const&) = delete;

  void LoadConfigSettings(Config const& config);
  WorldSettings const& GetSettings() const { return _settings; }

  // Schedules the world events, once before the first Update
  void SetInitialWorldSettings();

  CombatMap& GetCombatMap() { return _combat; }
  // What moves everything in the world: Update moves it, the loop sleeps until it has something due
  Rooftree::GameClock const& GetClock() const { return _clock; }

  // World thread, co_await: goes on as the next frame starts (not the clock's next update, 2 ms on)
  [[nodiscard]] auto NextFrame() { return _frameStart.Wait(); }

  // Any thread: queued, the session is added in the next Update
  void AddSession(std::shared_ptr<ArenaSession> session);

  void Update(uint32 diff);

  // Any thread
  static void StopNow() { _stopEvent = true; }
  static bool IsStopped() { return _stopEvent; }
  void RequestReload() { _reloadRequested = true; }

  // Shutdown, after the update loop ended
  void SaveAllPlayersDirect();
  void KickAll(std::string_view reason);  // with 1001 Going Away
  bool AreAllSocketsClosed() const;
  void ClearSessions();

  // A SystemMessage to everyone in game
  void SendSystemMessage(std::string_view text);
  // unreliable: may be lost over KCP, for what the next one replaces
  void SendGlobalMessage(ServerPacket const& packet, bool unreliable = false);

 private:
  World() = default;

  void AddQueuedSessions();
  void UpdateSessions(uint32 diff);
  // Its player, if any, lingers
  void RemoveSession(ArenaSession& session);
  void UpdateLingering(uint32 diff);
  // Saved and gone
  void RemovePlayer(Player& player);
  // In game or lingering
  Player* FindPlayer(uint32 id) const;
  // A player or the boss
  Unit* FindUnit(uint32 id) const;
  std::string_view GetUnitName(uint32 id) const;
  // The nearest living player in game within range of the boss
  Unit* FindBossTarget(Boss const& boss, float range) const;
  void UpdatePlayers(uint32 diff);
  void UpdateVisibility();
  void UpdateCombat(uint32 diff);
  void OnDeath(uint32 victimId, uint32 killerId);
  void Respawn(uint32 accountId);
  void SpawnCoin();
  void SavePlayers();

  // The world's coroutines, in _coroutines, each waiting for game time on _clock. Settings are read
  // again every time round, so a reload applies to the next wait
  Rooftree::Task<void> SpawnCoins();
  Rooftree::Task<void> SavePlayersEvery();
  Rooftree::Task<void> KeepDatabaseAlive();
  Rooftree::Task<void> LogUpdateStatsEvery();
  // Every TickInterval: Frame
  Rooftree::Task<void> RunFrames();
  void Frame(uint32 diff);
  // Every GoldRushInterval, for GoldRushDuration
  Rooftree::Task<void> GoldRushes();
  Rooftree::Task<void> RespawnLater(uint32 accountId);
  // In the middle of the field
  void SpawnBoss();
  Rooftree::Task<void> RespawnBossLater();
  static void OnCoroutineError(std::exception_ptr error);
  // Each client its Units, if any, and its Frame
  void SendFrames();
  void LogUpdateStats();

  struct Coin {
    uint32 Id;
    float X;
    float Y;
    uint32 Value;
  };

  static inline std::atomic<bool> _stopEvent = false;
  std::atomic<bool> _reloadRequested = false;

  WorldSettings _settings;

  LockedQueue<std::shared_ptr<ArenaSession>> _addSessionQueue;
  std::unordered_map<uint32, std::shared_ptr<ArenaSession>> _sessions;  // by account id

  struct Lingering {
    std::unique_ptr<Player> Character;
    Milliseconds Left;
  };
  std::unordered_map<uint32, Lingering> _lingering;  // by account id

  std::vector<Coin> _coins;
  uint32 _nextCoinId = 1;
  bool _goldRush = false;
  uint32 _tick = 0;  // Frame.tick

  CombatMap _combat;
  Visibility _visibility;  // as of this update's movement

  // Since the last LogUpdateStats
  struct UpdateStats {
    uint32 Updates = 0;
    std::chrono::microseconds Total = 0us;
    std::chrono::microseconds Max = 0us;
    uint64 CombatEvents = 0;
    uint64 Frames = 0;
    uint64 FrameBytes = 0;
    uint64 FramesReliable = 0;  // too large for one datagram: KCP sends them reliably
    uint64 FrameUnits = 0;
    uint64 UnitsBytes = 0;  // Units messages'
  } _updateStats;

  Rooftree::GameClock _clock;
  Rooftree::Ticker _frames{_clock, 50ms};
  Rooftree::Pulse _frameStart;  // fired as each frame starts: NextFrame
  // Its clock under _clock, its coroutines waiting on it and on _frameStart: goes before them
  std::unique_ptr<Boss> _boss;
  Rooftree::Signal<> _goldRushStarted;  // the first rush coin comes at once, not after the interval
  // Last: destroyed first, while the clock and the signal its coroutines wait for are still there
  Rooftree::CoroutineScope _coroutines{&World::OnCoroutineError};
};

#define sWorld World::instance()

#endif  // ARENA_WORLD_H
