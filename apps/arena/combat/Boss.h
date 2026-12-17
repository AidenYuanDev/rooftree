/*
 * This file is part of Rooftree, under the GNU GPL, version 3 or later: see COPYING.
 *
 * A boss: a unit the server plays, in the middle of the field. Two coroutines run it, both on the
 * world's GameClock tree:
 *
 *   Chase    every frame (the world's NextFrame): picks the nearest living player within
 *            AggroRange (keeps its target while that one stays within half as far again), auto
 *            attacks it, walks into melee range, faces it; with nobody near, walks home
 *   Spells   on the boss's own clock, under the world's: Fireball, Poison, Hammer at their
 *            intervals, at its target, round and round
 *
 * While the boss is stunned its clock stands still (Pause/Resume), so a stun puts its whole spell
 * rotation off by as long, still as far apart: what the players' stun is worth. It dies like any
 * unit; OnDeath stops both coroutines, Spawn brings it back as new.
 *
 * Its numbers are Arena.Boss.* (BossSettings), read anew each time round, so a reload applies to the
 * next wait. World thread only.
 */

#ifndef ARENA_BOSS_H
#define ARENA_BOSS_H

#include "CoroutineScope.h"
#include "Duration.h"
#include "GameClock.h"
#include "Pulse.h"
#include "Task.h"
#include "Ticker.h"
#include "Unit.h"

#include <functional>
#include <string>

struct BossSettings {
  bool Enabled = true;  // at startup only
  std::string Name = "Cinder Warden";
  uint32 MaxHealth = 3000;
  uint32 MaxMana = 1000;
  uint32 ManaRegen = 20;  // a second
  float Speed = 120.0f;   // per second
  float AggroRange = 250.0f;
  Milliseconds FireballInterval = 6s;
  Milliseconds PoisonInterval = 8s;
  Milliseconds HammerInterval = 15s;
  Milliseconds RespawnTime = 60s;
  uint32 Reward = 25;  // coins for the player who lands the killing blow
};

class Boss : public Unit {
 public:
  // Far from any account id: players' unit ids are theirs
  static constexpr uint32 Id = 4000000001u;

  // The nearest living player within range of the boss, or none
  using FindTarget = std::function<Unit*(Boss const& boss, float range)>;

  // settings, frames and frameStart outlive it; its clock hangs under worldClock
  Boss(
      BossSettings const& settings,
      Rooftree::GameClock& worldClock,
      Rooftree::Ticker const& frames,
      Rooftree::Pulse& frameStart,
      FindTarget findTarget);
  ~Boss() override;

  std::string const& GetName() const { return _settings.Name; }
  float GetSpeed() const { return _settings.Speed; }
  Rooftree::GameClock const& GetClock() const { return _clock; }

  // Alive and full at x, y, its home from now on; its coroutines start
  void Spawn(float x, float y);
  // After its Death event: its coroutines stop, its clock runs again
  void OnDeath();

 private:
  Rooftree::Task<void> Chase();
  Rooftree::Task<void> Spells();
  // The target it keeps or a new one; nullptr with nobody near
  Unit* PickTarget();
  void Face(float x, float y);
  // Toward x, y by a frame's walk, stopping that far short of it
  void WalkTo(float x, float y, float stop);
  void Cast(uint32 spellId);

  BossSettings const& _settings;
  Rooftree::Ticker const& _frames;
  Rooftree::Pulse& _frameStart;
  FindTarget _findTarget;
  float _homeX = 0.0f;
  float _homeY = 0.0f;

  Rooftree::GameClock _clock;  // its spells', standing still while it is stunned
  // Last: destroyed first, while the clock they wait on is still there
  Rooftree::CoroutineScope _scripts;
};

#endif  // ARENA_BOSS_H
