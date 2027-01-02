# std.task

## 任务

```ink
template[T: type]
#[noncopyable]
public struct Task {
    private var frame: *u8;
    private var dispatch: *const u8;

    private func __construct__(&self, frame: *u8, dispatch: *const u8) -> void { /* ... */ }
    public func __move_assign__(&self, other: &Self) -> void { /* ... */ }
    public func __deinit__(&self) -> void { /* ... */ }
}
```

`Task[T]` 独占一次计算。不能拷贝或由用户构造空任务。移动转交拥有权，[移动赋值](../semantic/03-memory-and-ownership.md#mem-move-assign)交换双方持有的任务，原目标随后由右值的所有者清理。析构按[任务终结](../semantic/11-coroutines-and-async.md#async-cleanup)释放所持任务。类型实参、[丢弃检查](../semantic/11-coroutines-and-async.md#async-task)和[句柄布局](../semantic/09-layout-and-ffi.md#layout-task)由语言定义。

将任务交给 [`await`](../semantic/11-coroutines-and-async.md#async-await)、执行器或组合器时只消费一次。没有共享结果或隐式后台启动。调用异步函数和普通函数转交任务的区别见 [`async-call`](../semantic/11-coroutines-and-async.md#async-call)。

## 本地执行器

```ink
template[T: type]
public func run(task: Task[T]) -> T { /* ... */ }

public enum RunState {
    case Pending, Completed, Cancelled;
}

#[noncopyable]
public struct LocalExecutor {
    public func __construct__(&self) -> void { /* ... */ }

    template[T: type]
    public func run(&self, task: Task[T]) -> T { /* ... */ }

    public func start(&self, task: Task[void]) -> void { /* ... */ }
    public func tick(&self) -> RunState { /* ... */ }
    public func requestCancel(&self) -> void { /* ... */ }
    public func __deinit__(&self) -> void { /* ... */ }
}
```

`LocalExecutor` 在创建线程驱动一棵任务树。每次只接管一个根，初始为空闲。并发子任务可用 [`join`](#并发等待) 组织。驱动、通知及线程要求见 [`async-execution`](../semantic/11-coroutines-and-async.md#async-execution)。

- **同步入口**。空闲执行器的 `run` 接管根，驱动到正常完成并返回结果，随后恢复空闲。它可在无就绪任务时等待事件。此入口不接受外部取消请求。若根因内部等待传播取消，完成清理并恢复空闲后触发运行期陷阱，不能伪造返回值。顶层 `run` 使用一个局部执行器。无结果的根按 [`type-void`](../semantic/02-types-and-conversions.md#type-void) 调用。
- **宿主驱动**。在空闲时用 `start` 交入一个无结果根，最早在下一次 `tick` 执行。每次 `tick` 只推进这一轮就绪的工作，不阻塞等候未来事件。工作未终结返回 `Pending`。根[完成清理](../semantic/11-coroutines-and-async.md#async-cleanup)后返回 `Completed` 或 `Cancelled` 并恢复空闲。宿主可以在两次 `tick` 之间运行自己的事件循环。
- **停止**。`requestCancel` 请求取消由 `start` 提交的根，可重复请求。此后仍须驱动到终态。析构时若该根仍在，执行器请求取消并同步驱动收尾直到可以释放。等待外部确认可能阻塞，依赖宿主事件的程序应先在事件循环内完成收尾。
- **批次边界**。派发本轮普通就绪项之前，先把已生效的根取消传至受影响的整棵子树。即使组成员已排入本轮，尚未启动的成员也不能先执行普通业务。运行中的代码仍按 [`async-cleanup`](../semantic/11-coroutines-and-async.md#async-cleanup) 到达协作边界。
- 同一执行器不得重入。非空闲时再次提交、没有宿主根时调用 `tick` 或 `requestCancel`，以及驱动中重入均触发运行期陷阱。

## 让出与定时等待

```ink
public func yieldNow() -> Task[void] { /* ... */ }
public func sleep(duration: Duration) -> Task[void] { /* ... */ }
public func sleep(milliseconds: u64) -> Task[void] { /* ... */ }
public func sleepMillis(milliseconds: u64) -> Task[void] { /* ... */ }
public func sleepDuration(duration: Duration) -> Task[void] { /* ... */ }
public func sleepUntil(deadline: Instant) -> Task[void] { /* ... */ }

public enum MissedTickBehavior {
    case Burst, Delay, Skip;
}

public struct Interval {
    public static func every(period: Duration) -> Self { /* ... */ }
    public func period(&const self) -> Duration { /* ... */ }
    public func missedTickBehavior(&const self) -> MissedTickBehavior { /* ... */ }
    public func setMissedTickBehavior(&self, behavior: MissedTickBehavior) -> void { /* ... */ }
    public func reset(&self) -> void { /* ... */ }
    public async func tick(&self) -> Task[void] { /* ... */ }
}

#[repr("C")]
public struct IoReadyResult {
    public var revents: u32;
    public var osErr: i32;
}

// 由 OS I/O Reactor（WSAPoll / epoll / kqueue）驱动的非阻塞套接字就绪等待任务（events: 1 = 读，2 = 写）
public func waitIoReady(sock: i64, events: u32) -> Task[IoReadyResult] { /* ... */ }
```

`yieldNow()` 的首次驱动让出当前轮，下一轮才可正常完成。它不保证某个特定任务在此期间运行。`sleep`、`sleepUntil` 与 `Interval.tick` 按纳秒精度单调时钟计时（支持 `Duration` 与毫秒重载），计时到期只使任务就绪，实际恢复取决于[执行器](#本地执行器)的下一次驱动。零时长允许立即完成。`Interval.every` 传入零周期触发契约陷阱；`Interval.tick` 仅在实际驱动完成后才推进下一次触发时刻（销毁未启动的冷任务不推进周期），支持 `Burst`/`Delay`/`Skip` 错拍策略。`waitIoReady` 将套接字就绪关注注册到执行器关联的 OS I/O Reactor，在无阻塞轮询的前提下唤醒任务。

## 异步 I/O 协议与辅助函数

`std.task` 定义标准库唯一的规范异步流接口 `AsyncReader`/`AsyncWriter`（[`std.net`](net_rand_encoding.md#网络通信stdnet) 直接重导出）以及基于它们的通用读写复制函数：

```ink
public interface AsyncReader {
    func read(&self, buf: mut_slice[u8]) -> Task[Result[usize, IoError]];
}

public interface AsyncWriter {
    func write(&self, buf: slice[u8]) -> Task[Result[usize, IoError]];
    func flush(&self) -> Task[Result[tuple[], IoError]];
}

template[R: type] where (R is AsyncReader)
public async func asyncReadExact(reader: &R, buf: mut_slice[u8]) -> Task[Result[tuple[], IoError]] { /* ... */ }

template[W: type] where (W is AsyncWriter)
public async func asyncWriteAll(writer: &W, buf: slice[u8]) -> Task[Result[tuple[], IoError]] { /* ... */ }

template[R: type, W: type] where (R is AsyncReader && W is AsyncWriter)
public async func asyncCopy(reader: &R, writer: &W) -> Task[Result[u64, IoError]] { /* ... */ }
```

## 并发等待

```ink
template[Ts: type...]
public func join(tasks: Task[Ts]...) -> Task[tuple[(comptime if (Ts == void) tuple[] else Ts)...]] { /* ... */ }
```

`join` 接管所有实参。首次驱动时依实参顺序尝试推进每项，一项挂起不阻止后续项启动。各项可交错执行，全部正常完成后按实参顺序交付元组。无结果项在原位置贡献 [`()`](../semantic/02-types-and-conversions.md#type-void)，空包直接产生空元组。引用项直接成为对应的[引用分量](../semantic/02-types-and-conversions.md#type-builtin-compound)，不拷贝所借对象。参数包的匹配与逐项展开见 [`gen-deduction`](../semantic/07-generics.md#gen-deduction) 和 [`gen-packs-and-value-params`](../semantic/07-generics.md#gen-packs-and-value-params)。

若组合被取消或任一子任务取消，按[取消路径](../semantic/11-coroutines-and-async.md#async-cleanup)收尾整个组合，不交付部分元组。各项停止后，已取得且尚未交付的结果按完成初始化的逆序清理。业务错误作为值时也占据对应分量。

```ink
from std.task import Task, join, run, sleep, yieldNow;

async func answer() -> Task[i32] {
    await yieldNow();
    return 42;
}

async func application() -> Task[i32] {
    const (value, _) = await join(answer(), sleep(10));
    return value;
}

func main() -> i32 { return run(application()); }
```

## 任务组

```ink
#[noncopyable, nonmovable]
public struct TaskGroup {
    public func __construct__(&self) -> void { /* ... */ }

    template[T: type]
    public func spawn(&self, task: Task[T]) -> JoinHandle[T] { /* ... */ }

    public func requestCancel(&self) -> void { /* ... */ }
    public func finish(&self) -> Task[void] { /* ... */ }
    public func __deinit__(&self) -> void { /* ... */ }
}

template[T: type]
#[noncopyable]
public struct JoinHandle {
    public func requestCancel(&self) -> void { /* ... */ }
    public func wait(self) -> Task[T] { /* ... */ }
    public func __deinit__(&self) -> void { /* ... */ }
}

template[T: type]
public func wait(handle: JoinHandle[T]) -> Task[T] { /* ... */ }

// 作用域化任务组辅助：运行 body 后自动 await group.finish()
template[R: type] where (R == void || (isMovable(R) && !typeInfo(R).isComptimeOnly))
public async func withTaskGroup(body: func(&TaskGroup) -> Task[R]) -> Task[R] { /* ... */ }
```

`TaskGroup` 属于创建它的[异步体](../semantic/11-coroutines-and-async.md#async-execution)本次执行，在该体受驱动时创建和操作，可经同步辅助函数调用。组内工作仍由同一执行器调度。[异步生成器](generator.md#异步生成器)每次取项分别划分这个边界。组不跨执行器，也没有脱离任务树的启动入口。

| 操作 | 效果 |
| --- | --- |
| `group.spawn(task)` | 开放的组接管任务并排队，立即交付独占句柄。当前代码继续执行，任务最早在后续调度轮次受驱动 |
| `handle.requestCancel()` | 仅请求停止该子任务。对已结束项无效果 |
| `wait(move(handle))` | 消费句柄，得到一次性等待任务。首次驱动时若子项已终结则直接接收结果或传播取消，否则等待。取消已启动的等待也会请求子项取消并等其终结 |
| `group.requestCancel()` | 关闭提交入口并向全组请求取消。重复请求无额外效果 |
| `await group.finish()` | 由所属异步体直接等待。首次驱动时关闭提交入口，等待全部子项终结后解除登记。已取消的成员也计入终结，主动收组可正常返回。若所属体本身被取消则走[父任务取消路径](../semantic/11-coroutines-and-async.md#async-cleanup) |

丢弃句柄或冷的 `wait` 只放弃接收资格，成员仍属于组。接收资格随句柄或等待任务保留到消费或放弃，可在组完成后取得已保存的结果。无人接收的结果在终结和放弃两者都发生时清理一次。[引用结果](../semantic/11-coroutines-and-async.md#async-result-storage)仍借用原目标。

首次提交时组向所属体登记。正常路径须在退出前完成 `finish`。未提交过的空组可直接销毁，也可等待 `finish` 正常关闭。单独销毁未启动的 `finish` 任务不改变组状态。同一次收尾可以挂起和恢复多次。以下违约均触发运行期陷阱。

- 登记尚未解除就销毁组、让所属体正常结束或交付生成器元素。
- 关闭后再提交，或在一次收尾已经启动后另行启动第二次收尾。
- 在所属驱动上下文之外创建或操作组，或在所属体已进入取消清理后启动新工作。已解除登记的组可以随所属帧同步销毁。

取消所属体时遵循[登记组撤销顺序](../semantic/11-coroutines-and-async.md#async-cleanup)。此保证不延长先前已经退出的内层作用域，传给子项的[借用](../semantic/11-coroutines-and-async.md#async-frame)须覆盖其实际访问。

```ink
from std.task import Task, TaskGroup, wait, yieldNow;

async func load() -> Task[i32] {
    await yieldNow();
    return 42;
}

async func prepare() -> Task[i32] {
    var group = TaskGroup();
    var h = group.spawn(load());
    await yieldNow();
    const n = await wait(move(h));
    await group.finish();
    return n;
}
```

若只需停止组内工作，可在 `spawn` 后放弃句柄并执行 `group.requestCancel(); await group.finish();`。若改为等待已被取消的单项，`await wait(move(h))` 会按[直接等待的取消规则](../semantic/11-coroutines-and-async.md#async-cleanup)退出当前任务，后面的普通语句不再执行。

## 竞争等待

```ink
template[T: type, Ts: type...] where ((Ts == T)...)
public func race(first: Task[T], rest: Task[Ts]...) -> Task[RaceResult[T]] { /* ... */ }

template[T: type]
#[noncopyable]
public struct RaceResult {
    public const index: usize;
    public func take(self) -> T { /* ... */ }
    public func __deinit__(&self) -> void { /* ... */ }
}

// 异构二路竞争等待（void 分支归一化为 tuple[]）
template[A: type, B: type]
public struct Either { /* first, second, isFirst, isSecond, first(&const), second(&const), takeFirst, takeSecond, intoFirst, intoSecond */ }

template[A: type, B: type]
public async func select2(first: Task[A], second: Task[B]) -> Task[Either[(comptime if (A == void) tuple[] else A), (comptime if (B == void) tuple[] else B)]] { /* ... */ }
```

`race` 接管至少一个任务，全部[结果类型](../semantic/11-coroutines-and-async.md#async-task)相同，按 [`where` 的包展开](../semantic/07-generics.md#gen-packs-and-value-params)检查。首次驱动和每轮推进时按实参位置依次尝试就绪项，第一个被观察到正常完成的分支胜出，同轮并列时位置靠前者优先。业务错误值同样可以胜出。只结束于取消的成员退出竞争，全部取消时组合也取消。

选出胜者即停止启动新分支。未启动项按[冷任务销毁](../semantic/11-coroutines-and-async.md#async-cleanup)，向其余在途项同时请求取消，等全部停止访问后清理未交付结果，再交付胜者。撤销期间其他分支正常完成也不能替换胜者。若组合自身在结果交付前被取消，胜者也由组合清理，向外传播取消。已发生的副作用不回滚。

`index` 从零起算。用 `move(result).take()` 消费结果取得 `T`。交付形式见[结果存储](../semantic/11-coroutines-and-async.md#async-result-storage)。未取出的拥有值随包装对象清理。下节的 `take` 使用同一交付方式。

## 超时

```ink
template[T: type]
public func timeout(task: Task[T], duration: Duration) -> Task[TimeoutResult[T]] { /* ... */ }
template[T: type]
public func timeout(task: Task[T], milliseconds: u64) -> Task[TimeoutResult[T]] { /* ... */ }
template[T: type]
public func timeoutMillis(task: Task[T], milliseconds: u64) -> Task[TimeoutResult[T]] { /* ... */ }
template[T: type]
public func timeoutDuration(task: Task[T], duration: Duration) -> Task[TimeoutResult[T]] { /* ... */ }

template[T: type]
#[noncopyable]
public struct TimeoutResult {
    public func timedOut(&const self) -> bool { /* ... */ }
    public func take(self) -> T { /* ... */ }
    public func __deinit__(&self) -> void { /* ... */ }
}
```

首次驱动时按[定时等待](#让出与定时等待)开始计时，业务分支与定时分支按[竞争等待](#竞争等待)的顺序和收尾规则处理，业务分支排在前面。这里按组合器观察终态的顺序裁决。业务在计时胜出前报告取消时组合取消，这是对普通竞争中取消分支退出竞争的特例。计时胜出后才观察到的业务取消只完成收尾，不能改变胜者，即使业务内部更早已请求取消。计时先胜出时 `timedOut()` 为真，此时调用 `take` 触发运行期陷阱。业务正常完成时该标志为假，即使业务返回的可选值为空。外层取消沿[取消路径](../semantic/11-coroutines-and-async.md#async-cleanup)传播。

超时限制等待正常结果的时间，不抢占代码，也不保证在截止时刻交还控制。例如 `timeout(readInto(buffer), 100)` 在第 100 毫秒选中定时分支，若读操作在第 135 毫秒才确认停止访问，调用者最早在此后取得超时结果。

```ink
from std.task import Task, race, sleep, timeout;

async func choose() -> Task[usize] {
    var result = await race(sleep(0), sleep(10));
    const winner = result.index;
    move(result).take();  // void
    var limit = await timeout(sleep(0), 0);
    if (!limit.timedOut()) {
        move(limit).take();
    }
    return winner;
}
```

## 回调适配

```ink
template[T: type]
public func fromCallback(
    start: func(CompletionSource[T]) -> func() -> void
) -> Task[T] { /* ... */ }

template[T: type]
public struct CompletionSource {
    public func __copy__(&const self) -> Self { /* ... */ }
    public func __deinit__(&self) -> void { /* ... */ }

    comptime if (T == void) ${
        public func complete(&const self) -> bool { /* ... */ }
    } else ${
        // 当 T 可移动且非引用时，发布成功返回无值，已被完成或取消时将未消费的 value 归还调用者。
        public func tryComplete(&const self, value: T) -> optional[T] { /* ... */ }
        public func complete(&const self, value: T) -> bool { /* ... */ }
    }

    public func confirmStopped(&const self) -> void { /* ... */ }
}
```

`fromCallback` 接管[注册函数](../semantic/04-calls-and-lifecycle.md#closure-fn-value)，首次驱动时在所属线程调用一次 `start`。它取得可拷贝的完成通知端，注册外部事件并返回一个无参撤销函数。通知端只能由此入口取得，副本共享同一项操作，外部事件须按值留存副本。未启动销毁不注册、不撤销。`start` 可以在返回前同步完成。

- `complete` 尝试发布正常结果并返回是否由本次调用成功发布（同时确认外部操作不会再访问借入存储）；`tryComplete` 在未能发布时将未消费的值返还调用者以支持取消安全接力。调用后只可继续使用独立留存的通知端。返回值、引用和无值完成遵守[结果交付](../semantic/11-coroutines-and-async.md#async-result-storage)。
- 若取消先在驱动边界生效，且仍需停止确认，所属线程调用撤销函数一次。停止访问后用 `confirmStopped` 确认，此时到达的正常完成也可作为停止确认，结果被清理。只注销通知或丢弃通知端不算确认。正常完成先被接收时不再调用撤销函数。
- 只有已请求撤销的操作接受停止确认。晚到、重复的通知不改变终态。`complete` 按 [`call-arg-syntax`](../semantic/04-calls-and-lifecycle.md#call-arg-syntax) 接管按值实参。正常接收的值进入结果槽，撤销后首次作为停止确认接收的值由所属线程收尾。关闭后提交或重复提交而未被接收的值由 `complete` 在通知线程按形参退出规则销毁，调用者只须保证该线程允许清理。引用结果不析构所指对象，`void` 没有值要清理。允许从其他线程发布，调用者须满足[跨线程交付](#后台工作)的约束。发生通知不直接恢复用户代码。既未完成也未确认停止的操作可以一直挂起。

以下注册函数在返回撤销函数前完成。`run` 可以直接取得 `7`，无需调用撤销函数。

```ink
from std.task import CompletionSource, fromCallback, run;

func immediate() -> i32 {
    return run(fromCallback[i32](
        lambda(done: CompletionSource[i32]) -> func() -> void {
            _ = done.complete(7);
            return lambda() -> void {};
        }
    ));
}
```

## 后台工作

```ink
#[noncopyable]
public struct ThreadPool {
    public func __construct__(&self, workers: usize = 0) -> void { /* ... */ }

    template[A: type, R: type] where (isMovable(A))
    public func submit(&const self, entry: func_ptr(A) -> R, input: A) -> Task[R] { /* ... */ }

    template[R: type] where (!typeInfo(R).isComptimeOnly)
    public func submitClosure(&const self, job: func() -> R) -> Task[R] { /* ... */ }

    public func shutdown(&self) -> void { /* ... */ }
    public func __deinit__(&self) -> void { /* ... */ }
}
```

`ThreadPool` 使用指定数量的工作线程（`workers == 0` 时按 `std.platform.cpuCount()` 自动取值，至少 1）。`submit` 与 `submitClosure` 接受 `&const self` 以便经由 `Arc[ThreadPool]` 跨任务共享，对已关闭池或 `entry == nullptr` 立即触发运行期陷阱，接管输入并保留池的使用权，首次驱动才排队；`shutdown()` 释放池句柄。池句柄释放不使已交付的任务失效。工作线程取出输入，按值调用同步入口一次，将结果交回[所属执行器](../semantic/11-coroutines-and-async.md#async-execution)。多项输入可用元组。等待期间所属执行器仍可推进其他任务。

- **取消**。尚未开始调用时可撤回，已经进入同步入口则等待它返回，按[取消清理](../semantic/11-coroutines-and-async.md#async-cleanup)处理未交付结果。没有强制中断线程的操作。
- **跨线程交付**。调用者负责保证入口、输入、结果及其间接依赖允许在相应线程访问、转移和清理。跨线程通知端同样适用。移出成功不能证明线程安全。违反[线程归属](../semantic/11-coroutines-and-async.md#async-execution)、[借用寿命](../semantic/03-memory-and-ownership.md#escape-ub-contract)和[并发内存模型](../semantic/01-basic-concepts.md#basic-memory-model)的行为由对应规则判定。不对普通类型递归推导跨线程能力。

例如，同步入口 `func_ptr(i32) -> Task[i32]` 在工作线程新建并返回冷任务，`submit` 的结果类型是 `Task[Task[i32]]`。同步调用在取得内层句柄时就已返回，不会自动驱动它。若由提交线程驱动或销毁内层任务，即使只是取消后清理未交付的句柄，也违反 [`async-execution`](../semantic/11-coroutines-and-async.md#async-execution)。

```ink
from std.task import Task, ThreadPool;

func square(x: i32) -> i32 { return x * x; }

async func calculate(pool: &ThreadPool) -> Task[i32] {
    const entry: func_ptr(i32) -> i32 = square;
    return await pool.submit(entry, 6);  // 36
}
```

## 多线程执行器与异步同步原语

`std.task` 提供协作式 M:N 多线程执行器 `MultiThreadExecutor` 与跨线程任务句柄 `MtJoinHandle[T]`，并按无环子模块组织取消安全的异步同步原语（`std.task.sync`）与异步通道（`std.task.channel`）：

```ink
// std.task — 协作式 M:N 多线程执行器（工作线程共享运行队列 + 共享定时堆 + 共享 OS I/O Reactor）
template[T: type]
#[noncopyable]
public struct MtJoinHandle {
    public func requestCancel(&const self) -> void { /* ... */ }
    public func wait(self) -> Task[T] { /* ... */ }
    public func join(self) -> /* bool (当 T == void) | optional[T] (非引用 T) */ { /* ... */ }
}

#[noncopyable]
public struct MultiThreadExecutor {
    public func __construct__(&self, workerCount: usize = 0) -> void { /* ... */ }
    public func workerCount(&const self) -> usize { /* ... */ }
    template[T: type] public func spawn(&const self, task: Task[T]) -> MtJoinHandle[T] { /* ... */ }
    template[T: type] public func blockOn(&const self, task: Task[T]) -> T { /* ... */ }
    public func shutdown(&self) -> void { /* ... */ }
}

// std.task.sync — 取消安全等待队列、取消令牌与异步同步原语
#[noncopyable] public struct DeferAction { /* noop, disarm */ }
template[T: type] #[noncopyable] public struct WaitQueue { /* push, removeById, popFront, drainAll, isEmpty */ }

public struct CancellationToken {
    public func isCancelled(&const self) -> bool { /* ... */ }
    public func cancelled(&const self) -> Task[void] { /* ... */ }
    public func clone(&const self) -> Self { /* ... */ }
}

public struct CancellationSource {
    public func __construct__(&self) -> void { /* ... */ }
    public func token(&const self) -> CancellationToken { /* ... */ }
    public func isCancelled(&const self) -> bool { /* ... */ }
    public func cancel(&const self) -> void { /* ... */ }
    public func clone(&const self) -> Self { /* ... */ }
}

public struct AsyncNotify { /* notifyOne, notifyAll, notified() -> Task[void], clone */ }
#[noncopyable] public struct AsyncSemaphorePermit { /* release(self) */ }
public struct AsyncSemaphore { /* acquire() -> Task[AsyncSemaphorePermit], tryAcquire, available, clone */ }
template[T: type] where (isMovable(T)) #[noncopyable]
public struct AsyncMutexGuard { /* get, getMut, __deref__ */ }
template[T: type] where (isMovable(T))
public struct AsyncMutex { /* lock() -> Task[AsyncMutexGuard[T]], tryLock, clone */ }
template[T: type] where (isMovable(T)) #[noncopyable]
public struct AsyncRwLockReadGuard { /* get, __deref__ */ }
template[T: type] where (isMovable(T)) #[noncopyable]
public struct AsyncRwLockWriteGuard { /* get, getMut, __deref__ */ }
template[T: type] where (isMovable(T))
public struct AsyncRwLock { /* read() -> Task[AsyncRwLockReadGuard[T]], tryRead, write() -> Task[AsyncRwLockWriteGuard[T]], tryWrite, clone */ }
public struct AsyncBarrier { /* wait() -> Task[bool], clone */ }
template[T: type] where (isMovable(T) && !typeInfo(T).isComptimeOnly)
public struct AsyncOnceCell { /* isInitialized, get, set, getOrInit(func() -> Task[T]) -> Task[*const T], clone */ }

// std.task.channel — 取消安全 MPMC 异步通道与一次性单次消费异步通道
template[T: type] where (isMovable(T))
public func asyncChannel(capacity: usize = 0) -> tuple[AsyncSender[T], AsyncReceiver[T]] { /* ... */ }
template[T: type] where (isMovable(T))
public func unboundedAsyncChannel() -> tuple[AsyncSender[T], AsyncReceiver[T]] { /* ... */ }
template[T: type] where (isMovable(T))
public func boundedAsyncChannel(capacity: usize) -> tuple[AsyncSender[T], AsyncReceiver[T]] { /* ... */ } // capacity == 0 触发契约陷阱
template[T: type] where (isMovable(T))
public func asyncOneshot() -> tuple[AsyncOneshotSender[T], AsyncOneshotReceiver[T]] { /* ... */ }
```

`AsyncNotify`、`AsyncSemaphore`、`AsyncMutex[T]`、`AsyncRwLock[T]`、`AsyncBarrier`、`AsyncOnceCell[T]` 与 `asyncChannel` 均为取消安全实现：`AsyncNotify.notified()` 仅在任务首次受驱动时消费存储许可（销毁冷任务不丢失许可），`notifyAll()` 通过 `SeqCst` 栅栏防止广播唤醒丢失；在取消与唤醒并发交错时，`DeferAction` 与 `CompletionSource.tryComplete` 会将未交付的许可或唤醒令牌接力给下一个等待者或归还状态中，不丢失唤醒也不泄露许可。`AsyncMutex.tryLock` 返回的守卫同样参与静态[守卫丢弃与跨挂起检查](../semantic/04-calls-and-lifecycle.md#drop-guard-checks)。`AsyncOneshotSender[T]` 与 `AsyncOneshotReceiver[T]` 不可拷贝，`send(self, value: T) -> bool` 与 `recv(self) -> Task[optional[T]]` 按值消费句柄以保证单次消费契约。
