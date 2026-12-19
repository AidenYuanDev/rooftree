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

arena 和博客的世界都只用它：刷金币、淘金热、存档、复活、世界帧、Boss（[World.cpp](../apps/arena/World.cpp)、[Boss.cpp](../apps/arena/combat/Boss.cpp)），清理、写统计、定时文章、游戏 tick（[BlogWorld.cpp](../apps/blog/server/BlogWorld.cpp)）。

## 2. 规则

- **时间**是 `Update` 给过的时间之和，不是墙上的钟。网络超时这类要真实时间的，用网络线程的计时（[16](16-socket.md)）。
- **顺序**：一次 Update 里按到期时间先后恢复，同一时刻按"谁先开始等"。每个等待者在它自己的时刻恢复：`Now()` 是它到期的时刻，它接着开始的等待从那里算。所以一次很长的 Update 会按顺序补，循环等待不会漂移。
- **等 0**：Update 里开始的 0（或负数）等待放到下一次 Update，循环等 0 的协程不会卡住这次 Update。"下一次 Update"不是"下一帧"：要等下一帧用帧的 Pulse（第 6 节）。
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

[GameSignal.h](../src/common/sched/GameSignal.h)：`co_await signal.Wait()` 等别人 `Set(value)`；`co_await signal.WaitFor(clock, 30s)` 限时，超时得到空值。先到的那一方生效，另一方自动撤掉。arena 的金币循环用它在淘金热开始时立刻刷一个金币。

## 6. Pulse：等下一帧

[Pulse.h](../src/common/sched/Pulse.h)：`co_await pulse.Wait()` 等下一次 `Fire()`。不留状态：`Fire()` 只叫醒当时在等的，被叫醒的协程再等就是等下一次，所以"每帧一次"的循环每次 Fire 只跑一遍。arena 的帧循环在每帧开头 `Fire()`，`World::NextFrame()` 就是它：

```cpp
co_await world.NextFrame();   // 下一帧开头，这一帧的消息和发帧之前：改的东西这一帧就发出去
```

同一时刻到期的等待先于这一帧（它们等得更久）。和 `Wait(0)` 的区别：世界每 2 ms 更新、每 50 ms 一帧时，`Wait(0)` 是 2 ms 后，`NextFrame()` 是下一个 50 ms。

## 7. 谁来 Update：ClockPump

根时钟的 `NextDue()` 告诉你下一次 Update 至少要给多少游戏时间才有东西恢复（整棵树，包括子时钟的第一个等待和 Delay 的结束；等 0 的是 0；没有等待是空）。[ClockPump](../src/server/shared/world/ClockPump.h) 用它驱动世界：世界线程跑一个 `io_context`，定时器睡到下一个到期时间，醒来用真实经过的时间 Update，再睡。

- 睡的时间夹在 `MinUpdateDiff` 和 `MaxIdle`（100 ms）之间：没有等待也会醒，停服和重载最多晚这么久。
- 醒早了这次什么也不恢复，再睡；醒晚了把晚的时间整个给时钟，按顺序补。
- 同一个 `io_context` 上 post 的其他工作在两次 Update 之间、在世界线程上执行。

按 asio 的写法等游戏时间用 [GameClockAsio.h](../src/common/sched/GameClockAsio.h)：`AsyncWait(clock, 3s, token)`、`AsyncNextFire(pulse, token)`，token 可以是回调、`use_awaitable`、`use_future` 等。处理函数的执行器就是跑世界的这个 `io_context`（或者没有执行器的普通回调）时，在 Update 里直接执行，和协程的 `Wait` 排同一个顺序；别的执行器只保证"在之后"。取消信号把它从时钟上摘掉，以 `operation_aborted` 完成。

arena 用它代替了每 2 ms 一次的轮询：空闲时世界线程每秒唤醒约 21 次（每帧一次加零星的定时），原来约 485 次。

## 8. 一个 Boss

[combat/Boss.h](../apps/arena/combat/Boss.h) 是时钟树的第一个真实用法。两个协程：

- `Chase`：每帧（`NextFrame`）找目标、普攻、走过去；被眩晕时 `Pause()` 自己的时钟，眩晕结束 `Resume()`。
- `Spells`：在 Boss 自己的时钟上循环 Fireball → Poison → Hammer。眩晕 2 秒，整个技能节奏顺延 2 秒，间隔不变。

眩晕本身的持续时间在战斗系统里（世界的帧），所以 Boss 停住时眩晕照样会结束。死亡时 `DestroyAll()` 两个协程，复活重新开始。

## 9. 测试和基准

- [tests/test_GameClock.cpp](../tests/test_GameClock.cpp)：`[GameClock]`（顺序、补跑、等 0、销毁、子时钟的统一顺序、暂停计数、推迟累加、嵌套、子时钟销毁、NextDue）、`[Ticker]`（补跑上限、无间隔、不同频率交错、暂停、销毁）、`[Signal]`、`[Pulse]`（顺序、不留状态、Fire 中途销毁、"下一帧"和"下一次 Update"的区别）。
- [tests/test_ServerCore.cpp](../tests/test_ServerCore.cpp)：ClockPump 睡多久、只在有东西到期时 Update。
- [tests/test_GameClockAsio.cpp](../tests/test_GameClockAsio.cpp)：asio 的回调和 `use_awaitable` 在 Update 里或之后完成、取消。
- [apps/arena/tests/test_Boss.cpp](../apps/arena/tests/test_Boss.cpp)：追人、回家、技能时刻、眩晕顺延、死亡和复活。
- [examples/clock_demo.cpp](../examples/clock_demo.cpp)：世界时钟、帧、Boss 子时钟和眩晕，用 ClockPump 跑 2 秒。
- [benchmarks/bench_Sched.cpp](../benchmarks/bench_Sched.cpp)：每 tick 的开销，100 个 Boss 各挂一个子时钟，Pulse。

更早的 TaskScheduler（lambda + 分组）和 EventMap（事件编号 + 轮询）已经删除：重复是循环，"立刻触发"是 `Signal::WaitFor`，取消一组是一个 `CoroutineScope` 的 `DestroyAll()`，推迟一组和阶段是子时钟。
