/*
 * This file is part of Rooftree, under the GNU GPL, version 3 or later: see COPYING.
 *
 * GameClock (coroutines waiting for game time, resumed by Update), the clocks under it (paused,
 * delayed, resumed in one order with the root's), Ticker (work at a fixed tick on a clock) and
 * Signal (waiting for a value someone sets, with a time limit on the clock) and Pulse (waiting for
 * the next time something happens: the next frame).
 */

#include "CoroutineScope.h"
#include "GameClock.h"
#include "GameSignal.h"
#include "Pulse.h"
#include "Ticker.h"
#include "rooftree_catch2.h"

#include <algorithm>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

using namespace std::chrono_literals;

namespace {
// Sets *Flag when destroyed: tells whether a coroutine's frame went
struct SetOnDestroy {
  explicit SetOnDestroy(bool& flag) : Flag(&flag) {}
  SetOnDestroy(SetOnDestroy&& other) noexcept : Flag(std::exchange(other.Flag, nullptr)) {}
  SetOnDestroy& operator=(SetOnDestroy&&) = delete;
  ~SetOnDestroy() {
    if (Flag)
      *Flag = true;
  }

  bool* Flag;
};

// What the coroutines did, with the clock's time: "name@ms"
using Log = std::vector<std::string>;

std::string At(std::string const& name, Rooftree::GameClock const& clock) {
  return name + "@" + std::to_string(clock.Now().count());
}

Rooftree::Task<void> WaitOnce(
    Rooftree::GameClock& clock,
    Milliseconds delay,
    Log& log,
    std::string name) {
  co_await clock.Wait(delay);
  log.push_back(At(name, clock));
}

Rooftree::Task<void> WaitOnceHolding(
    Rooftree::GameClock& clock,
    Milliseconds delay,
    Log& log,
    std::string name,
    SetOnDestroy /*holds*/) {
  co_await clock.Wait(delay);
  log.push_back(At(name, clock));
}

Rooftree::Task<void> WaitRepeatedly(
    Rooftree::GameClock& clock,
    Milliseconds delay,
    int times,
    Log& log,
    std::string name) {
  for (int i = 0; i < times; ++i) {
    co_await clock.Wait(delay);
    log.push_back(At(name, clock));
  }
}

template <typename T>
Rooftree::Task<void> AwaitSignal(Rooftree::Signal<T>& signal, Log& log, std::string name) {
  T value = co_await signal.Wait();
  log.push_back(name + ":" + std::to_string(value));
}

Rooftree::Task<void> AwaitWithin(
    Rooftree::Signal<int>& signal,
    Rooftree::GameClock& clock,
    Milliseconds timeout,
    Log& log,
    std::string name,
    SetOnDestroy /*holds*/) {
  std::optional<int> value = co_await signal.WaitFor(clock, timeout);
  log.push_back(At(name + ":" + (value ? std::to_string(*value) : "timeout"), clock));
}

// Logs name@<the root's time>: where in the world's one order the wait went on
Rooftree::Task<void> WaitOn(
    Rooftree::GameClock& clock,
    Rooftree::GameClock const& root,
    Milliseconds delay,
    Log& log,
    std::string name) {
  co_await clock.Wait(delay);
  log.push_back(At(name, root));
}

Rooftree::Task<void> WaitOnRepeatedly(
    Rooftree::GameClock& clock,
    Rooftree::GameClock const& root,
    Milliseconds delay,
    int times,
    Log& log,
    std::string name) {
  for (int i = 0; i < times; ++i) {
    co_await clock.Wait(delay);
    log.push_back(At(name, root));
  }
}

Rooftree::Task<void> Ticks(
    Rooftree::Ticker& ticker,
    Rooftree::GameClock const& root,
    int times,
    Log& log,
    std::string name) {
  for (int i = 0; i < times; ++i) {
    co_await ticker.Next();
    log.push_back(At(name, root));
  }
}

Rooftree::Task<void> AwaitPulses(Rooftree::Pulse& pulse, int times, Log& log, std::string name) {
  for (int i = 0; i < times; ++i) {
    co_await pulse.Wait();
    log.push_back(name + std::to_string(i));
  }
}

Rooftree::Task<void> AwaitPulseHolding(
    Rooftree::Pulse& pulse,
    Log& log,
    std::string name,
    SetOnDestroy /*holds*/) {
  co_await pulse.Wait();
  log.push_back(name);
}
}  // namespace

TEST_CASE("GameClock resumes a wait in the update that reaches it, not before", "[GameClock]") {
  // Arrange
  Rooftree::GameClock clock;
  Rooftree::CoroutineScope scope(nullptr);
  Log log;
  scope.Spawn(WaitOnce(clock, 100ms, log, "a"));
  REQUIRE(clock.Size() == 1);

  // Act
  clock.Update(99ms);
  Log afterNinetyNine = log;
  clock.Update(1ms);

  // Assert
  CHECK(afterNinetyNine.empty());
  CHECK(log == Log{"a@100"});
  CHECK(clock.Empty());
  CHECK(scope.Empty());
  CHECK(clock.Now() == 100ms);
}

TEST_CASE(
    "GameClock resumes in the order due, the same time in the order of waiting",
    "[GameClock]") {
  // Arrange
  Rooftree::GameClock clock;
  Rooftree::CoroutineScope scope(nullptr);
  Log log;
  scope.Spawn(WaitOnce(clock, 300ms, log, "a"));
  scope.Spawn(WaitOnce(clock, 100ms, log, "b"));
  scope.Spawn(WaitOnce(clock, 100ms, log, "c"));
  scope.Spawn(WaitOnce(clock, 200ms, log, "d"));

  // Act: one update past all of them
  clock.Update(1s);

  // Assert: each at its own time
  CHECK(log == Log{"b@100", "c@100", "d@200", "a@300"});
  CHECK(clock.Now() == 1000ms);
}

TEST_CASE(
    "GameClock resumes many waiting for the same time in the order they started",
    "[GameClock]") {
  // Arrange: 64 waits over two times, interleaved, so the heap holds many equal keys
  Rooftree::GameClock clock;
  Rooftree::CoroutineScope scope(nullptr);
  Log log;
  Log early;
  Log late;
  for (int i = 0; i < 64; ++i) {
    Milliseconds due = i % 2 == 0 ? 100ms : 200ms;
    std::string name = std::to_string(i);
    scope.Spawn(WaitOnce(clock, due, log, name));
    (i % 2 == 0 ? early : late).push_back(name + "@" + std::to_string(due.count()));
  }

  // Act
  clock.Update(1s);

  // Assert
  Log expected = early;
  expected.insert(expected.end(), late.begin(), late.end());
  CHECK(log == expected);
}

TEST_CASE("GameClock catches up a loop of waits in order, without drift", "[GameClock]") {
  // Arrange
  Rooftree::GameClock clock;
  Rooftree::CoroutineScope scope(nullptr);
  Log log;
  scope.Spawn(WaitRepeatedly(clock, 100ms, 5, log, "loop"));

  // Act: a long update, then one that ends between two waits
  clock.Update(350ms);
  Log afterFirst = log;
  clock.Update(250ms);

  // Assert: every wait counts from when the last one was due, not from the update's end
  CHECK(afterFirst == Log{"loop@100", "loop@200", "loop@300"});
  CHECK(log == Log{"loop@100", "loop@200", "loop@300", "loop@400", "loop@500"});
  CHECK(scope.Empty());
}

TEST_CASE("GameClock: a wait of 0 inside an update goes on in the next one", "[GameClock]") {
  // Arrange: a coroutine that waits 0 in a loop, started outside an update
  Rooftree::GameClock clock;
  Rooftree::CoroutineScope scope(nullptr);
  Log log;
  scope.Spawn(WaitRepeatedly(clock, 0ms, 3, log, "zero"));

  // Act and assert: once per update, the update doesn't spin on it
  clock.Update(10ms);
  CHECK(log == Log{"zero@0"});
  clock.Update(10ms);
  CHECK(log == Log{"zero@0", "zero@10"});
  clock.Update(10ms);
  CHECK(log == Log{"zero@0", "zero@10", "zero@20"});
  CHECK(scope.Empty());
  CHECK(clock.Empty());
}

TEST_CASE("GameClock lets go of a coroutine destroyed while it waits", "[GameClock]") {
  // Arrange
  Rooftree::GameClock clock;
  Rooftree::CoroutineScope kept(nullptr);
  auto destroyed = std::make_unique<Rooftree::CoroutineScope>(nullptr);
  Log log;
  bool gone = false;
  destroyed->Spawn(WaitOnceHolding(clock, 100ms, log, "destroyed", SetOnDestroy(gone)));
  kept.Spawn(WaitOnce(clock, 100ms, log, "kept"));
  REQUIRE(clock.Size() == 2);

  // Act
  destroyed.reset();
  std::size_t sizeAfterDestroy = clock.Size();
  clock.Update(100ms);

  // Assert
  CHECK(gone);
  CHECK(sizeAfterDestroy == 1);
  CHECK(log == Log{"kept@100"});
}

namespace {
Rooftree::Task<void> WaitThenDestroy(
    Rooftree::GameClock& clock,
    Milliseconds delay,
    std::unique_ptr<Rooftree::CoroutineScope>& victim,
    Log& log) {
  co_await clock.Wait(delay);
  log.push_back(At("killer", clock));
  victim.reset();
}
}  // namespace

TEST_CASE(
    "GameClock: a coroutine destroyed by one resumed before it in the same update stays out",
    "[GameClock]") {
  // Arrange: the victim is due at the same time, after the killer
  Rooftree::GameClock clock;
  Rooftree::CoroutineScope scope(nullptr);
  auto victim = std::make_unique<Rooftree::CoroutineScope>(nullptr);
  Log log;
  bool gone = false;
  scope.Spawn(WaitThenDestroy(clock, 100ms, victim, log));
  victim->Spawn(WaitOnceHolding(clock, 100ms, log, "victim", SetOnDestroy(gone)));

  // Act
  clock.Update(100ms);

  // Assert
  CHECK(gone);
  CHECK(log == Log{"killer@100"});
  CHECK(clock.Empty());
}

TEST_CASE(
    "GameClock keeps the order with many waiters, some taken out of the middle",
    "[GameClock]") {
  // Arrange: 1000 waits at scattered times, every third one in a scope destroyed before the update
  Rooftree::GameClock clock;
  Rooftree::CoroutineScope kept(nullptr);
  Rooftree::CoroutineScope dropped(nullptr);
  Log log;
  std::vector<int> expected;
  for (int i = 0; i < 1000; ++i) {
    int due = i * 7919 % 1000;  // every time 0..999 once, out of order
    Rooftree::CoroutineScope& scope = i % 3 == 0 ? dropped : kept;
    scope.Spawn(WaitOnce(clock, Milliseconds(due), log, std::to_string(due)));
    if (i % 3 != 0)
      expected.push_back(due);
  }
  std::sort(expected.begin(), expected.end());

  // Act
  dropped.DestroyAll();
  clock.Update(1s);

  // Assert: what is left, in the order due
  Log expectedLog;
  for (int due : expected)
    expectedLog.push_back(std::to_string(due) + "@" + std::to_string(due));
  CHECK(log == expectedLog);
  CHECK(clock.Empty());
}

TEST_CASE(
    "A coroutine outlives a destroyed clock suspended, its scope destroys it",
    "[GameClock]") {
  // Arrange
  Rooftree::CoroutineScope scope(nullptr);
  Log log;
  bool gone = false;
  auto clock = std::make_unique<Rooftree::GameClock>();
  scope.Spawn(WaitOnceHolding(*clock, 100ms, log, "waiting", SetOnDestroy(gone)));

  // Act
  clock.reset();
  bool goneWithClock = gone;
  scope.DestroyAll();

  // Assert
  CHECK_FALSE(goneWithClock);
  CHECK(gone);
  CHECK(log.empty());
}

namespace {
Rooftree::Task<void> WaitThenThrow(Rooftree::GameClock& clock, Milliseconds delay) {
  co_await clock.Wait(delay);
  throw std::runtime_error("boss script broke");
}
}  // namespace

TEST_CASE(
    "GameClock: what a resumed coroutine throws goes to its scope, the update goes on",
    "[GameClock]") {
  // Arrange
  Rooftree::GameClock clock;
  std::vector<std::string> errors;
  Rooftree::CoroutineScope scope([&errors](std::exception_ptr error) {
    try {
      std::rethrow_exception(error);
    } catch (std::exception const& e) {
      errors.push_back(e.what());
    }
  });
  Log log;
  scope.Spawn(WaitThenThrow(clock, 100ms));
  scope.Spawn(WaitOnce(clock, 200ms, log, "after"));

  // Act
  clock.Update(300ms);

  // Assert
  CHECK(errors == std::vector<std::string>{"boss script broke"});
  CHECK(log == Log{"after@200"});
  CHECK(scope.Empty());
}

TEST_CASE("Signal resumes those waiting when set, in order, with the value", "[Signal]") {
  // Arrange
  Rooftree::Signal<int> signal;
  Rooftree::CoroutineScope scope(nullptr);
  Log log;
  scope.Spawn(AwaitSignal(signal, log, "first"));
  scope.Spawn(AwaitSignal(signal, log, "second"));
  REQUIRE(log.empty());

  // Act
  signal.Set(7);

  // Assert: before Set returned
  CHECK(log == Log{"first:7", "second:7"});
  CHECK(scope.Empty());
}

TEST_CASE("Signal: a wait after Set goes on at once, after Reset it waits again", "[Signal]") {
  // Arrange
  Rooftree::Signal<int> signal;
  Rooftree::CoroutineScope scope(nullptr);
  Log log;
  signal.Set(1);

  // Act
  scope.Spawn(AwaitSignal(signal, log, "set"));
  signal.Reset();
  scope.Spawn(AwaitSignal(signal, log, "reset"));
  Log beforeSecondSet = log;
  signal.Set(2);

  // Assert
  CHECK(beforeSecondSet == Log{"set:1"});
  CHECK(log == Log{"set:1", "reset:2"});
}

namespace {
// Takes every value set, resetting the signal for the next one
Rooftree::Task<void> AwaitEach(Rooftree::Signal<int>& signal, int count, Log& log) {
  for (int i = 0; i < count; ++i) {
    int value = co_await signal.Wait();
    log.push_back(std::to_string(value));
    signal.Reset();
  }
}

Rooftree::Task<void> AwaitUnit(Rooftree::Signal<>& signal, Log& log) {
  co_await signal.Wait();
  log.push_back("set");
}
}  // namespace

TEST_CASE("Signal: one that resets and waits again from Set waits for the next Set", "[Signal]") {
  // Arrange
  Rooftree::Signal<int> signal;
  Rooftree::CoroutineScope scope(nullptr);
  Log log;
  scope.Spawn(AwaitEach(signal, 3, log));

  // Act
  signal.Set(1);
  Log afterFirst = log;
  signal.Set(2);
  signal.Set(3);

  // Assert
  CHECK(afterFirst == Log{"1"});
  CHECK(log == Log{"1", "2", "3"});
  CHECK(scope.Empty());
}

TEST_CASE("Signal<> carries no value", "[Signal]") {
  // Arrange
  Rooftree::Signal<> signal;
  Rooftree::CoroutineScope scope(nullptr);
  Log log;
  scope.Spawn(AwaitUnit(signal, log));

  // Act
  signal.Set();

  // Assert
  CHECK(log == Log{"set"});
}

TEST_CASE("Signal::WaitFor gets the value in time and leaves the clock", "[Signal]") {
  // Arrange
  Rooftree::GameClock clock;
  Rooftree::Signal<int> signal;
  Rooftree::CoroutineScope scope(nullptr);
  Log log;
  bool gone = false;
  scope.Spawn(AwaitWithin(signal, clock, 30s, log, "answer", SetOnDestroy(gone)));
  REQUIRE(clock.Size() == 1);

  // Act
  clock.Update(10s);
  signal.Set(5);
  clock.Update(1min);

  // Assert
  CHECK(log == Log{"answer:5@10000"});
  CHECK(clock.Empty());
  CHECK(gone);
}

TEST_CASE(
    "Signal::WaitFor runs out inside the update with nothing and leaves the signal",
    "[Signal]") {
  // Arrange
  Rooftree::GameClock clock;
  Rooftree::Signal<int> signal;
  Rooftree::CoroutineScope scope(nullptr);
  Log log;
  bool gone = false;
  scope.Spawn(AwaitWithin(signal, clock, 30s, log, "answer", SetOnDestroy(gone)));

  // Act
  clock.Update(29s);
  Log beforeTimeout = log;
  clock.Update(5s);
  signal.Set(5);

  // Assert: at the time limit, not at the update's end; the later Set finds nobody
  CHECK(beforeTimeout.empty());
  CHECK(log == Log{"answer:timeout@30000"});
  CHECK(gone);
}

TEST_CASE("Signal::WaitFor of a value set already goes on at once", "[Signal]") {
  // Arrange
  Rooftree::GameClock clock;
  Rooftree::Signal<int> signal;
  Rooftree::CoroutineScope scope(nullptr);
  Log log;
  bool gone = false;
  signal.Set(3);

  // Act
  scope.Spawn(AwaitWithin(signal, clock, 30s, log, "answer", SetOnDestroy(gone)));

  // Assert
  CHECK(log == Log{"answer:3@0"});
  CHECK(clock.Empty());
}

namespace {
Milliseconds ThenWait(std::optional<int> const& /*answer*/) {
  return 1min;
}

// The WaitFor's awaiter lives until the end of the whole expression, through the outer wait
Rooftree::Task<void> AwaitWithinThenWait(
    Rooftree::Signal<int>& signal,
    Rooftree::GameClock& clock,
    Log& log) {
  co_await clock.Wait(ThenWait(co_await signal.WaitFor(clock, 30s)));
  log.push_back(At("done", clock));
}
}  // namespace

TEST_CASE(
    "Signal::WaitFor answered in time doesn't time out later, also while its awaiter lives on",
    "[Signal]") {
  // Arrange
  Rooftree::GameClock clock;
  Rooftree::Signal<int> signal;
  Rooftree::CoroutineScope scope(nullptr);
  Log log;
  scope.Spawn(AwaitWithinThenWait(signal, clock, log));

  // Act: answered at 10 s, then the outer wait of a minute; the 30 s limit passes meanwhile
  clock.Update(10s);
  signal.Set(5);
  std::size_t waitingAfterAnswer = clock.Size();
  clock.Update(25s);
  Log afterLimit = log;
  clock.Update(1min);

  // Assert: only the outer wait is on the clock, it ends at 10 s + 1 min
  CHECK(waitingAfterAnswer == 1);
  CHECK(afterLimit.empty());
  CHECK(log == Log{"done@70000"});
  CHECK(scope.Empty());
}

TEST_CASE("Signal::WaitFor: a coroutine destroyed while it waits leaves both", "[Signal]") {
  // Arrange
  Rooftree::GameClock clock;
  Rooftree::Signal<int> signal;
  auto scope = std::make_unique<Rooftree::CoroutineScope>(nullptr);
  Log log;
  bool gone = false;
  scope->Spawn(AwaitWithin(signal, clock, 30s, log, "answer", SetOnDestroy(gone)));

  // Act
  scope.reset();
  std::size_t clockSize = clock.Size();
  signal.Set(5);
  clock.Update(1min);

  // Assert
  CHECK(gone);
  CHECK(clockSize == 0);
  CHECK(log.empty());
}

TEST_CASE(
    "Signal destroyed: those waiting stay suspended, off the clock too, their scope destroys them",
    "[Signal]") {
  // Arrange
  Rooftree::GameClock clock;
  Rooftree::CoroutineScope scope(nullptr);
  Log log;
  bool timedGone = false;
  auto signal = std::make_unique<Rooftree::Signal<int>>();
  scope.Spawn(AwaitSignal(*signal, log, "plain"));
  scope.Spawn(AwaitWithin(*signal, clock, 30s, log, "timed", SetOnDestroy(timedGone)));

  // Act
  signal.reset();
  std::size_t clockSize = clock.Size();
  clock.Update(1min);
  bool goneBeforeScope = timedGone;
  scope.DestroyAll();

  // Assert
  CHECK(clockSize == 0);
  CHECK(log.empty());
  CHECK_FALSE(goneBeforeScope);
  CHECK(timedGone);
}

TEST_CASE(
    "A child clock's waits go on in the root's update, in one order with the root's own",
    "[GameClock]") {
  // Arrange
  Rooftree::GameClock root;
  Rooftree::GameClock boss(root);
  Rooftree::CoroutineScope scope(nullptr);
  Log log;
  scope.Spawn(WaitOn(root, root, 100ms, log, "a"));
  scope.Spawn(WaitOn(boss, root, 100ms, log, "b"));
  scope.Spawn(WaitOn(root, root, 150ms, log, "c"));
  scope.Spawn(WaitOn(boss, root, 50ms, log, "d"));
  scope.Spawn(WaitOn(boss, root, 100ms, log, "e"));

  // Act: one update past all of them
  root.Update(1s);

  // Assert: by time, the same time in the order of waiting, whatever the clock
  CHECK(log == Log{"d@50", "a@100", "b@100", "e@100", "c@150"});
  CHECK(root.Empty());
  CHECK(boss.Empty());
  CHECK(boss.Now() == 1s);
}

TEST_CASE("A paused clock stands still: its waits come later by the time it stood", "[GameClock]") {
  // Arrange
  Rooftree::GameClock root;
  Rooftree::GameClock boss(root);
  Rooftree::CoroutineScope scope(nullptr);
  Log log;
  scope.Spawn(WaitOn(boss, root, 300ms, log, "spell"));
  root.Update(100ms);

  // Act
  boss.Pause();
  root.Update(200ms);
  Log whilePaused = log;
  Milliseconds bossWhilePaused = boss.Now();
  boss.Resume();
  root.Update(199ms);
  Log justBefore = log;
  root.Update(1ms);

  // Assert: 300 of its own, at 500 of the world's
  CHECK(whilePaused.empty());
  CHECK(bossWhilePaused == 100ms);
  CHECK(justBefore.empty());
  CHECK(log == Log{"spell@500"});
  CHECK(boss.Now() == 300ms);
  CHECK(root.Empty());
}

TEST_CASE("Pauses are counted: two pauses need two resumes", "[GameClock]") {
  // Arrange
  Rooftree::GameClock root;
  Rooftree::GameClock boss(root);
  Rooftree::CoroutineScope scope(nullptr);
  Log log;
  scope.Spawn(WaitOn(boss, root, 100ms, log, "spell"));

  // Act
  boss.Pause();
  boss.Pause();
  boss.Resume();
  root.Update(1s);
  Log afterOneResume = log;
  boss.Resume();
  root.Update(100ms);

  // Assert
  CHECK(afterOneResume.empty());
  CHECK(log == Log{"spell@1100"});
}

TEST_CASE(
    "Delay stuns a boss from a world coroutine: every wait later by it, still as far apart",
    "[GameClock]") {
  // Arrange: casts at 3 s and 8 s of its own; a stun of 2 s at 1 s, while one wait runs
  Rooftree::GameClock root;
  Rooftree::GameClock boss(root);
  Rooftree::CoroutineScope scope(nullptr);
  Log log;
  auto script = [](Rooftree::GameClock& boss, Rooftree::GameClock& root,
                   Log& log) -> Rooftree::Task<void> {
    co_await boss.Wait(3s);
    log.push_back(At("fireball", root));
    co_await boss.Wait(5s);
    log.push_back(At("summon", root));
  };
  auto stun = [](Rooftree::GameClock& boss, Rooftree::GameClock& root) -> Rooftree::Task<void> {
    co_await root.Wait(1s);
    boss.Delay(2s);
  };
  scope.Spawn(script(boss, root, log));
  scope.Spawn(stun(boss, root));

  // Act: one update for all of it
  root.Update(1min);

  // Assert
  CHECK(log == Log{"fireball@5000", "summon@10000"});
  CHECK(root.Empty());
}

TEST_CASE("Delays add up, also one given while another runs", "[GameClock]") {
  // Arrange
  Rooftree::GameClock root;
  Rooftree::GameClock boss(root);
  Rooftree::CoroutineScope scope(nullptr);
  Log log;
  scope.Spawn(WaitOn(boss, root, 1s, log, "spell"));

  // Act: 1 s and 1 s at once, then 1 s more halfway through
  boss.Delay(1s);
  boss.Delay(1s);
  root.Update(1s);
  boss.Delay(1s);
  root.Update(1min);

  // Assert: 3 s of standing still before its 1 s
  CHECK(log == Log{"spell@4000"});
  CHECK_FALSE(boss.IsPaused());
}

TEST_CASE("A long update catches up every clock of the tree in one order", "[GameClock]") {
  // Arrange
  Rooftree::GameClock root;
  Rooftree::GameClock boss(root);
  Rooftree::GameClock add(boss);
  Rooftree::CoroutineScope scope(nullptr);
  Log log;
  scope.Spawn(WaitOnRepeatedly(root, root, 100ms, 6, log, "world"));
  scope.Spawn(WaitOnRepeatedly(boss, root, 150ms, 4, log, "boss"));
  scope.Spawn(WaitOnRepeatedly(add, root, 250ms, 2, log, "add"));

  // Act
  root.Update(600ms);

  // Assert: by time; at the same time the one that started waiting first (boss's wait for 300
  // began at 150, the world's at 200)
  CHECK(
      log == Log{"world@100",
                 "boss@150",
                 "world@200",
                 "add@250",
                 "boss@300",
                 "world@300",
                 "world@400",
                 "boss@450",
                 "add@500",
                 "world@500",
                 "boss@600",
                 "world@600"});
  CHECK(root.Empty());
}

TEST_CASE("Pausing a clock stops the clocks under it too", "[GameClock]") {
  // Arrange
  Rooftree::GameClock root;
  Rooftree::GameClock boss(root);
  Rooftree::GameClock spells(boss);
  Rooftree::CoroutineScope scope(nullptr);
  Log log;
  scope.Spawn(WaitOn(spells, root, 200ms, log, "spell"));
  root.Update(100ms);

  // Act
  boss.Pause();
  root.Update(500ms);
  Log whilePaused = log;
  Milliseconds spellsWhilePaused = spells.Now();
  boss.Resume();
  root.Update(1s);

  // Assert
  CHECK(whilePaused.empty());
  CHECK(spellsWhilePaused == 100ms);
  CHECK(log == Log{"spell@700"});
}

TEST_CASE(
    "A wait of 0 on a child inside an update goes on in the next update, not in a loop",
    "[GameClock]") {
  // Arrange
  Rooftree::GameClock root;
  Rooftree::GameClock boss(root);
  Rooftree::CoroutineScope scope(nullptr);
  Log log;
  auto spin = [](Rooftree::GameClock& boss, Rooftree::GameClock& root,
                 Log& log) -> Rooftree::Task<void> {
    co_await boss.Wait(10ms);
    for (int i = 0; i < 3; ++i) {
      log.push_back(At("spin", root));
      co_await boss.Wait(0ms);
    }
  };
  scope.Spawn(spin(boss, root, log));

  // Act
  root.Update(50ms);
  Log first = log;
  root.Update(50ms);
  Log second = log;
  root.Update(50ms);

  // Assert: one turn per update, at the start of the next one
  CHECK(first == Log{"spin@10"});
  CHECK(second == Log{"spin@10", "spin@50"});
  CHECK(log == Log{"spin@10", "spin@50", "spin@100"});
}

TEST_CASE(
    "Destroying a child's first waiter lets the next one wait in the root, at its own time",
    "[GameClock]") {
  // Arrange
  Rooftree::GameClock root;
  Rooftree::GameClock boss(root);
  Rooftree::CoroutineScope first(nullptr);
  Rooftree::CoroutineScope second(nullptr);
  Log log;
  first.Spawn(WaitOn(boss, root, 100ms, log, "a"));
  second.Spawn(WaitOn(boss, root, 200ms, log, "b"));
  std::size_t rootBefore = root.Size();

  // Act
  first.DestroyAll();
  std::size_t rootAfter = root.Size();
  root.Update(150ms);
  Log at150 = log;
  root.Update(50ms);

  // Assert: the child is one waiter in the root, whatever it holds
  CHECK(rootBefore == 1);
  CHECK(rootAfter == 1);
  CHECK(at150.empty());
  CHECK(log == Log{"b@200"});
  CHECK(root.Empty());
}

TEST_CASE("A child clock destroyed leaves nothing of it in the root", "[GameClock]") {
  // Arrange
  Rooftree::GameClock root;
  auto boss = std::make_unique<Rooftree::GameClock>(root);
  Rooftree::CoroutineScope scope(nullptr);
  Log log;
  bool gone = false;
  scope.Spawn(WaitOnceHolding(*boss, 100ms, log, "a", SetOnDestroy(gone)));
  boss->Delay(1s);

  // Act
  boss.reset();
  std::size_t rootSize = root.Size();
  root.Update(1min);
  scope.DestroyAll();

  // Assert
  CHECK(rootSize == 0);
  CHECK(log.empty());
  CHECK(gone);
}

TEST_CASE("Signal::WaitFor on a paused clock: the timeout stands still too", "[Signal]") {
  // Arrange
  Rooftree::GameClock root;
  Rooftree::GameClock npc(root);
  Rooftree::CoroutineScope scope(nullptr);
  Rooftree::Signal<int> answer;
  Log log;
  bool gone = false;
  scope.Spawn(AwaitWithin(answer, npc, 30s, log, "answer", SetOnDestroy(gone)));

  // Act: 10 s paused in the middle
  root.Update(10s);
  npc.Pause();
  root.Update(10s);
  npc.Resume();
  root.Update(1min);

  // Assert: timed out at 30 s of its own
  CHECK(log == Log{"answer:timeout@30000"});
  CHECK(gone);
}

TEST_CASE("Ticker ticks at its interval, catching up a few at most in one update", "[Ticker]") {
  // Arrange
  Rooftree::GameClock clock;
  Rooftree::Ticker ticker(clock, 50ms, 3);
  Rooftree::CoroutineScope scope(nullptr);
  Log log;
  scope.Spawn(Ticks(ticker, clock, 100, log, "tick"));

  // Act
  for (int i = 0; i < 5; ++i)
    clock.Update(20ms);
  Log shortUpdates = log;
  log.clear();
  clock.Update(500ms);
  Log longUpdate = log;
  Rooftree::Ticker::Stats stats = ticker.TakeStats();
  log.clear();
  clock.Update(20ms);
  Log afterIt = log;
  clock.Update(30ms);

  // Assert: 3 of the 10 ticks the long update covers, the 7 others dropped and not run later; the
  // beat kept
  CHECK(shortUpdates == Log{"tick@50", "tick@100"});
  CHECK(longUpdate == Log{"tick@150", "tick@200", "tick@250"});
  CHECK(stats.Ticks == 5);
  CHECK(stats.Dropped == 7);
  CHECK(afterIt.empty());
  CHECK(log == Log{"tick@650"});
}

TEST_CASE("Ticker with no interval doesn't tick until it gets one", "[Ticker]") {
  // Arrange
  Rooftree::GameClock clock;
  Rooftree::Ticker ticker(clock, 0ms);
  Rooftree::CoroutineScope scope(nullptr);
  Log log;
  scope.Spawn(Ticks(ticker, clock, 2, log, "tick"));

  // Act
  clock.Update(1s);
  Log stopped = log;
  ticker.SetInterval(100ms);
  clock.Update(1s);

  // Assert: from when it got one
  CHECK(stopped.empty());
  CHECK(log == Log{"tick@1100", "tick@1200"});
}

TEST_CASE("Tickers at different rates tick in the order of their time", "[Ticker]") {
  // Arrange
  Rooftree::GameClock clock;
  Rooftree::Ticker frames(clock, 50ms, 10);
  Rooftree::Ticker ai(clock, 120ms, 10);
  Rooftree::CoroutineScope scope(nullptr);
  Log log;
  scope.Spawn(Ticks(frames, clock, 4, log, "frame"));
  scope.Spawn(Ticks(ai, clock, 2, log, "ai"));

  // Act
  clock.Update(240ms);

  // Assert
  CHECK(log == Log{"frame@50", "frame@100", "ai@120", "frame@150", "frame@200", "ai@240"});
}

TEST_CASE("A ticker on a paused clock doesn't tick", "[Ticker]") {
  // Arrange
  Rooftree::GameClock root;
  Rooftree::GameClock boss(root);
  Rooftree::Ticker thinking(boss, 200ms, 10);
  Rooftree::CoroutineScope scope(nullptr);
  Log log;
  scope.Spawn(Ticks(thinking, root, 3, log, "think"));

  // Act
  root.Update(300ms);
  boss.Pause();
  root.Update(1s);
  boss.Resume();
  root.Update(300ms);

  // Assert
  CHECK(log == Log{"think@200", "think@1400", "think@1600"});
}

TEST_CASE(
    "Destroying the coroutine that waits for a tick takes the ticker off the clock",
    "[Ticker]") {
  // Arrange
  Rooftree::GameClock clock;
  Rooftree::Ticker ticker(clock, 50ms);
  Rooftree::CoroutineScope scope(nullptr);
  Log log;
  scope.Spawn(Ticks(ticker, clock, 10, log, "tick"));
  std::size_t waiting = clock.Size();

  // Act
  scope.DestroyAll();
  std::size_t afterDestroy = clock.Size();
  clock.Update(1s);

  // Assert
  CHECK(waiting == 1);
  CHECK(afterDestroy == 0);
  CHECK(log.empty());
}

TEST_CASE("Pulse resumes those waiting in order, and nothing stays set", "[Pulse]") {
  // Arrange
  Rooftree::Pulse pulse;
  Rooftree::CoroutineScope scope(nullptr);
  Log log;
  scope.Spawn(AwaitPulses(pulse, 1, log, "a"));
  scope.Spawn(AwaitPulses(pulse, 1, log, "b"));

  // Act
  std::size_t first = pulse.Fire();
  scope.Spawn(AwaitPulses(pulse, 1, log, "c"));
  Log afterFirst = log;
  std::size_t second = pulse.Fire();

  // Assert: c, waiting after the first Fire, waits for the second
  CHECK(first == 2);
  CHECK(afterFirst == Log{"a0", "b0"});
  CHECK(second == 1);
  CHECK(log == Log{"a0", "b0", "c0"});
  CHECK(pulse.Empty());
  CHECK(scope.Empty());
}

TEST_CASE("A loop waiting for a Pulse runs once a Fire", "[Pulse]") {
  // Arrange
  Rooftree::Pulse pulse;
  Rooftree::CoroutineScope scope(nullptr);
  Log log;
  scope.Spawn(AwaitPulses(pulse, 5, log, "loop"));

  // Act
  pulse.Fire();
  Log afterOne = log;
  pulse.Fire();

  // Assert
  CHECK(afterOne == Log{"loop0"});
  CHECK(log == Log{"loop0", "loop1"});
  CHECK_FALSE(pulse.Empty());
}

TEST_CASE(
    "Destroying a coroutine waiting for a Pulse takes it out, also during a Fire",
    "[Pulse]") {
  // Arrange: the first one resumed destroys the third, still to be resumed
  Rooftree::Pulse pulse;
  Rooftree::CoroutineScope scope(nullptr);
  auto victims = std::make_unique<Rooftree::CoroutineScope>(nullptr);
  Log log;
  bool gone = false;
  auto destroyer = [](Rooftree::Pulse& pulse, std::unique_ptr<Rooftree::CoroutineScope>& victims,
                      Log& log) -> Rooftree::Task<void> {
    co_await pulse.Wait();
    log.push_back("destroyer");
    victims.reset();
  };
  scope.Spawn(destroyer(pulse, victims, log));
  scope.Spawn(AwaitPulses(pulse, 1, log, "b"));
  victims->Spawn(AwaitPulseHolding(pulse, log, "victim", SetOnDestroy(gone)));

  // Act
  std::size_t resumed = pulse.Fire();

  // Assert
  CHECK(log == Log{"destroyer", "b0"});
  CHECK(resumed == 2);
  CHECK(gone);
  CHECK(pulse.Empty());
}

TEST_CASE("Pulse destroyed: those waiting stay suspended, their scope destroys them", "[Pulse]") {
  // Arrange
  auto pulse = std::make_unique<Rooftree::Pulse>();
  Rooftree::CoroutineScope scope(nullptr);
  Log log;
  bool gone = false;
  scope.Spawn(AwaitPulseHolding(*pulse, log, "a", SetOnDestroy(gone)));

  // Act
  pulse.reset();
  bool goneBeforeScope = gone;
  scope.DestroyAll();

  // Assert
  CHECK(log.empty());
  CHECK_FALSE(goneBeforeScope);
  CHECK(gone);
}

TEST_CASE(
    "The next frame: a Pulse fired as each tick starts, not the clock's next update",
    "[Pulse]") {
  // Arrange: frames every 50 ms on a clock updated every 2 ms
  Rooftree::GameClock clock;
  Rooftree::Ticker frames(clock, 50ms);
  Rooftree::Pulse frameStart;
  Rooftree::CoroutineScope scope(nullptr);
  Log log;
  auto frameLoop = [](Rooftree::Ticker& frames, Rooftree::Pulse& frameStart,
                      Rooftree::GameClock& clock, Log& log) -> Rooftree::Task<void> {
    for (;;) {
      co_await frames.Next();
      frameStart.Fire();
      log.push_back(At("frame", clock));
    }
  };
  auto nextFrames = [](Rooftree::Pulse& frameStart, Rooftree::GameClock& clock,
                       Log& log) -> Rooftree::Task<void> {
    co_await clock.Wait(10ms);
    log.push_back(At("start", clock));
    co_await clock.Wait(0ms);
    log.push_back(At("next update", clock));
    co_await frameStart.Wait();
    log.push_back(At("next frame", clock));
    co_await frameStart.Wait();
    log.push_back(At("frame after", clock));
  };
  scope.Spawn(frameLoop(frames, frameStart, clock, log));
  scope.Spawn(nextFrames(frameStart, clock, log));

  // Act
  for (int i = 0; i < 60; ++i)
    clock.Update(2ms);

  // Assert: a wait of 0 goes on as the next update starts (at the time the last one ended, 2 ms of
  // real time later), the next frame at 50; the frame's own work after what waited for it
  CHECK(
      log == Log{"start@10", "next update@10", "next frame@50", "frame@50", "frame after@100",
                 "frame@100"});
}

TEST_CASE("NextDue is the game time until the first waiter of the whole tree", "[GameClock]") {
  // Arrange: one at 300 on the root, one at 120 on a child paused at 0 for 100, a wait of 0
  Rooftree::GameClock root;
  Rooftree::GameClock boss(root);
  Rooftree::CoroutineScope scope(nullptr);
  Log log;
  std::optional<Milliseconds> idle = root.NextDue();
  scope.Spawn(WaitOnce(root, 300ms, log, "world"));
  boss.Delay(100ms);
  scope.Spawn(WaitOn(boss, root, 20ms, log, "boss"));

  // Act
  std::optional<Milliseconds> atStart = root.NextDue();
  root.Update(50ms);
  std::optional<Milliseconds> after50 = root.NextDue();
  root.Update(70ms);
  std::optional<Milliseconds> afterBoss = root.NextDue();
  root.Update(500ms);
  std::optional<Milliseconds> afterAll = root.NextDue();

  // Assert: the delay's end first (100), it lets the child's 20 count from there; then 120
  CHECK_FALSE(idle);
  CHECK(atStart == 100ms);
  CHECK(after50 == 50ms);
  CHECK(log == Log{"boss@120", "world@300"});
  CHECK(afterBoss == 180ms);
  CHECK_FALSE(afterAll);
}

TEST_CASE("NextDue is 0 for a wait of 0 started inside the last update", "[GameClock]") {
  // Arrange
  Rooftree::GameClock clock;
  Rooftree::CoroutineScope scope(nullptr);
  Log log;
  auto waitTwice = [](Rooftree::GameClock& clock, Log& log) -> Rooftree::Task<void> {
    co_await clock.Wait(10ms);
    co_await clock.Wait(0ms);
    log.push_back(At("again", clock));
  };
  scope.Spawn(waitTwice(clock, log));

  // Act
  clock.Update(10ms);
  std::optional<Milliseconds> next = clock.NextDue();

  // Assert
  CHECK(log.empty());
  CHECK(next == 0ms);
}

TEST_CASE("A paused child's waiters don't make NextDue", "[GameClock]") {
  // Arrange
  Rooftree::GameClock root;
  Rooftree::GameClock boss(root);
  Rooftree::CoroutineScope scope(nullptr);
  Log log;
  scope.Spawn(WaitOn(boss, root, 20ms, log, "boss"));

  // Act
  boss.Pause();
  std::optional<Milliseconds> paused = root.NextDue();
  root.Update(100ms);
  boss.Resume();
  std::optional<Milliseconds> resumed = root.NextDue();

  // Assert
  CHECK_FALSE(paused);
  CHECK(resumed == 20ms);
}
