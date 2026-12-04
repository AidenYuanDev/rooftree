# 12 · FuturePoller 与 CoroutineScope：等异步结果的协程回到主线程

## 1. 是什么

数据库查询在数据库线程上执行，但查询结果需要在**主线程**（游戏逻辑线程）上处理，否则就要给游戏对象加锁。这里有两个组件，都在 [src/common/sched](../src/common/sched)：

- **`FuturePoller`**（[FuturePoller.h](../src/common/sched/FuturePoller.h)）：协程用 `co_await poller.WhenReady(future)` 等一个 `std::future`，主线程每一帧调用 `Poll()`，future 已经就绪的协程**在主线程上**接着往下执行；没就绪的留到下一帧。
- **`CoroutineScope`**（[CoroutineScope.h](../src/common/sched/CoroutineScope.h)）：一个对象启动的、没人 `co_await` 的协程。`Spawn(task)` 立刻执行到第一个要等待的 `co_await`，协程结束前一直挂在作用域上；作用域销毁时，还在等待的协程直接销毁，不再往下执行。

每个会话（`Server::Session`、`ArenaSession`）各有一个，会话的 `Spawn` 和 `WhenReady` 就是转给它们。

```cpp
Rooftree::Task<void> ArenaSession::LoadPlayerRow()
{
    ArenaDatabasePreparedStatement* stmt = ArenaDatabase.GetPreparedStatement(ARENA_SEL_PLAYER);
    stmt->setUInt32(0, _accountId);
    PreparedQueryResult result = co_await WhenReady(ArenaDatabase.AsyncQuery(stmt));   // 下一次 Update() 里继续
    if (_kicked)
        co_return;
    ...
}

Spawn(LoadPlayerRow());
```

以前这里是 `AsyncCallbackProcessor` 加回调（`AddQueryCallback(AsyncQuery(stmt).WithPreparedCallback(...))`），现在框架里只剩协程这一种写法。

## 2. 核心接口

| 接口 | 作用 |
|---|---|
| `FuturePoller::WhenReady(std::future<T>)` | `co_await` 得到 future 的值；future 里的异常从 `co_await` 抛出；已经就绪就不挂起 |
| `FuturePoller::Poll()` | 按开始等待的顺序，恢复 future 已就绪的协程 |
| `FuturePoller::Empty()` / `Size()` | 有没有 / 有几个协程在等（`Size()` 遍历链表，只用于统计和限额） |
| `CoroutineScope::Spawn(Task<void>)` | 启动协程，执行到第一个要等待的 `co_await` |
| `CoroutineScope::DestroyAll()` | 从最早的开始销毁还在运行的协程（析构时自动调用） |
| `CoroutineScope(ErrorHandler)` | 协程没接住的异常交给它：会话记一行 ERROR，arena 记日志并踢掉玩家 |

数据库层的异步接口都返回 `std::future`：`AsyncQuery` → `std::future<QueryResult>`，`AsyncCommitTransaction` → `std::future<bool>`，`DelayQueryHolder` → `std::future<void>`（[24](24-async-query-and-holder.md)）。`FuturePoller` 不知道数据库，任何 `std::future` 都能等。

## 3. 关键实现

### 3.1 等待中的协程不分配内存

协程挂起时，它的 awaiter 就在协程帧里，地址不会变。`FuturePoller` 用一个侵入式双向链表把这些 awaiter 串起来（`Waiter` 继承链表节点），挂起时接到链表尾，不分配任何东西。

### 3.2 先挑出就绪的，再一个一个恢复

```cpp
Link ready;
for (每个等待的 waiter)
    if (它的 future 就绪)  从 _waiting 摘下，接到 ready 上;
while (ready 不空)
    摘下第一个，恢复它的协程;
```

为什么不边遍历边恢复？因为恢复一个协程时可能发生两件事：

- 它又 `co_await WhenReady(...)` 开始等待新的 future：这个新 waiter 接到 `_waiting` 上，下一次 `Poll()` 才轮到它，不会在这次循环里被看到；
- 它销毁了别的协程（比如 arena 的一个处理函数让另一个会话离开）：被销毁的协程的 awaiter 析构时把自己从**所在的那个链表**上摘掉，不管是 `_waiting` 还是本地的 `ready`。所以已经就绪但被销毁的协程不会被恢复，也不会访问已释放的内存。

`tests/test_Coroutines.cpp` 的 "what a resumed coroutine does to the others while it polls" 专门测了这两种情况。

### 3.3 "是否就绪"的判断不会阻塞

`await_ready` 和 `Poll()` 都用 `future.wait_for(0s)` 看一眼，不会等待。所以 `Poll()` 本身不会让主线程卡住。

### 3.4 销毁的顺序

- **协程先于 poller 销毁**（正常情况）：awaiter 析构时从链表上摘掉自己，之后 `Poll()` 不会再碰它。
- **poller 先于协程销毁**：poller 析构时把所有节点都摘下来（变成自环），这些协程永远挂起，之后由它们的作用域销毁；awaiter 析构时不会再访问已经不存在的 poller。

所以会话里 `CoroutineScope` 声明在最后（最先析构），保证协程在它等待的 poller 之前销毁。

### 3.5 CoroutineScope 怎么挂协程

`Spawn(task)` 创建一个包装协程 `Run(scope, task)`，里面只有一句 `co_await task`。包装协程的 promise 本身就是链表节点，构造时接到作用域的链表上，结束（或被销毁）时摘掉，不用哈希表，也不额外分配节点。`DestroyAll()` 每次从链表头销毁一个：销毁一个可能让另一个接着运行并结束（它的 `WhenCalled` 回调在前一个的帧里），结束时它自己从链表里摘掉，不会被再销毁一次。

## 4. 线程与安全

- **两者都没有任何同步**：`WhenReady`、`Poll`、`Spawn` 必须在拥有它们的那个线程调用。
- 跨线程的部分只有 `std::future`：数据库线程写入结果，主线程读取，这由标准库保证同步。
- 协程在调用 `Poll()` 的线程上继续，测试里专门验证了这一点（`test_Database.cpp` 中比较了线程 ID）。

## 5. 设计取舍

- **轮询而不是投递**：数据库线程完成后不把"恢复协程"投递到主线程的队列里，而是主线程每帧看一眼。这样数据库层不用知道谁在等，也不用关心等的协程是不是已经没了。
- **每个协程都有分配**：`Spawn` 分配两个帧（`Task` 的和包装协程的）。arena 每个包都由一个协程处理，接受这个代价换来统一的写法。
- `Size()` 遍历链表：`SessionMgr` 用它算 `MaxPendingWorkPerSession`，每个会话等待中的查询很少，遍历比维护计数简单（就绪后摘到本地链表的那段时间，计数会很难维护）。

## 6. 常见的坑

- **忘记调用 `Poll()`**：查询早就完成了，但协程永远不会继续。
- **`co_await` 之后状态可能变了**：主线程仍然不用加锁，但等待期间别的消息可能已经改了状态（玩家被踢、缓存里的一项换掉），要重新确认。
- **销毁协程不会取消已经发出的查询**：数据库仍然会执行它，只是结果没人要。对于写操作，这意味着写入照样会发生。
- **参数按值传**：引用参数在第一次 `co_await` 后可能就失效了（[29](29-server-core.md)）。

## 7. 测试与示例

- [tests/test_Coroutines.cpp](../tests/test_Coroutines.cpp)：按等待顺序恢复、就绪的不挂起、异常、协程在等待时被销毁、poller 先销毁、恢复时销毁别的协程、作用域的错误处理。
- [tests/test_Database.cpp](../tests/test_Database.cpp) 的 "Database runs async work, its awaiters go on on the polling thread"：事务、查询、QueryHolder 都在测试线程上继续。
- [examples/db_query.cpp](../examples/db_query.cpp)：协程里异步查询，主循环每 50ms 调用一次 `Poll()`。

## 8. 思考题与练习

1. 不用数据库，用 `std::async` 在后台算一个值，在协程里 `co_await poller.WhenReady(...)`，完成后在主线程上打印出来。
2. 在一个协程里连续等两个查询，第二个用到第一个的结果，验证它们在之后的帧里依次完成。
3. 为什么等数据库的协程要回到主线程继续，而不是直接在数据库线程上处理结果？
