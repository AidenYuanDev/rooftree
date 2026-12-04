# 24 · 异步查询与 QueryHolder：在协程里等查询、批量查询

## 1. 是什么

- **异步查询**：`AsyncQuery(stmt)` 把查询排进异步队列，返回 `std::future<QueryResult>`。协程用 `co_await WhenReady(future)` 等它，在**轮询它的线程**上带着结果继续，通常是主线程（[12](12-future-poller.md)）。
- **`SQLQueryHolder<T>`**（[QueryHolder.h](../src/database/QueryHolder.h)）：几条语句在一条连接上依次执行，结果按位置保存。

## 2. 异步查询

```cpp
Rooftree::Task<void> FindPlayer(Session& session, std::string name)
{
    auto* stmt = Database.GetPreparedStatement(SEL_PLAYER_BY_NAME);
    stmt->setString(0, name);
    PreparedQueryResult result = co_await session.WhenReady(Database.AsyncQuery(stmt));
    // 主线程，这个会话后面的某一帧
}

session.Spawn(FindPlayer(session, "Thrall"));
```

需要连续查询时，直接一个接一个 `co_await`，后一个可以用前一个的结果：

```cpp
PreparedQueryResult first = co_await session.WhenReady(Database.AsyncQuery(a));
if (!first)
    co_return;
b->setUInt32(0, first->Fetch()[0].GetUInt32());
PreparedQueryResult second = co_await session.WhenReady(Database.AsyncQuery(b));
```

以前这要用 `QueryCallback::WithChainingPreparedCallback` 加 `SetNextQuery`，现在这个类型已经删掉了。

异步提交事务同样返回 future：`bool ok = co_await session.WhenReady(Database.AsyncCommitTransaction(trans));`（[23](23-transaction.md)）。

## 3. QueryHolder

```cpp
auto holder = std::make_shared<SQLQueryHolder<DemoDatabaseConnection>>();
holder->SetSize(2);
holder->SetPreparedQuery(0, first);
holder->SetPreparedQuery(1, second);

co_await session.WhenReady(Database.DelayQueryHolder(holder));   // std::future<void>
holder->GetPreparedResult(0);
```

**它不是事务**：各条语句独立提交，中间可能看到别的连接写入的内容。

## 4. 线程与安全

发起查询和 `co_await` 在同一个线程上，协程继续时也在这个线程上，可以放心使用只有这个线程访问的状态。future 里的异常（比如连接断开导致 promise 没被设置）从 `co_await` 抛出。

## 5. 常见的坑

- **协程用到的对象要活得够久**：会话 `Spawn` 的协程有会话保证（会话销毁时协程先销毁），其他情况要自己保证。
- **协程里不要做同步查询**：协程在主线程上继续，同步查询会卡住主线程。几步阻塞的工作放到 `co_await OnWorker(...)` 里（[29](29-server-core.md)）。

## 6. 测试与示例

[tests/test_Database.cpp](../tests/test_Database.cpp) 的 "async query sees earlier async writes, dependent queries one after the other"、"query holder runs several queries in one go"。
