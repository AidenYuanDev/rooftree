/*
 * This file is part of Rooftree, under the GNU GPL, version 3 or later: see COPYING.
 */

#include "Boss.h"

#include "CombatMap.h"
#include "Log.h"

#include <cmath>
#include <exception>

namespace {
// SpellStore's: an Adventurer's, which the boss is
enum : uint32 {
  SPELL_FIREBALL = 2,
  SPELL_POISON   = 3,
  SPELL_HAMMER   = 5,
};

// Keeps its target while it is this much farther than AggroRange
constexpr float LeashFactor = 1.5f;
}  // namespace

Boss::Boss(
    BossSettings const& settings,
    Rooftree::GameClock& worldClock,
    Rooftree::Ticker const& frames,
    Rooftree::Pulse& frameStart,
    FindTarget findTarget)
    : Unit(Id, settings.MaxHealth, settings.MaxMana),
      _settings(settings),
      _frames(frames),
      _frameStart(frameStart),
      _findTarget(std::move(findTarget)),
      _clock(worldClock),
      _scripts([](std::exception_ptr error) {
        try {
          std::rethrow_exception(error);
        } catch (std::exception const& e) {
          RT_LOG_ERROR("arena.boss", "A boss coroutine threw: {}", e.what());
        } catch (...) {
          RT_LOG_ERROR("arena.boss", "A boss coroutine threw something not an exception");
        }
      }) {
  SetManaRegen(settings.ManaRegen);
}

Boss::~Boss() {
  // Before the clock they wait on goes
  _scripts.DestroyAll();
}

void Boss::Spawn(float x, float y) {
  _scripts.DestroyAll();
  if (_clock.IsPaused())
    _clock.Resume();
  Revive();
  StopAttack();
  SetTargetId(0);
  SetMoving(false);
  Relocate(x, y);
  _homeX = x;
  _homeY = y;
  _scripts.Spawn(Chase());
  _scripts.Spawn(Spells());
}

void Boss::OnDeath() {
  _scripts.DestroyAll();
  if (_clock.IsPaused())
    _clock.Resume();
  SetTargetId(0);
}

Rooftree::Task<void> Boss::Chase() {
  for (;;) {
    co_await _frameStart.Wait();

    // A stun stops its spells' time as long as it lasts
    bool stunned = IsStunned();
    if (stunned && !_clock.IsPaused())
      _clock.Pause();
    else if (!stunned && _clock.IsPaused())
      _clock.Resume();
    if (stunned)
      continue;

    Unit* target = PickTarget();
    if (!target) {
      StopAttack();
      SetTargetId(0);
      WalkTo(_homeX, _homeY, 0.0f);
      continue;
    }

    SetTargetId(target->GetId());
    if (GetAttackTargetId() != target->GetId())
      StartAttack(target->GetId());
    Face(target->GetX(), target->GetY());
    // A cast that takes time is cast standing; in reach it swings
    if (IsCasting() || GetDistance(*target) <= MeleeRange) {
      SetMoving(false);
      continue;
    }
    WalkTo(target->GetX(), target->GetY(), 2 * Radius + MeleeRange / 2);
  }
}

Rooftree::Task<void> Boss::Spells() {
  for (;;) {
    co_await _clock.Wait(_settings.FireballInterval);
    Cast(SPELL_FIREBALL);
    co_await _clock.Wait(_settings.PoisonInterval);
    Cast(SPELL_POISON);
    co_await _clock.Wait(_settings.HammerInterval);
    Cast(SPELL_HAMMER);
  }
}

Unit* Boss::PickTarget() {
  if (CombatMap* map = GetMap()) {
    Unit* current = map->FindUnit(GetTargetId());
    if (current && current != this && current->IsAlive() &&
        GetDistance(*current) <= _settings.AggroRange * LeashFactor)
      return current;
  }
  return _findTarget ? _findTarget(*this, _settings.AggroRange) : nullptr;
}

void Boss::Face(float x, float y) {
  float dx = x - GetX();
  float dy = y - GetY();
  if (dx != 0.0f || dy != 0.0f)
    SetFacing(std::atan2(dy, dx));
}

void Boss::WalkTo(float x, float y, float stop) {
  float dx = x - GetX();
  float dy = y - GetY();
  float distance = std::hypot(dx, dy);
  float step = _settings.Speed * GetSpeedMultiplier() * float(_frames.GetInterval().count()) /
               1000.0f;
  if (distance <= stop || step <= 0.0f) {
    SetMoving(false);
    return;
  }

  Face(x, y);
  float move = std::min(step, distance - stop);
  float newX = GetX() + dx / distance * move;
  float newY = GetY() + dy / distance * move;
  if (CombatMap* map = GetMap())
    map->ClampToField(newX, newY, Radius);
  Relocate(newX, newY);
  SetMoving(true);
}

void Boss::Cast(uint32 spellId) {
  if (!IsAlive() || !GetTargetId())
    return;
  // Stands for it; refused (out of range, no mana) is fine, the next one comes round
  SetMoving(false);
  CastSpell(spellId, GetTargetId());
}
