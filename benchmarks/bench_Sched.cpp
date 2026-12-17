/*
 * Per-tick cost of the schedulers a game loop calls every update: EventMap (a creature's AI),
 * TaskScheduler, and GameClock (coroutines waiting for game time).
 */

#include "CoroutineScope.h"
#include "EventMap.h"
#include "GameClock.h"
#include "Signal.h"
#include "TaskScheduler.h"
#include "rooftree_benchmark.h"

#include <optional>
#include <vector>

using namespace std::chrono_literals;

TEST_CASE("EventMap", "[sched]") {
  for (int events : {10, 100, 1000}) {
    BENCHMARK(Bench::Name("schedule and execute", events, "events")) {
      EventMap map;
      for (int i = 1; i <= events; ++i)
        map.ScheduleEvent(uint16(i), Milliseconds(i % 50 * 100));
      map.Update(5000);
      int executed = 0;
      while (map.ExecuteEvent())
        ++executed;
      return executed;
    };
  }

  // A boss script: a handful of repeating abilities,
  // Update(100) every tick, nothing due on most ticks
  EventMap boss;
  for (uint16 id = 1; id <= 8; ++id)
    boss.ScheduleEvent(id, Milliseconds(id * 1500));
  BENCHMARK("boss AI tick (8 repeating events, 100 ms)") {
    boss.Update(100);
    int executed = 0;
    while (uint16 id = boss.ExecuteEvent()) {
      boss.Repeat(Milliseconds(id * 1500));
      ++executed;
    }
    return executed;
  };

  EventMap groups;
  BENCHMARK("CancelEventGroup out of 100 events in 4 groups") {
    for (uint16 id = 1; id <= 100; ++id)
      groups.ScheduleEvent(id, 10s, id % 4 + 1);
    groups.CancelEventGroup(2);
    groups.Reset();
    return groups.Empty();
  };
}

TEST_CASE("TaskScheduler", "[sched]") {
  for (int tasks : {10, 100, 1000}) {
    BENCHMARK(Bench::Name("schedule and run once", tasks, "tasks")) {
      TaskScheduler scheduler;
      int ran = 0;
      for (int i = 0; i < tasks; ++i)
        scheduler.Schedule(Milliseconds(i % 50 * 100), [&ran](TaskContext) { ++ran; });
      scheduler.Update(5s);
      return ran;
    };
  }

  TaskScheduler repeating;
  int ticks = 0;
  for (int i = 1; i <= 8; ++i) {
    repeating.Schedule(Milliseconds(i * 1500), [&ticks](TaskContext context) {
      ++ticks;
      context.Repeat();
    });
  }
  BENCHMARK("tick (8 repeating tasks, 100 ms)") {
    repeating.Update(100ms);
    return ticks;
  };

  TaskScheduler idle;
  idle.Schedule(24h * 365, [](TaskContext) {});
  BENCHMARK("tick with nothing due") {
    idle.Update(100ms);
    return 0;
  };
}

namespace {
// One ability of a boss script, as a coroutine: the same as the EventMap's boss below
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

Rooftree::Task<void> Answer(Rooftree::Signal<int>& signal, Rooftree::GameClock& clock, int& got) {
  std::optional<int> value = co_await signal.WaitFor(clock, 30s);
  got += value.value_or(0);
}
}  // namespace

TEST_CASE("GameClock", "[sched]") {
  // The EventMap's boss AI tick, written as 8 coroutines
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
}
