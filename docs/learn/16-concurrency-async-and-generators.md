# 第 16 章：多线程并发、异步协程与生成器

**学习目标**：
- 理解 Ink 的并发内存模型（Happens-Before 与数据竞争 UB）。
- 熟练使用 `std.concurrency`（OS 线程、`Mutex[T]`、`RwLock[T]`、条件变量、同步通道）与 `std.atomic`（无锁原子操作与内存序），掌握锁守卫静态检查。
- 彻底掌握 `async` / `await` / `Task[T]` 的冷启动、参数移交、帧地址稳定、跨 `await` 借用规则与协作式取消清理。
- 熟练运用 `std.task` 结构化并发工具：`run` / `LocalExecutor`、`join`、`race`、`timeout`、`TaskGroup`、`ThreadPool`、`MultiThreadExecutor` 及 `std.task.sync` / `std.task.channel`。
- 掌握同步生成器（`generator func -> Generator[T]`）与异步生成器（`async generator func -> AsyncGenerator[T]` + `for await`）。

**前置知识**：[第 06 章](06-ownership-memory-and-lifecycle.md)、[第 07 章](07-closures-and-operators.md)、[第 10 章](10-stdlib-collections-io-and-system.md)。

---

## 第一部分：多线程与共享内存并发

### 16.1 并发内存模型与 `std.concurrency`

Ink 采用严格的 Happens-Before 并发内存模型（[`basic-memory-model`](../semantic/01-basic-concepts.md#basic-memory-model)）：若两个线程并发访问同一内存位置、至少一方是写操作、至少一方是非原子操作且二者间没有同步边，即构成**数据竞争（UB）**。

标准库 [`std.concurrency`](../std/memory.md#高级并发原语与线程) 提供了完整的线程与同步原语（在 `ink.toml` 添加 `"std.concurrency" = { sysroot = true }`）：

- **OS 线程**：`Thread.spawn[T](func() -> T) -> ThreadJoinHandle[T]`、`Thread.spawnVoid`、`Thread.sleep(Duration)`、`Thread.yieldNow()`。
- **互斥锁与读写锁**：`Mutex[T]`（封装受保护数据，推荐！）、`RawMutex`、`RwLock[T]`，均为 `#[noncopyable, nonmovable]`（常配合 `Arc[Mutex[T]]` 跨线程共享）。
- **其他同步原语**：`Condvar`、`Semaphore`、`Barrier`、`Latch`、`Once`、`OnceCell[T]`、`LazyLock[T]`。
- **同步通道**：`channel[T](capacity = 0)`（MPMC 有界/无界通道）与单次消费 `oneshot[T]()`。

#### 编译器内置的锁守卫静态护栏（[`drop-guard-checks`](../semantic/04-calls-and-lifecycle.md#drop-guard-checks)）

Ink 编译器专门针对 `Mutex` / `RawMutex` 做了两项极具价值的静态检查：
1. **析构顺序检查（编译错误）**：若同一函数中能确定 `Mutex` 会先于仍持有它的 `MutexGuard` 析构，直接报编译错误！
2. **临时守卫丢弃告警（`discarded_lock`）**：写 `_ = mu.lock();` 或 `if (mu.tryLock().hasValue())` 时，守卫在分号或条件结束处就立刻解锁了，编译器会立刻发出告警！正确写法是绑定到具名变量或**匿名拥有变量 `const _ = mu.lock();`**（或 `if (const g = mu.tryLock(); g.hasValue())`）。

```ink
from std.concurrency import Mutex, Thread, channel;
from std.memory import Arc;
from std.io import printlnFmt;

func concurrencyDemo() -> void {
    // 1. Arc + Mutex[T] 跨线程安全共享可变状态（转发工厂 make 须显式标出目标整型 i32）
    const shared = Arc[Mutex[i32]].make(cast[i32](0));
    const workerRef = shared.clone();

    var handle = Thread.spawnVoid(lambda[workerRef]() -> void {
        var guard = workerRef.get().lock(); // guard 离开作用域自动解锁
        guard.getMut() += 42;
    });
    move(handle).join();
    printlnFmt("shared counter = {}", shared.get().lock().get());

    // 2. 同步 MPMC 通道传递消息
    const (tx, rx) = channel[string](4);
    var producer = Thread.spawnVoid(lambda[tx = move(tx)]() -> void {
        _ = tx.send("ping from worker");
        tx.close();
    });
    if (const msg = rx.recv(); msg.hasValue()) {
        printlnFmt("received: {}", msg.value());
    }
    move(producer).join();
}
```

### 16.2 无锁原子操作：`std.atomic`

[`std.atomic`](../std/memory.md#原子值)（亦由 `std.concurrency` 重导出）提供 `Atomic[T]`（支持 `bool` 与全部内置整数）、`AtomicPtr[T]`、`MemoryOrder`（`Relaxed`、`Consume`、`Acquire`、`Release`、`AcqRel`、`SeqCst`）和 `atomicThreadFence`。

```ink
from std.atomic import Atomic, MemoryOrder;

func atomicInc(counter: &const Atomic[i32]) -> i32 {
    // 常见加减直接用 fetchAdd（返回旧值）
    _ = counter.fetchAdd(1, MemoryOrder.AcqRel);

    // CAS 循环推荐使用 compareExchangeObserved（返回 (ok, observed)，避免多做一次 load，也避免触发 stale_cas_expected 告警）
    var expected = counter.load(MemoryOrder.Acquire);
    while (true) {
        const (ok, observed) = counter.compareExchangeObserved(expected, expected + 1, MemoryOrder.AcqRel, MemoryOrder.Acquire);
        if (ok) { return expected + 1; }
        expected = observed;
    }
}
```

---

## 第二部分：异步协程与结构化并发（`async` / `await` / `std.task`）

### 16.3 `async` 函数、冷启动与 `await`

Ink 的异步协程采用**冷启动（Cold Start）+ 无隐式后台执行 + 独占 `Task[T]` 句柄**模型（详见 [`async-declaration`](../semantic/11-coroutines-and-async.md#async-declaration)–[`async-await`](../semantic/11-coroutines-and-async.md#async-await)）：

- **签名与体内返回类型**：对外声明为 `async func f(...) -> Task[T]`（`Task` 需 `from std.task import Task;`），但**函数体内 `return` 写的是 `T`**（不是 `Task[T]`；无自动 flatten）。`T` 可以是 `void`、任意可移动值类型（禁止 `Task[RawMutex]` 或 `Task[Mutex[i32]]`！）或引用 `&U`/`&const U`。
- **冷启动**：调用 `var t = fetch();` 只分配协程帧并交接实参，**绝不立刻执行函数体**！直到被 `await` 或交给执行器驱动时才启动。若直接丢弃 rvalue 任务 `fetch();`，编译器会发出 `unused_task` 告警。
- **`await` 的三条核心规则**：
  1. 只能在 `async` 或 `async generator` 函数体内直接出现（禁止在 `defer`、`__deinit__`、嵌套同步函数或 `comptime` 中使用）。
  2. 操作数必须是 **`Task[T]` 的右值（`Rvalue`）**：如果是局部变量 `var t = fetch();`，**必须显式写 `await move(t)`**！
  3. **优先级注意**：`await` 是一元前缀运算符，优先级低于 `.` 和 `()`——调用等待结果的方法请加括号：**`(await fetchData()).len()`**！

```ink
from std.task import Task, join, race, run, sleep, timeout;
from std.io import printlnFmt;

async func fetchPart(id: i32, delayMs: u64) -> Task[i32] {
    await sleep(delayMs);       // 非阻塞挂起，不占用线程
    return id * 10;
}

async func workflow() -> Task[i32] {
    // 1. 并发等待 join：所有子任务同时推进，按实参顺序返回元组（void 槽产出 ()）
    const (a, b) = await join(fetchPart(1, 10), fetchPart(2, 5));

    // 2. 竞争等待 race：先完成者胜出，自动取消并等待输家清理完毕再返回！
    var r = await race(fetchPart(3, 50), fetchPart(4, 5));
    const winnerIdx = r.index;
    const winnerVal = move(r).take();

    // 3. 超时控制 timeout
    var limited = await timeout(fetchPart(5, 1), 100);
    const timed = if (!limited.timedOut()) move(limited).take() else -1;

    printlnFmt("join=({}, {}), race winner[{}]={}, timeout={}", a, b, winnerIdx, winnerVal, timed);
    return a + b + winnerVal;
}

func main() -> i32 {
    // 在同步入口中用 std.task.run(...) 驱动单线程本地执行器直到根任务完成
    const total = run(workflow());
    printlnFmt("total = {}", total);
    return 0;
}
```

### 16.4 协程帧、跨 `await` 借用与 `suspend_with_lock`

理解协程帧的两面性，就能写出既安全又高效的异步代码（[`async-frame`](../semantic/11-coroutines-and-async.md#async-frame)）：
- **帧地址稳定**：协程帧分配在堆上且永不搬移，因此你可以直接在 `async func` 里构造 `#[nonmovable]` 局部对象（如 `TaskGroup`）。
- **警惕悬垂借用（UB）**：Ink 允许引用 `&T`、`slice[T]` 跨 `await` 挂起点，但**不会自动延长调用方栈变量或语句临时值的寿命**！
  - 安全：`return await readLater(7);`（临时值 `7` 活到整条 `return` 结束）。
  - **危险（UB）**：`var t = readLater(7); return await move(t);`（`7` 在第一条分号处就销毁了！）或把借用了局部变量的 `Task` 直接返回出函数。
- **不要持同步锁跨 `await`（`suspend_with_lock` 告警）**：在挂起点仍持有 `MutexGuard` 会被编译器静态警告，即使在单线程执行器上也极易死锁！要么缩小锁作用域在 `await` 前释放，要么改用异步锁 `std.task.sync.AsyncMutex[T]`。
- **捕获型 `async lambda`**（[`async-closure-env`](../semantic/11-coroutines-and-async.md#async-closure-env)）：普通调用 `f()` 会**拷贝**捕获环境（捕获不可拷贝对象时报错），转移捕获环境请写 **`move(f)()`**！

### 16.5 结构化并发：`TaskGroup`、`MultiThreadExecutor` 与协作式取消

1. **`TaskGroup`**（[`std.task` 任务组](../std/task.md#任务组)）：当子任务数量在运行期动态决定时，用 `TaskGroup` 保证“所有派生子任务在退出作用域前必有归宿”（下例复用 16.3 的 `fetchPart`）：
   ```ink
   from std.collections import List;
   from std.task import JoinHandle, Task, TaskGroup, wait;

   async func runBatch(n: i32) -> Task[i32] {
       var group = TaskGroup();
       var handles = List[JoinHandle[i32]]();
       for (i: i32 in 1..=n) {
           handles.push(group.spawn(fetchPart(i, 5)));
       }
       var total: i32 = 0;
       while (!handles.isEmpty()) {
           var popped = handles.pop();
           var h = popped.take();
           total += await wait(move(h));
       }
       await group.finish(); // 必须完成 finish() 再离开！否则触发运行期陷阱
       return total;
   }
   ```
2. **宿主帧驱动与多线程执行器**（[`std.task`](../std/task.md#多线程执行器与异步同步原语)）：
   - 游戏/GUI 主循环可创建 `LocalExecutor`，用 `exec.start(task)` + 每帧非阻塞 `exec.tick()` 集成。
   - 高并发网络服务可用 M:N 协作式 **`MultiThreadExecutor(workerCount)`**（`spawn` / `blockOn` / `shutdown`），搭配取消安全的 **`std.task.sync`**（`CancellationSource`/`CancellationToken`、`AsyncMutex[T]`、`AsyncSemaphore`、`AsyncNotify`）、**`std.task.channel`**（`asyncChannel`/`asyncOneshot`）以及基于 OS Reactor 的 **`std.net.AsyncTcpListener` / `AsyncTcpStream`**。
   - CPU 密集型同步工作可提交给 **`ThreadPool`**（`pool.submit(fnPtr, input)` 或 `pool.submitClosure(...)`），避免阻塞异步执行器线程。
3. **协作式取消与 4 步清理顺序**（[`async-cleanup`](../semantic/11-coroutines-and-async.md#async-cleanup)）：
   - 取消只在未启动或 `await` 挂起边界生效：第 1 步先排空并等待所有子操作确认停止（避免悬垂回调；撤销不能立即完成时允许保持挂起），随后同步清理当前未完表达式、逐层执行所有已注册的 `defer` 和 `__deinit__`，最后释放帧。
   - **重要边界**：`defer` 和 `__deinit__` 都是严格同步的（禁止 `await`），需要异步关闭连接等逻辑请显式写在正常路径上。

---

## 第三部分：同步与异步生成器（`generator` & `for await`）

### 16.6 同步生成器：`generator func` 与 `Generator[T]`

使用 `generator func` 可以用极其直观的命令式循环写出惰性流，无需手写状态机结构体（详见 [`async-generators`](../semantic/11-coroutines-and-async.md#async-generators)、[`async-yield`](../semantic/11-coroutines-and-async.md#async-yield) 与 [`std.iter`](../std/generator.md#同步生成器)）：

- **返回类型**：`Generator[T]`（`from std.iter import Generator, consume;`），`T` 必须是**可移动的具体运行期值类型**（禁止 `void` 和引用 `&U`）。
- **产出与结束**：用 `yield expr;` 产出元素（禁止裸 `yield;`）；提前结束只能写裸 `return;`（禁止 `return expr;`）。
- **三种消费方式**（注意：`Generator[T]` 自身不实现 `__iter__`，不能直接 `for (x in g)`！）：
  1. `for (x in consume(fib(10)))` / `consume(move(g))`：接管所有权，循环结束自动销毁生成器。
  2. `for (x in g.items())`：借用 `g`，`break` 后只暂停而不销毁，后续调用 `g.next()` 可接着上次断点继续产出！
  3. 手动 `g.next() -> optional[T]`，或 `import std.iter;` 后用 `move(g).intoIter()` 接入第 10 章的惰性 `Iter` 流水线！

```ink
from std.iter import Generator, consume;
from std.io import printlnFmt;

generator func fibonacci(limit: usize) -> Generator[u64] {
    var a: u64 = 0;
    var b: u64 = 1;
    for (_: usize in 0..limit) {
        yield a;
        const next = a + b;
        a = b;
        b = next;
    }
}

func demoGenerator() -> void {
    var g = fibonacci(8);
    // 借用消费前 3 个后 break，生成器状态保留
    var count: i32 = 0;
    for (v in g.items()) {
        printlnFmt("first batch: {}", v);
        count += 1;
        if (count == 3) { break; }
    }
    // 接管剩余元素直到耗尽
    for (v in consume(move(g))) {
        printlnFmt("rest: {}", v);
    }
}
```

### 16.7 异步生成器与 `for await`

把 `async` 与 `generator` 组合（关键字顺序固定为 **`async generator func`**），就可以在产出元素之间自由 `await` 网络、定时器或异步通道，返回 `AsyncGenerator[T]`，并在异步函数中用 **`for await`** 逐项拉取（绝不预取，提前 `break` 立即干净销毁生成器，详见 [`async-for-await`](../semantic/11-coroutines-and-async.md#async-for-await)）：

```ink
from std.iter import AsyncGenerator;
from std.task import Task, run, sleep;
from std.io import printlnFmt;

async generator func ticks(total: i32) -> AsyncGenerator[i32] {
    for (i: i32 in 1..=total) {
        await sleep(5);
        yield i;
    }
}

async func consumeTicks() -> Task[void] {
    // for await 要求右值 AsyncGenerator（若为局部变量 g，须写 move(g)）
    for await (n in ticks(4)) {
        printlnFmt("tick #{}", n);
        if (n == 3) { break; } // 提前退出，绝不触发第 4 次 sleep！
    }
}

func main() -> i32 {
    run(consumeTicks());
    return 0;
}
```

---

## 16.8 常见陷阱速查

| 误区 | 阶段与原因 | 正确做法 |
| --- | --- | --- |
| `_ = mu.lock();` | 告警 `discarded_lock`：守卫在分号处立即释放！ | 绑定到 `const _ = mu.lock();` 或 `var g = mu.lock();` |
| `var t = work(); await t;` | 语义编译错误：`await` 要求 `Task[T]` 右值 | 写 `await move(t)` |
| `await fetch().len()` 期望先 `await` 再取 `.len()` | 优先级误解：`await` 优先级低于 `.` | 加括号 `(await fetch()).len()` |
| 在 `async func` 中持 `MutexGuard` 跨过 `await` | 告警 `suspend_with_lock`（运行期极易死锁） | 在 `await` 前退出临界区释放守卫，或使用 `AsyncMutex` |
| `TaskGroup` 派生子任务后未 `await group.finish()` 就 `return` | 确定性运行期陷阱（Trap） | 所有正常退出路径均须完成 `await group.finish()` |
| 直接写 `for (x in myGen)` 遍历同步生成器 | 语义编译错误：`Generator[T]` 未直接实现 `__iter__` | 写 `for (x in consume(move(myGen)))` 或 `for (x in myGen.items())` |
| 在工作线程创建冷 `Task` 并移回主线程驱动 | 运行期 UB：违反单线程任务的创建线程亲和契约（[`async-execution`](../semantic/11-coroutines-and-async.md#async-execution)） | 在目标执行线程创建任务；若需多线程协作调度，直接在调用侧用 `MultiThreadExecutor.spawn` 提交任务，勿通过 `ThreadPool` 返回冷 `Task` |
| 在 `defer` 或 `__deinit__` 中写 `await close()` | 语义编译错误：`defer`/`__deinit__` 严格同步 | 将异步清理步骤显式放在正常异步控制流中 |

---

## 16.9 动手练习

1. **多线程工作队列**：用 `std.concurrency.channel[i32]` 启动 3 个工作线程，主线程发送 20 个整数任务，工作线程计算平方后通过 `Arc[Mutex[i64]]` 累加结果，最后 `join` 全部线程并验证总和。
2. **结构化并发超时竞赛**：编写一个 `async func`，使用 `TaskGroup` 并发启动 5 个延迟各异的子任务，并在外层套用 `timeout(..., 50)`；尝试故意触发一次超时，用 `defer` 打印日志观察所有在途子任务被自动取消和清理的顺序。
3. **异步数据流管道**：编写一个 `async generator func` 从 `std.task.channel.asyncChannel` 持续读取事件直到通道关闭，再由消费者用 `for await` 汇总统计并配合 `MultiThreadExecutor` 运行。

---

## 规范参考

- [并发内存模型 `basic-memory-model`](../semantic/01-basic-concepts.md#basic-memory-model)、[原子序 `basic-atomic-order`](../semantic/01-basic-concepts.md#basic-atomic-order)、[线程栅栏 `basic-atomic-fence`](../semantic/01-basic-concepts.md#basic-atomic-fence) 与 [锁守卫检查 `drop-guard-checks`](../semantic/04-calls-and-lifecycle.md#drop-guard-checks)
- [异步声明 `async-declaration`](../semantic/11-coroutines-and-async.md#async-declaration)、[`Task[T]`](../semantic/11-coroutines-and-async.md#async-task)、[`await`](../semantic/11-coroutines-and-async.md#async-await)、[帧与借用 `async-frame`](../semantic/11-coroutines-and-async.md#async-frame)、[驱动 `async-execution`](../semantic/11-coroutines-and-async.md#async-execution) 与 [取消清理 `async-cleanup`](../semantic/11-coroutines-and-async.md#async-cleanup)
- [生成器 `async-generators`](../semantic/11-coroutines-and-async.md#async-generators)、[`yield`](../semantic/11-coroutines-and-async.md#async-yield) 与 [`for await`](../semantic/11-coroutines-and-async.md#async-for-await)
- [`std.concurrency` 与 `std.atomic`](../std/memory.md#互斥锁)、[`std.task`](../std/task.md#任务)、[`std.iter`](../std/generator.md#同步生成器) 与 [`std.net` 异步套接字](../std/net_rand_encoding.md#网络通信stdnet)

---

上一章：[第 15 章：内存布局、ABI 与 C/C++ 互操作（FFI）](15-layout-ffi-and-interop.md) ｜ 返回目录：[Ink 循序渐进学习指南](README.md)
