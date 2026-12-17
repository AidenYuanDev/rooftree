/*
 * This file is part of Rooftree, under the GNU GPL, version 3 or later: see COPYING.
 *
 * The boss in a world of its own: a clock, frames every 50 ms (a Ticker) that fire the frame's
 * Pulse and then run the combat, as World does.
 */

#include "Boss.h"
#include "CombatMap.h"
#include "CoroutineScope.h"
#include "SpellInfo.h"

#include <catch2/catch_all.hpp>

#include <algorithm>
#include <vector>

using namespace std::chrono_literals;

namespace {
enum : uint32 {
  SPELL_FIREBALL = 2,
  SPELL_HAMMER   = 5,
};

struct BossWorld {
  CombatMap Map{42};
  Rooftree::GameClock Clock;
  Rooftree::Ticker Frames{Clock, 50ms};
  Rooftree::Pulse FrameStart;
  BossSettings Settings;
  std::vector<Unit*> Players;
  Rooftree::CoroutineScope Scope{nullptr};
  std::unique_ptr<Boss> TheBoss;

  BossWorld() {
    Map.SetField(1000.0f, 700.0f);
    Scope.Spawn(RunFrames());
  }

  void Start(float x = 500.0f, float y = 350.0f) {
    TheBoss = std::make_unique<Boss>(
        Settings, Clock, Frames, FrameStart, [this](Boss const& boss, float range) -> Unit* {
          Unit* nearest = nullptr;
          for (Unit* player : Players) {
            if (player->IsAlive() && boss.GetDistance(*player) <= range &&
                (!nearest || boss.GetDistance(*player) < boss.GetDistance(*nearest)))
              nearest = player;
          }
          return nearest;
        });
    TheBoss->SetCritChance(0);
    Map.AddUnit(*TheBoss);
    TheBoss->Spawn(x, y);
  }

  void Add(Unit& player, float x, float y) {
    player.Relocate(x, y);
    player.SetCritChance(0);
    Map.AddUnit(player);
    Players.push_back(&player);
  }

  // To the clock's time, 10 ms an update as a world would: one big update runs only the Ticker's
  // catch-up of frames
  void RunTo(Milliseconds time) {
    while (Clock.Now() < time)
      Clock.Update(std::min(Milliseconds(10), time - Clock.Now()));
  }

  Rooftree::Task<void> RunFrames() {
    for (;;) {
      co_await Frames.Next();
      FrameStart.Fire();
      Map.Update(50);
      Map.TakeEvents();
    }
  }
};

bool CastingFireball(Boss const& boss) {
  return boss.IsCasting() && boss.GetCurrentSpell()->Id == SPELL_FIREBALL;
}
}  // namespace

TEST_CASE("The boss walks up to a player within reach and attacks it", "[boss]") {
  // Arrange: 100 apart, the boss walks 6 a frame
  BossWorld world;
  Unit player{1, 2000, 100};
  world.Add(player, 600.0f, 350.0f);
  world.Start();

  // Act
  world.RunTo(1s);

  // Assert
  CHECK(world.TheBoss->GetDistance(player) <= Unit::MeleeRange);
  CHECK(world.TheBoss->GetTargetId() == player.GetId());
  CHECK(world.TheBoss->GetAttackTargetId() == player.GetId());
  CHECK(player.GetHealth() < player.GetMaxHealth());
}

TEST_CASE(
    "The boss leaves a player out of reach alone and goes home after one that runs",
    "[boss]") {
  // Arrange
  BossWorld world;
  Unit far{1, 2000, 100};
  world.Add(far, 900.0f, 350.0f);
  world.Start();

  // Act: nobody within 250; then one comes, and runs far away
  world.RunTo(1s);
  float stayedAt = world.TheBoss->GetX();
  far.Relocate(600.0f, 350.0f);
  world.RunTo(2s);
  bool chased = world.TheBoss->GetX() > 500.0f;
  far.Relocate(990.0f, 690.0f);
  world.RunTo(10s);

  // Assert
  CHECK(stayedAt == 500.0f);
  CHECK(chased);
  CHECK(world.TheBoss->GetTargetId() == 0);
  CHECK(world.TheBoss->GetX() == 500.0f);
  CHECK(world.TheBoss->GetY() == 350.0f);
}

TEST_CASE("The boss casts its spells on its own clock: Fireball at 6 s", "[boss]") {
  // Arrange
  BossWorld world;
  Unit player{1, 5000, 100};
  world.Add(player, 560.0f, 350.0f);
  world.Start();

  // Act
  world.RunTo(5999ms);
  bool before = CastingFireball(*world.TheBoss);
  world.RunTo(6000ms);

  // Assert
  CHECK_FALSE(before);
  CHECK(CastingFireball(*world.TheBoss));
}

TEST_CASE("A stun stops the boss's clock: its Fireball comes 2 s later", "[boss]") {
  // Arrange: a player in reach stuns it at 1 s for 2 s
  BossWorld world;
  Unit player{1, 5000, 100};
  world.Add(player, 560.0f, 350.0f);
  world.Start();
  world.RunTo(1s);
  REQUIRE(world.TheBoss->GetDistance(player) <= Unit::MeleeRange);

  // Act
  REQUIRE(player.CastSpell(SPELL_HAMMER, Boss::Id) == CastResult::Ok);
  world.RunTo(2s);
  bool pausedWhileStunned = world.TheBoss->GetClock().IsPaused();
  world.RunTo(7999ms);
  bool before = CastingFireball(*world.TheBoss);
  world.RunTo(8000ms);

  // Assert: paused from the frame after the stun (1050) to the frame after it ended (3050)
  CHECK(pausedWhileStunned);
  CHECK_FALSE(before);
  CHECK(CastingFireball(*world.TheBoss));
  CHECK(world.TheBoss->GetClock().Now() == 6000ms);
}

TEST_CASE("A dead boss stops, and comes back full at home when spawned", "[boss]") {
  // Arrange
  BossWorld world;
  world.Settings.MaxHealth = 50;
  Unit player{1, 5000, 100};
  world.Add(player, 560.0f, 350.0f);
  world.Start();
  world.RunTo(1s);

  // Act: killed; 10 s on, nothing of it runs
  world.TheBoss->TakeDamage(player.GetId(), 0, 1000, false, false);
  world.TheBoss->OnDeath();
  bool waitingAfterDeath = !world.TheBoss->GetClock().Empty();
  uint32 healthBefore = player.GetHealth();
  world.RunTo(11s);
  uint32 healthAfter = player.GetHealth();
  world.TheBoss->Spawn(500.0f, 350.0f);

  // Assert
  CHECK_FALSE(waitingAfterDeath);
  CHECK(healthAfter == healthBefore);
  CHECK(world.TheBoss->IsAlive());
  CHECK(world.TheBoss->GetHealth() == 50);
  CHECK(world.TheBoss->GetX() == 500.0f);
}
