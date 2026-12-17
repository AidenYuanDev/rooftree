# 09 · GameClock：协程等游戏时间，一棵时钟树

## 1. 是什么

`GameClock` 让协程等"游戏时间"：`co_await clock.Wait(3s)` 挂起协程，世界的 `Update` 把时钟推到那个时刻时，在 Update 里把它接着往下执行。

```cpp
Rooftree::Task<void> Boss::Script() {
  for (;;) {
    CastFire();
    co_await clock.Wait(3s);
    Summon();
    co_await clock.Wait(10s);
  }
}
...
clock.Update(Milliseconds(diff));   // 世界的主循环，唯一推进时间的地方
```

arena 和博客的世界都只用它：刷金币、淘金热、存档、复活、世界帧（[World.cpp](../apps/arena/World.cpp)），清理、写统计、定时文章、游戏 tick（[BlogWorld.cpp](../apps/blog/server/BlogWorld.cpp)）。

## 2. 规则

- **时间**是 `Update` 给过的时间之和，不是墙上的钟。网络超时这类要真实时间的，用网络线程的计时（[16](16-socket.md)）。
- **顺序**：一次 Update 里按到期时间先后恢复，同一时刻按"谁先开始等"。每个等待者在它自己的时刻恢复：`Now()` 是它到期的时刻，它接着开始的等待从那里算。所以一次很长的 Update 会按顺序补，循环等待不会漂移。
- **等 0**：Update 里开始的 0（或负数）等待放到下一次 Update，循环等 0 的协程不会卡住这次 Update。
- **销毁**：等待者在协程帧里（不分配内存，只有时钟的数组增长）。等待中的协程被销毁（它的 `CoroutineScope` 没了）会自己离开时钟。时钟先没了，等在它上面的协程永远挂起，由它们的主人销毁。
- **单线程**：都在推进世界的那个线程上。

## 3. 时钟树：只有一个 Update

只有根时钟有 `Update`。其他时钟挂在下面：`GameClock boss(worldClock)`。子时钟自己不走，它的时间是父时钟的时间减去它停住的时间：

| 接口 | 作用 |
|---|---|
| `Pause()` / `Resume()` | 停住，直到恢复。按次数计：两个眩晕要两次恢复 |
| `Delay(2s)` | 接下来父时钟的 2 秒里停住（多次累加）：等的东西整体晚 2 秒，间隔不变 |
| `Now()` | 子时钟自己的时间，停住时不动。剩余时间 = 到期时刻 − `Now()` |

子时钟的等待者也在根时钟的 Update 里、在它们自己的时刻恢复，和树上所有其他等待排成**一个**顺序（整棵树共用一个"谁先开始等"的序号）。做法是：子时钟自己保存它的等待者，只把**最早**的那个换算成父时钟的时间，挂到父时钟上。所以不管子时钟上有多少等待，暂停、恢复、推迟都只是改父时钟上的一项。

```cpp
// 眩晕 2 秒：Boss 的技能整体顺延，世界照常
boss.Delay(2s);
```

用哪个时钟要想清楚：受控制影响的（Boss 的技能节奏）挂 Boss 时钟，控制效果本身的持续时间、世界规则挂世界时钟，否则 Boss 停住了，眩晕也永远结束不了。

子时钟要比父时钟先销毁（断言检查）。

## 4. Ticker：不同的帧频率

固定频率的工作是时钟上的一个循环，不是"主 Update 调子 Update"（[Ticker.h](../src/common/sched/Ticker.h)）：

```cpp
Rooftree::Ticker frames(clock, 50ms);

Rooftree::Task<void> World::RunFrames() {
  for (;;) {
    co_await frames.Next();
    Frame(50);                              // clock.Now() 是这一帧的时刻
  }
}
```

- 从第一帧起每隔 interval 一帧，不管工作用了多久：不漂移。
- 一次 Update 最多跑 `MaxCatchUp` 帧（默认 3），这次 Update 覆盖的其余帧丢掉并计数（`TakeStats()`），节拍不变：落后的世界宁可慢下来，也不要越补越慢。
- 不同频率的 Ticker（50 ms 的世界帧、200 ms 的 AI）和其他等待一起按时间先后执行；挂在子时钟上的 Ticker 随子时钟暂停。
- interval 为 0：不再 tick，直到设了新的。

需要固定先后的几步（移动 → 视野 → 战斗 → 发帧）放在同一个循环里按顺序调用，不要靠"谁先开始等"。

## 5. Signal：等别人给的值，可以限时

[Signal.h](../src/common/sched/Signal.h)：`co_await signal.Wait()` 等别人 `Set(value)`；`co_await signal.WaitFor(clock, 30s)` 限时，超时得到空值。先到的那一方生效，另一方自动撤掉。arena 的金币循环用它在淘金热开始时立刻刷一个金币。

## 6. 和 TaskScheduler、EventMap 的关系

[TaskScheduler](11-task-scheduler.md)、[EventMap](10-event-map.md) 是回调和编号的写法，功能被这里覆盖：重复是循环，"立刻触发"是 `Signal::WaitFor`，取消一组是一个 `CoroutineScope` 的 `DestroyAll()`，推迟一组和阶段是子时钟。新代码用 GameClock。

## 7. 测试和基准

- [tests/test_GameClock.cpp](../tests/test_GameClock.cpp)：`[GameClock]`（顺序、补跑、等 0、销毁、子时钟的统一顺序、暂停计数、推迟累加、嵌套、子时钟销毁）、`[Ticker]`（补跑上限、无间隔、不同频率交错、暂停、销毁）、`[Signal]`。
- [benchmarks/bench_Sched.cpp](../benchmarks/bench_Sched.cpp)：和 EventMap、TaskScheduler 同样场景的对比。
