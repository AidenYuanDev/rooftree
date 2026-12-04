/*
 * rooftree-database against a real PostgreSQL server: sync query latency and async throughput
 * through DatabaseWorkerPool. Numbers are dominated by the server and the connection, so they are
 * only comparable on the same setup.
 *
 * Skipped unless Database.Test is filled in in build/bin/rooftree_test.yaml (see
 * tests/rooftree_test.yaml.dist and tests/TestDatabaseConfig.h), creates and drops its own table
 * (rooftree_bench) in that database.
 */

#include "CoroutineScope.h"
#include "DatabaseConnection.h"
#include "DatabaseWorkerPool.h"
#include "Field.h"
#include "FuturePoller.h"
#include "PreparedStatement.h"
#include "QueryHolder.h"
#include "QueryResult.h"
#include "TestDatabaseConfig.h"
#include "Transaction.h"
#include "rooftree_benchmark.h"

#include <mutex>
#include <optional>
#include <string>

using namespace std::chrono_literals;

namespace {
template <typename T>
Rooftree::Task<void> AwaitInto(
    Rooftree::FuturePoller& poller,
    std::future<T> future,
    std::optional<T>& value,
    bool& done) {
  value = co_await poller.WhenReady(std::move(future));
  done = true;
}

Rooftree::Task<void> CountWhenReady(
    Rooftree::FuturePoller& poller,
    QueryResultFuture future,
    int& done) {
  co_await poller.WhenReady(std::move(future));
  ++done;
}
}  // namespace

enum BenchDatabaseStatements : uint32 {
  BENCH_INS_ROW,
  BENCH_SEL_ROW,
  BENCH_UPD_SCORE,

  MAX_BENCHDATABASE_STATEMENTS
};

class BenchDatabaseConnection : public DatabaseConnection {
 public:
  using Statements = BenchDatabaseStatements;

  BenchDatabaseConnection(DatabaseConnectionInfo const& info) : DatabaseConnection(info) {}

  void DoPrepareStatements() override {
    PrepareStatement(
        BENCH_INS_ROW,
        "INSERT INTO rooftree_bench (id, name, score) VALUES (?, ?, ?) "
        "ON CONFLICT (id) DO UPDATE SET name = EXCLUDED.name, score = EXCLUDED.score");
    PrepareStatement(BENCH_SEL_ROW, "SELECT id, name, score FROM rooftree_bench WHERE id = ?");
    PrepareStatement(BENCH_UPD_SCORE, "UPDATE rooftree_bench SET score = score + 1 WHERE id = ?");
  }
};

// Not in an anonymous namespace: with internal linkage
// GCC warns about every unused member of the instantiation
template class DatabaseWorkerPool<BenchDatabaseConnection>;

namespace {
using BenchDatabaseWorkerPool = DatabaseWorkerPool<BenchDatabaseConnection>;
using BenchStatement = PreparedStatement<BenchDatabaseConnection>;

constexpr uint32 RowCount = 1000;

// One async connection keeps async operations in submission order, so waiting for a final query
// also waits for everything queued before it
class DatabaseFixture {
 public:
  DatabaseFixture() {
    std::string why;
    std::optional<DatabaseConfig> database = Rooftree::Test::GetTestDatabaseConfig(why);
    if (!database)
      SKIP(why);

    Database.SetConnectionInfo(database->Connection, 1, 1);
    REQUIRE(Database.Open() == 0);
    _open = true;

    Database.DirectExecute("DROP TABLE IF EXISTS rooftree_bench");
    Database.DirectExecute(
        "CREATE TABLE rooftree_bench (id BIGINT NOT NULL PRIMARY KEY, name VARCHAR(32) NOT NULL, "
        "score BIGINT NOT NULL)");
    REQUIRE(Database.PrepareStatements());

    SQLTransaction<BenchDatabaseConnection> trans = Database.BeginTransaction();
    for (uint32 id = 1; id <= RowCount; ++id)
      trans->Append(InsertRow(id, id));
    Database.DirectCommitTransaction(trans);
  }

  ~DatabaseFixture() {
    if (!_open)
      return;

    Database.DirectExecute("DROP TABLE IF EXISTS rooftree_bench");
    Database.Close();
  }

  BenchStatement* InsertRow(uint32 id, int64 score) {
    BenchStatement* stmt = Database.GetPreparedStatement(BENCH_INS_ROW);
    stmt->setUInt32(0, id);
    stmt->setString(1, std::string_view("bench row"));
    stmt->setInt64(2, score);
    return stmt;
  }

  BenchStatement* SelectRow(uint32 id) {
    BenchStatement* stmt = Database.GetPreparedStatement(BENCH_SEL_ROW);
    stmt->setUInt32(0, id);
    return stmt;
  }

  // What a world/session Update() loop does every tick, without the sleep: until done or 10 s
  bool PollUntil(bool const& done) {
    auto end = std::chrono::steady_clock::now() + 10s;
    while (!done) {
      if (std::chrono::steady_clock::now() > end)
        return false;
      std::this_thread::yield();
      Poller.Poll();
    }
    return true;
  }

  // The value of future, awaited by a coroutine spawned on this thread, as a session's would
  template <typename T>
  T AwaitHere(std::future<T> future) {
    std::optional<T> value;
    bool done = false;
    Scope.Spawn(AwaitInto(Poller, std::move(future), value, done));
    REQUIRE(PollUntil(done));
    return std::move(*value);
  }

  // Blocks until every async operation queued so far has run
  void WaitForAsyncQueue() { AwaitHere(Database.AsyncQuery(SelectRow(1))); }

  Rooftree::FuturePoller Poller;
  Rooftree::CoroutineScope Scope{nullptr};

  BenchDatabaseWorkerPool Database;

 private:
  bool _open = false;
};
}  // namespace

TEST_CASE_METHOD(DatabaseFixture, "Database synchronous queries", "[database]") {
  uint32 id = 0;

  BENCHMARK("prepared SELECT by primary key") {
    id = id % RowCount + 1;
    PreparedQueryResult result = Database.Query(SelectRow(id));
    return result ? result->Fetch()[2].GetInt64() : 0;
  };

  BENCHMARK("ad-hoc SELECT by primary key (PQuery)") {
    id = id % RowCount + 1;
    QueryResult result =
        Database.PQuery("SELECT id, name, score FROM rooftree_bench WHERE id = {}", id);
    return result ? result->Fetch()[2].GetInt64() : 0;
  };

  BENCHMARK("ad-hoc SELECT, 1000 rows fetched") {
    QueryResult result = Database.Query("SELECT id, name, score FROM rooftree_bench");
    int64 sum = 0;
    if (result) {
      do {
        sum += result->Fetch()[2].GetInt64();
      } while (result->NextRow());
    }
    return sum;
  };

  BENCHMARK("DirectExecute prepared upsert") {
    id = id % RowCount + 1;
    Database.DirectExecute(InsertRow(id, id));
    return id;
  };

  BENCHMARK("DirectCommitTransaction of 100 upserts") {
    SQLTransaction<BenchDatabaseConnection> trans = Database.BeginTransaction();
    for (uint32 i = 1; i <= 100; ++i)
      trans->Append(InsertRow(i, i));
    Database.DirectCommitTransaction(trans);
    return 100;
  };
}

TEST_CASE_METHOD(DatabaseFixture, "Database asynchronous work", "[database]") {
  uint32 id = 0;

  BENCHMARK("AsyncQuery round trip (queue, run, coroutine goes on)") {
    id = id % RowCount + 1;
    PreparedQueryResult result = AwaitHere(Database.AsyncQuery(SelectRow(id)));
    return result ? result->Fetch()[2].GetInt64() : 0;
  };

  BENCHMARK("100 queued Execute UPDATEs until done") {
    for (uint32 i = 1; i <= 100; ++i) {
      BenchStatement* stmt = Database.GetPreparedStatement(BENCH_UPD_SCORE);
      stmt->setUInt32(0, i);
      Database.Execute(stmt);
    }
    WaitForAsyncQueue();
    return 100;
  };

  BENCHMARK("AsyncCommitTransaction of 100 upserts") {
    SQLTransaction<BenchDatabaseConnection> trans = Database.BeginTransaction();
    for (uint32 i = 1; i <= 100; ++i)
      trans->Append(InsertRow(i, i));
    return AwaitHere(Database.AsyncCommitTransaction(trans));
  };

  BENCHMARK("query holder with 10 SELECTs") {
    auto holder = std::make_shared<SQLQueryHolder<BenchDatabaseConnection>>();
    holder->SetSize(10);
    for (uint32 i = 0; i < 10; ++i)
      holder->SetPreparedQuery(i, SelectRow(i + 1));

    bool done = false;
    auto wait = [&]() -> Rooftree::Task<void> {
      co_await Poller.WhenReady(Database.DelayQueryHolder(holder));
      done = true;
    };
    Scope.Spawn(wait());
    PollUntil(done);
    int found = 0;
    for (uint32 i = 0; i < 10; ++i)
      found += holder->GetPreparedResult(i) ? 1 : 0;
    return found;
  };

  // 100 coroutines waiting at once, polled once per "tick", like a session update
  BENCHMARK("100 AsyncQuery awaited through a FuturePoller") {
    int done = 0;
    for (uint32 i = 1; i <= 100; ++i)
      Scope.Spawn(CountWhenReady(Poller, Database.AsyncQuery(SelectRow(i)), done));

    auto end = std::chrono::steady_clock::now() + 10s;
    while (done < 100 && std::chrono::steady_clock::now() < end)
      Poller.Poll();
    return done;
  };
}
