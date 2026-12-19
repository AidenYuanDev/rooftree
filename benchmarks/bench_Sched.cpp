/*
 * Per-tick cost of what a game loop runs every update: GameClock (coroutines waiting for game
 * time), its clock tree (a clock per boss under the world's), Pulse (waiting for the next frame).
 */

#include "CoroutineScope.h"
#include "GameClock.h"
#include "GameSignal.h"
#include "Pulse.h"
#include "rooftree_benchmark.h"

#include <memory>
#include <optional>
#include <vector>

using namespace std::chrono_literals;

namespace {
// One ability of a boss script, as a coroutine
Rooftree::Task<void> Ability(Rooftree::GameClock& clock, Milliseconds every, int& executed) {
  for (;;) {
    co_await clock.Wait(every);
    ++executed;
  }
}

Rooftree::Task<void> WaitOnce(Rooftree::GameClock& clock, Milliseconds delay, int& resumed) {
  co_await clock.Wait(delay);
  ++resumed;
}

Rooftree::Task<void> EveryFrame(Rooftree::Pulse& frame, int& ran) {
  for (;;) {
    co_await frame.Wait();
    ++ran;
  }
}

Rooftree::Task<void> Answer(Rooftree::Signal<int>& signal, Rooftree::GameClock& clock, int& got) {
  std::optional<int> value = co_await signal.WaitFor(clock, 30s);
  got += value.value_or(0);
}
}  // namespace

TEST_CASE("GameClock", "[sched]") {
  // A boss AI tick: 8 abilities, each a coroutine
  Rooftree::GameClock boss;
  Rooftree::CoroutineScope bossScripts(nullptr);
  int bossExecuted = 0;
  for (int id = 1; id <= 8; ++id)
    bossScripts.Spawn(Ability(boss, Milliseconds(id * 1500), bossExecuted));
  BENCHMARK("boss AI tick (8 coroutine loops, 100 ms)") {
    boss.Update(100ms);
    return bossExecuted;
  };

  for (int waiting : {100, 1000, 10000}) {
    BENCHMARK_ADVANCED(Bench::Name("wait and resume", waiting, "coroutines"))(
        Catch::Benchmark::Chronometer meter) {
      meter.measure([&] {
        Rooftree::GameClock clock;
        Rooftree::CoroutineScope scope(nullptr);
        int resumed = 0;
        for (int i = 0; i < waiting; ++i)
          scope.Spawn(WaitOnce(clock, Milliseconds(i * 7919 % 5000), resumed));
        clock.Update(5s);
        return resumed;
      });
    };
  }

  // Many monsters waiting, their scripts far apart: a tick where nothing is due
  Rooftree::GameClock quiet;
  Rooftree::CoroutineScope quietScripts(nullptr);
  int quietExecuted = 0;
  for (int i = 0; i < 10000; ++i)
    quietScripts.Spawn(Ability(quiet, 1h + Milliseconds(i), quietExecuted));
  BENCHMARK("tick with 10000 waiting, nothing due") {
    quiet.Update(1ms);
    return quietExecuted;
  };

  BENCHMARK_ADVANCED("Signal::WaitFor answered (1000 trades)")(
      Catch::Benchmark::Chronometer meter) {
    meter.measure([&] {
      Rooftree::GameClock clock;
      Rooftree::CoroutineScope scope(nullptr);
      std::vector<Rooftree::Signal<int>> answers(1000);
      int got = 0;
      for (auto& answer : answers)
        scope.Spawn(Answer(answer, clock, got));
      for (auto& answer : answers)
        answer.Set(1);
      return got;
    });
  };

  // 100 bosses, each its 8 abilities on its own clock under the world's
  Rooftree::GameClock world;
  std::vector<std::unique_ptr<Rooftree::GameClock>> bossClocks;
  Rooftree::CoroutineScope bossesScripts(nullptr);
  int bossesExecuted = 0;
  for (int b = 0; b < 100; ++b) {
    bossClocks.push_back(std::make_unique<Rooftree::GameClock>(world));
    for (int id = 1; id <= 8; ++id)
      bossesScripts.Spawn(Ability(*bossClocks.back(), Milliseconds(id * 1500 + b), bossesExecuted));
  }
  BENCHMARK("world tick (100 bosses on their own clocks, 8 loops each, 100 ms)") {
    world.Update(100ms);
    return bossesExecuted;
  };
  BENCHMARK("stun a boss (Delay 2 s) and tick") {
    bossClocks[bossesExecuted % 100]->Delay(2s);
    world.Update(100ms);
    return bossesExecuted;
  };

  Rooftree::Pulse frame;
  Rooftree::CoroutineScope frameScripts(nullptr);
  int frameRan = 0;
  for (int i = 0; i < 1000; ++i)
    frameScripts.Spawn(EveryFrame(frame, frameRan));
  BENCHMARK("Pulse::Fire, 1000 waiting for the next frame") {
    frame.Fire();
    return frameRan;
  };

  // Before the clocks they wait on
  bossesScripts.DestroyAll();
}
