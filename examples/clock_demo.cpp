/*
 * This file is part of Rooftree, under the GNU GPL, version 3 or later: see COPYING.
 *
 * clock_demo: a game world's timed things as coroutines on one GameClock, the way the arena runs
 * them (docs/09-game-clock.md).
 *
 *   world clock     moved by real time; a heartbeat every 200 ms, a one-shot after 1 s
 *   frames          a Ticker every 50 ms on it; NextFrame (a Pulse) for what waits for a frame
 *   boss clock      under the world's: Fireball every 400 ms until it enrages at 1.5 s; a stun at
 *                   700 ms stops its clock for 300 ms, putting its whole script off by as long
 *
 * One thread, nothing else updates anything: the ClockPump updates the world clock when something
 * on it is due and sleeps in between, the coroutines are resumed in the order of their time.
 */

#include "ClockPump.h"
#include "Config.h"
#include "CoroutineScope.h"
#include "GameClock.h"
#include "IoContext.h"
#include "Log.h"
#include "Pulse.h"
#include "Task.h"
#include "Ticker.h"

#include <print>

using namespace std::chrono_literals;

namespace {
struct Demo {
  Rooftree::GameClock World;
  Rooftree::Ticker Frames{World, 50ms};
  Rooftree::Pulse FrameStart;
  Rooftree::GameClock Boss{World};
  bool Enraged = false;
  bool Done = false;
  Rooftree::CoroutineScope Scope{nullptr};

  Rooftree::Task<void> Heartbeat() {
    for (int beat = 1; beat <= 9; ++beat) {
      co_await World.Wait(200ms);
      RT_LOG_INFO("demo.clock", "[world {:>4}] heartbeat #{}", World.Now().count(), beat);
    }
  }

  Rooftree::Task<void> OneShot() {
    co_await World.Wait(1s);
    RT_LOG_INFO("demo.clock", "[world {:>4}] one-shot after 1 s", World.Now().count());
  }

  Rooftree::Task<void> RunFrames() {
    for (;;) {
      co_await Frames.Next();
      FrameStart.Fire();
    }
  }

  Rooftree::Task<void> Fireballs() {
    co_await Boss.Wait(300ms);
    while (!Enraged) {
      RT_LOG_INFO(
          "demo.clock", "[world {:>4}, boss {:>4}] Fireball!", World.Now().count(),
          Boss.Now().count());
      co_await Boss.Wait(400ms);
    }
  }

  Rooftree::Task<void> Enrage() {
    co_await Boss.Wait(1500ms);
    Enraged = true;
    RT_LOG_INFO(
        "demo.clock", "[world {:>4}, boss {:>4}] Enrage, fireballs stop", World.Now().count(),
        Boss.Now().count());
  }

  Rooftree::Task<void> Stun() {
    co_await World.Wait(700ms);
    RT_LOG_INFO("demo.clock", "[world {:>4}] the boss is stunned for 300 ms", World.Now().count());
    Boss.Delay(300ms);
    // Its effect shows on the next frame
    co_await FrameStart.Wait();
    RT_LOG_INFO("demo.clock", "[world {:>4}] next frame", World.Now().count());
  }

  Rooftree::Task<void> End() {
    co_await World.Wait(2000ms);
    Done = true;
  }
};
}  // namespace

int main(int argc, char** argv) {
  std::string configFile = argc > 1 ? argv[1] : "rooftree.yaml";
  if (Rooftree::Result<> loaded = sConfigMgr->LoadFile(configFile); !loaded)
    std::print(stderr, "Could not load {} ({}), using defaults\n", configFile, loaded.error());

  sLog->LoadFromConfig();

  Demo demo;
  demo.Scope.Spawn(demo.Heartbeat());
  demo.Scope.Spawn(demo.OneShot());
  demo.Scope.Spawn(demo.RunFrames());
  demo.Scope.Spawn(demo.Fireballs());
  demo.Scope.Spawn(demo.Enrage());
  demo.Scope.Spawn(demo.Stun());
  demo.Scope.Spawn(demo.End());

  Rooftree::Asio::IoContext context(1);
  Rooftree::Server::ClockPump pump(context, demo.World, [&](Milliseconds diff) {
    demo.World.Update(diff);
    if (demo.Done)
      pump.Stop();
  });
  pump.Start();
  context.run();

  RT_LOG_INFO(
      "demo.clock", "{} updates for {} frames in 2 s", pump.GetUpdateCount(),
      demo.Frames.TakeStats().Ticks);
  // Before the clocks they wait on
  demo.Scope.DestroyAll();
  return 0;
}
