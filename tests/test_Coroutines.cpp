/*
 * The coroutine pieces of src/common/sched without a session: FuturePoller (a coroutine waiting for
 * what another thread finishes, resumed by the polling thread) and CoroutineScope (what an object
 * spawned, destroyed with it).
 */

#include "CoroutineScope.h"
#include "FuturePoller.h"
#include "rooftree_catch2.h"

#include <future>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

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

// Appends what it got (or "threw: <what>") to log once its future is ready
Rooftree::Task<void> WaitFor(
    Rooftree::FuturePoller& poller,
    std::future<int> future,
    std::vector<std::string>& log,
    std::string name,
    SetOnDestroy /*holds*/) {
  try {
    int value = co_await poller.WhenReady(std::move(future));
    log.push_back(name + ":" + std::to_string(value));
  } catch (std::exception const& e) {
    log.push_back(name + ":threw " + e.what());
  }
}
}  // namespace

TEST_CASE("FuturePoller goes on only when polled, in the order of waiting", "[coroutine]") {
  // Arrange
  Rooftree::FuturePoller poller;
  Rooftree::CoroutineScope scope(nullptr);
  std::vector<std::string> log;
  bool firstGone = false;
  bool secondGone = false;
  std::promise<int> first;
  std::promise<int> second;
  scope.Spawn(WaitFor(poller, first.get_future(), log, "first", SetOnDestroy(firstGone)));
  scope.Spawn(WaitFor(poller, second.get_future(), log, "second", SetOnDestroy(secondGone)));
  CHECK(poller.Size() == 2);

  // Act: ready in the reverse order, nothing goes on before the poll
  second.set_value(2);
  first.set_value(1);
  CHECK(log.empty());
  poller.Poll();

  // Assert
  CHECK(log == std::vector<std::string>{"first:1", "second:2"});
  CHECK(poller.Empty());
  CHECK(firstGone);
  CHECK(secondGone);
  CHECK(scope.Empty());
}

TEST_CASE(
    "FuturePoller doesn't suspend for a ready future, hands over an exception",
    "[coroutine]") {
  Rooftree::FuturePoller poller;
  Rooftree::CoroutineScope scope(nullptr);
  std::vector<std::string> log;
  bool gone = false;

  SECTION("ready already: goes on right away, nothing to poll") {
    std::promise<int> ready;
    ready.set_value(7);
    scope.Spawn(WaitFor(poller, ready.get_future(), log, "ready", SetOnDestroy(gone)));
    CHECK(log == std::vector<std::string>{"ready:7"});
    CHECK(poller.Empty());
  }

  SECTION("an exception comes out of the co_await") {
    std::promise<int> failing;
    scope.Spawn(WaitFor(poller, failing.get_future(), log, "failing", SetOnDestroy(gone)));
    failing.set_exception(std::make_exception_ptr(std::runtime_error("no database")));
    poller.Poll();
    CHECK(log == std::vector<std::string>{"failing:threw no database"});
  }

  SECTION("a broken promise too") {
    {
      std::promise<int> broken;
      scope.Spawn(WaitFor(poller, broken.get_future(), log, "broken", SetOnDestroy(gone)));
    }
    poller.Poll();
    REQUIRE(log.size() == 1);
    CHECK(log[0].starts_with("broken:threw"));
  }
  CHECK(gone);
}

TEST_CASE("FuturePoller lets go of a coroutine destroyed while it waits", "[coroutine]") {
  // Arrange
  Rooftree::FuturePoller poller;
  std::vector<std::string> log;
  bool gone = false;
  std::promise<int> promise;
  auto scope = std::make_unique<Rooftree::CoroutineScope>(nullptr);
  scope->Spawn(WaitFor(poller, promise.get_future(), log, "waiting", SetOnDestroy(gone)));
  REQUIRE(poller.Size() == 1);

  // Act
  scope.reset();
  promise.set_value(1);
  poller.Poll();

  // Assert
  CHECK(gone);
  CHECK(poller.Empty());
  CHECK(log.empty());
}

TEST_CASE(
    "A coroutine outlives a destroyed poller suspended, its scope destroys it",
    "[coroutine]") {
  // Arrange
  Rooftree::CoroutineScope scope(nullptr);
  std::vector<std::string> log;
  bool gone = false;
  std::promise<int> promise;
  auto poller = std::make_unique<Rooftree::FuturePoller>();
  scope.Spawn(WaitFor(*poller, promise.get_future(), log, "waiting", SetOnDestroy(gone)));

  // Act
  poller.reset();
  promise.set_value(1);
  CHECK_FALSE(gone);
  scope.DestroyAll();

  // Assert: destroying its awaiter didn't reach into the poller that went
  CHECK(gone);
  CHECK(log.empty());
  CHECK(scope.Empty());
}

TEST_CASE(
    "FuturePoller: what a resumed coroutine does to the others while it polls",
    "[coroutine]") {
  Rooftree::FuturePoller poller;
  std::vector<std::string> log;
  bool gone = false;

  SECTION("one that waits again is polled from the next call on") {
    Rooftree::CoroutineScope scope(nullptr);
    std::promise<int> first;
    std::promise<int> again;
    again.set_value(2);
    auto twice = [&]() -> Rooftree::Task<void> {
      log.push_back("first:" + std::to_string(co_await poller.WhenReady(first.get_future())));
      // Ready already: doesn't suspend. A not ready one would wait for the next Poll()
      log.push_back("again:" + std::to_string(co_await poller.WhenReady(again.get_future())));
      std::promise<int> later;
      std::future<int> laterFuture = later.get_future();
      later.set_value(3);
      log.push_back("later:" + std::to_string(co_await poller.WhenReady(std::move(laterFuture))));
    };
    scope.Spawn(twice());
    first.set_value(1);
    poller.Poll();
    CHECK(log == std::vector<std::string>{"first:1", "again:2", "later:3"});
  }

  SECTION("one that destroys another ready one: that one never goes on") {
    // Both ready in the same poll; the first destroys the second's scope when it goes on
    Rooftree::CoroutineScope killer(nullptr);
    auto victims = std::make_unique<Rooftree::CoroutineScope>(nullptr);
    std::promise<int> first;
    std::promise<int> second;
    auto destroyOthers = [&]() -> Rooftree::Task<void> {
      co_await poller.WhenReady(first.get_future());
      log.push_back("killer");
      victims.reset();
    };
    killer.Spawn(destroyOthers());
    victims->Spawn(WaitFor(poller, second.get_future(), log, "victim", SetOnDestroy(gone)));
    first.set_value(1);
    second.set_value(2);

    poller.Poll();

    CHECK(log == std::vector<std::string>{"killer"});
    CHECK(gone);
    CHECK(poller.Empty());
  }
}

TEST_CASE("CoroutineScope hands what a coroutine lets out to its error handler", "[coroutine]") {
  // Arrange
  std::string caught;
  Rooftree::CoroutineScope scope([&](std::exception_ptr error) {
    try {
      std::rethrow_exception(error);
    } catch (std::exception const& e) {
      caught = e.what();
    }
  });
  auto throwing = []() -> Rooftree::Task<void> {
    throw std::runtime_error("a bug");
    co_return;
  };

  // Act
  scope.Spawn(throwing());

  // Assert: logged and gone, the scope goes on
  CHECK(caught == "a bug");
  CHECK(scope.Empty());
  bool ran = false;
  auto again = [&]() -> Rooftree::Task<void> {
    ran = true;
    co_return;
  };
  scope.Spawn(again());
  CHECK(ran);
}
