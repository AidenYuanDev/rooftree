/*
 * This file is part of Rooftree, under the GNU GPL, version 3 or later: see COPYING.
 *
 * GameClock (coroutines waiting for game time, resumed by Update) and Signal (waiting for a value
 * someone sets, with a time limit on the clock).
 */

#include "CoroutineScope.h"
#include "GameClock.h"
#include "Signal.h"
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
