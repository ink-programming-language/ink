// std.task — Task handle, LocalExecutor, cooperative M:N MultiThreadExecutor & MtJoinHandle, combinators, nanosecond Duration/Instant timers, OS I/O reactor wait, CompletionSource/fromCallback, and ThreadPool.
// Async synchronization primitives live in std.task.sync; async channels & oneshot live in std.task.channel.

from std.core import Result, trapContractAssertion;
from std.io import IoError, IoErrorKind;
from std.platform import cpuCount;
from std.time import Duration, Instant;

// ============================================================================
// Runtime C ABI bindings
// ============================================================================

private using NativeAction = #[abi("C")] func(*u8) -> void;

#[abi("C"), linkImport("__ink_task_destroy")]
private func rtTaskDestroy(frame: *u8, dispatch: *const u8) -> void;

#[abi("C"), linkImport("__ink_executor_create")]
private func rtExecutorCreate() -> *u8;

#[abi("C"), linkImport("__ink_executor_destroy")]
private func rtExecutorDestroy(exec: *u8) -> void;

#[abi("C"), linkImport("__ink_executor_run")]
private func rtExecutorRun(exec: *u8, frame: *u8, dispatch: *const u8, out: *u8) -> void;

#[abi("C"), linkImport("__ink_executor_start")]
private func rtExecutorStart(exec: *u8, frame: *u8, dispatch: *const u8) -> void;

#[abi("C"), linkImport("__ink_executor_tick")]
private func rtExecutorTick(exec: *u8) -> u8;

#[abi("C"), linkImport("__ink_executor_request_cancel")]
private func rtExecutorRequestCancel(exec: *u8) -> void;

#[abi("C"), linkImport("__ink_mt_executor_create")]
private func rtMtExecutorCreate(workers: usize) -> *u8;

#[abi("C"), linkImport("__ink_mt_executor_shutdown")]
private func rtMtExecutorShutdown(exec: *u8) -> void;

#[abi("C"), linkImport("__ink_mt_executor_destroy")]
private func rtMtExecutorDestroy(exec: *u8) -> void;

#[abi("C"), linkImport("__ink_mt_executor_spawn")]
private func rtMtExecutorSpawn(exec: *u8, frame: *u8, dispatch: *const u8, resSize: usize, resAlign: usize, resDrop: NativeAction) -> *u8;

#[abi("C"), linkImport("__ink_mt_executor_block_on")]
private func rtMtExecutorBlockOn(exec: *u8, frame: *u8, dispatch: *const u8, out: *u8) -> void;

#[abi("C"), linkImport("__ink_mt_handle_request_cancel")]
private func rtMtHandleRequestCancel(handle: *u8) -> void;

#[abi("C"), linkImport("__ink_mt_handle_join")]
private func rtMtHandleJoin(handle: *u8, out: *u8) -> u8;

#[abi("C"), linkImport("__ink_mt_handle_wait_create")]
private func rtMtHandleWaitCreate(handle: *u8, outFrame: **u8, outDispatch: **const u8) -> void;

#[abi("C"), linkImport("__ink_mt_handle_destroy")]
private func rtMtHandleDestroy(handle: *u8) -> void;

#[abi("C"), linkImport("__ink_yield_now_create")]
private func rtYieldNowCreate(outFrame: **u8, outDispatch: **const u8) -> void;

#[abi("C"), linkImport("__ink_sleep_ns_create")]
private func rtSleepNsCreate(nanos: u64, outFrame: **u8, outDispatch: **const u8) -> void;

#[abi("C"), linkImport("__ink_sleep_until_ns_create")]
private func rtSleepUntilNsCreate(deadlineNs: u64, outFrame: **u8, outDispatch: **const u8) -> void;

#[abi("C"), linkImport("__ink_net_wait_ready_create")]
private func rtNetWaitReadyCreate(sock: i64, events: u32, outFrame: **u8, outDispatch: **const u8) -> void;

#[abi("C"), linkImport("__ink_group_create")]
private func rtGroupCreate() -> *u8;

#[abi("C"), linkImport("__ink_group_destroy")]
private func rtGroupDestroy(group: *u8) -> void;

#[abi("C"), linkImport("__ink_group_spawn")]
private func rtGroupSpawn(group: *u8, frame: *u8, dispatch: *const u8, resSize: usize, resAlign: usize, resDrop: NativeAction) -> *u8;

#[abi("C"), linkImport("__ink_group_request_cancel")]
private func rtGroupRequestCancel(group: *u8) -> void;

#[abi("C"), linkImport("__ink_group_finish_create")]
private func rtGroupFinishCreate(group: *u8, outFrame: **u8, outDispatch: **const u8) -> void;

#[abi("C"), linkImport("__ink_join_handle_request_cancel")]
private func rtJoinHandleRequestCancel(handle: *u8) -> void;

#[abi("C"), linkImport("__ink_join_handle_destroy")]
private func rtJoinHandleDestroy(handle: *u8) -> void;

#[abi("C"), linkImport("__ink_join_handle_wait_create")]
private func rtJoinHandleWaitCreate(handle: *u8, outFrame: **u8, outDispatch: **const u8) -> void;

#[abi("C"), linkImport("__ink_combine_create")]
private func rtCombineCreate(race: u8, capacity: usize, outFrame: **u8, outDispatch: **const u8) -> void;

#[abi("C"), linkImport("__ink_combine_add")]
private func rtCombineAdd(state: *u8, frame: *u8, dispatch: *const u8, size: usize, align: usize, drop: NativeAction) -> void;

#[abi("C"), linkImport("__ink_join_take_next")]
private func rtJoinTakeNext(state: *u8) -> *u8;

#[abi("C"), linkImport("__ink_join_release")]
private func rtJoinRelease(state: *u8) -> void;

#[abi("C"), linkImport("__ink_timeout_ns_create")]
private func rtTimeoutNsCreate(frame: *u8, dispatch: *const u8, nanos: u64, resSize: usize, resAlign: usize, resDrop: NativeAction, outFrame: **u8, outDispatch: **const u8) -> void;

#[abi("C"), linkImport("__ink_completion_source_retain")]
private func rtCompletionRetain(state: *u8) -> *u8;

#[abi("C"), linkImport("__ink_completion_source_release")]
private func rtCompletionRelease(state: *u8) -> void;

#[abi("C"), linkImport("__ink_completion_source_try_acquire_publish")]
private func rtCompletionTryAcquire(state: *u8, outSlot: **u8) -> u8;

#[abi("C"), linkImport("__ink_completion_source_finish_publish")]
private func rtCompletionFinishPublish(state: *u8) -> void;

#[abi("C"), linkImport("__ink_completion_source_confirm_stopped")]
private func rtCompletionConfirmStopped(state: *u8) -> void;

#[abi("C"), linkImport("__ink_callback_task_create")]
private func rtCallbackTaskCreate(context: *u8, start: #[abi("C")] func(*u8, *u8, **u8, *NativeAction, *NativeAction) -> void, drop: NativeAction, size: usize, align: usize, resultDrop: NativeAction, outFrame: **u8, outDispatch: **const u8) -> void;

#[abi("C"), linkImport("__ink_threadpool_submit_create")]
private func rtThreadPoolSubmit(pool: *u8, input: *u8, inputSize: usize, inputAlign: usize, inputDrop: NativeAction, size: usize, align: usize, resultDrop: NativeAction, invoke: #[abi("C")] func(*u8, *u8) -> void, outFrame: **u8, outDispatch: **const u8) -> void;

#[abi("C"), linkImport("__ink_threadpool_create")]
private func rtThreadPoolCreate(workers: usize) -> *u8;

#[abi("C"), linkImport("__ink_threadpool_destroy")]
private func rtThreadPoolDestroy(pool: *u8) -> void;

private comptime const RunStateCompleted: u8 = 1;
private comptime const RunStateCancelled: u8 = 2;

// ============================================================================
// Private slot layout helpers
// ============================================================================

template[T: type]
private comptime func isRefType() -> bool {
    comptime const kind = typeInfo(T).kind;
    return kind == TypeKind.Ref || kind == TypeKind.ConstRef;
}

template[T: type]
private union ResultSlot {
    var empty: u8 = 0;
    var value: T;
}

private struct SlotLayout {
    public var size: usize;
    public var align: usize;
    public var drop: NativeAction;

    public func __construct__(&self, size: usize, align: usize, drop: NativeAction) -> void {
        self.size = size;
        self.align = align;
        self.drop = drop;
    }
}

template[T: type]
#[abi("C")]
private func dropSlot(slot: *u8) -> void {
    (*ptrCast[*T](slot)).__deinit__();
}

template[T: type]
private func slotLayout() -> SlotLayout {
    comptime if (T == void) ${
        return SlotLayout(0, 1, nullptr);
    } elif (isRefType[T]()) ${
        comptime const size: usize = typeInfo(tuple[T]).size.value();
        comptime const align: usize = typeInfo(tuple[T]).align.value();
        return SlotLayout(size, align, nullptr);
    } else ${
        comptime const size: usize = typeInfo(T).size.value();
        comptime const align: usize = typeInfo(T).align.value();
        comptime if (isUnmanaged(T)) ${
            return SlotLayout(size, align, nullptr);
        } else ${
            return SlotLayout(size, align, dropSlot[T]);
        }
    }
}

template[T: type]
#[allow(manual_move)]
private func takeSlot(slot: *u8) -> T {
    comptime if (isRefType[T]()) ${
        var binding = takeSlot[tuple[T]](slot);
        return binding[0];
    } else ${
        const box = ptrCast[*tuple[T]](slot);
        var value = move(*box)[0];
        freeBuffer[T](mut_slice[T].fromRawParts(ptrCast[*T](slot), 1));
        return value;
    }
}

// ============================================================================
// Task[T] — Well-known coroutine handle bound by compiler sema
// ============================================================================

template[T: type]
#[noncopyable]
public struct Task {
    private var frame: *u8;
    private var dispatch: *const u8;

    private func __construct__(&self, frame: *u8, dispatch: *const u8) -> void {
        self.frame = frame;
        self.dispatch = dispatch;
    }

    private func intoRawParts(&self) -> tuple[*u8, *const u8] {
        const f = self.frame;
        const d = self.dispatch;
        self.frame = nullptr;
        self.dispatch = nullptr;
        return (f, d);
    }

    public func __move_assign__(&self, other: &Self) -> void {
        swap(self.frame, other.frame);
        swap(self.dispatch, other.dispatch);
    }

    public func __deinit__(&self) -> void {
        if (self.frame != nullptr && self.dispatch != nullptr) {
            rtTaskDestroy(self.frame, self.dispatch);
            self.frame = nullptr;
            self.dispatch = nullptr;
        }
    }
}

// ============================================================================
// LocalExecutor & run[T]
// ============================================================================

template[T: type]
public func run(task: Task[T]) -> T {
    var exec = LocalExecutor();
    return exec.run[T](move(task));
}

public enum RunState {
    case Pending, Completed, Cancelled;
}

#[noncopyable]
public struct LocalExecutor {
    private var state: *u8;

    public func __construct__(&self) -> void {
        self.state = rtExecutorCreate();
    }

    template[T: type]
    public func run(&self, task: Task[T]) -> T {
        const (f, d) = task.intoRawParts();
        comptime if (T == void) ${
            rtExecutorRun(self.state, f, d, nullptr);
            return;
        } elif (isRefType[T]()) ${
            var out = ResultSlot[tuple[T]]();
            rtExecutorRun(self.state, f, d, ptrCast[*u8](addrOf(out.value)));
            return out.value[0];
        } else ${
            var out = ResultSlot[T]();
            rtExecutorRun(self.state, f, d, ptrCast[*u8](addrOf(out.value)));
            return move(out).value;
        }
    }

    public func start(&self, task: Task[void]) -> void {
        const (f, d) = task.intoRawParts();
        rtExecutorStart(self.state, f, d);
    }

    public func tick(&self) -> RunState {
        const code = rtExecutorTick(self.state);
        if (code == RunStateCompleted) {
            return RunState.Completed;
        }
        if (code == RunStateCancelled) {
            return RunState.Cancelled;
        }
        return RunState.Pending;
    }

    public func requestCancel(&self) -> void {
        rtExecutorRequestCancel(self.state);
    }

    public func __move_assign__(&self, other: &Self) -> void {
        if (addrOf(self) == addrOf(other)) {
            return;
        }
        if (self.state != nullptr) {
            rtExecutorDestroy(self.state);
        }
        self.state = other.state;
        other.state = nullptr;
    }

    public func __deinit__(&self) -> void {
        if (self.state != nullptr) {
            rtExecutorDestroy(self.state);
            self.state = nullptr;
        }
    }
}

// ============================================================================
// Timers & OS I/O Reactor readiness primitive
// ============================================================================

public func yieldNow() -> Task[void] {
    var f: *u8 = nullptr;
    var d: *const u8 = nullptr;
    rtYieldNowCreate(addrOf(f), addrOf(d));
    return Task[void](f, d);
}

public func sleep(duration: Duration) -> Task[void] {
    var f: *u8 = nullptr;
    var d: *const u8 = nullptr;
    rtSleepNsCreate(duration.asNanos(), addrOf(f), addrOf(d));
    return Task[void](f, d);
}

private func millisToNanosSaturating(milliseconds: u64) -> u64 {
    comptime const NsPerMs: u64 = 1000000;
    if (milliseconds > u64.MAX / NsPerMs) {
        return u64.MAX;
    }
    return milliseconds * NsPerMs;
}

public func sleep(milliseconds: u64) -> Task[void] {
    var f: *u8 = nullptr;
    var d: *const u8 = nullptr;
    rtSleepNsCreate(millisToNanosSaturating(milliseconds), addrOf(f), addrOf(d));
    return Task[void](f, d);
}

public func sleepMillis(milliseconds: u64) -> Task[void] {
    return sleep(milliseconds);
}

public func sleepDuration(duration: Duration) -> Task[void] {
    return sleep(duration);
}

public func sleepUntil(deadline: Instant) -> Task[void] {
    var f: *u8 = nullptr;
    var d: *const u8 = nullptr;
    rtSleepUntilNsCreate(deadline.asRawNanos(), addrOf(f), addrOf(d));
    return Task[void](f, d);
}

public enum MissedTickBehavior {
    case Burst, Delay, Skip;
}

public struct Interval {
    private var periodVal: Duration;
    private var nextTick: Instant;
    private var missedBehavior: MissedTickBehavior;

    public func __construct__(&self, period: Duration) -> void {
        if (period.isZero()) {
            trapContractAssertion();
        }
        self.periodVal = period;
        self.nextTick = Instant.now().addDuration(period);
        self.missedBehavior = MissedTickBehavior.Burst;
    }

    public static func every(period: Duration) -> Self {
        return Self(period);
    }

    public func period(&const self) -> Duration {
        return self.periodVal;
    }

    public func missedTickBehavior(&const self) -> MissedTickBehavior {
        return self.missedBehavior;
    }

    public func setMissedTickBehavior(&self, behavior: MissedTickBehavior) -> void {
        self.missedBehavior = behavior;
    }

    public func reset(&self) -> void {
        self.nextTick = Instant.now().addDuration(self.periodVal);
    }

    // Lazily advances nextTick only when polled and completed, so dropping an unpolled tick task never skips ticks.
    public async func tick(&self) -> Task[void] {
        const target = self.nextTick;
        await sleepUntil(target);
        const now = Instant.now();
        if (self.missedBehavior == MissedTickBehavior.Burst) {
            self.nextTick = target.addDuration(self.periodVal);
        } elif (self.missedBehavior == MissedTickBehavior.Delay) {
            self.nextTick = now.addDuration(self.periodVal);
        } else {
            var next = target.addDuration(self.periodVal);
            if (next <= now) {
                const behindNs = now.durationSince(target).asNanos();
                const periodNs = self.periodVal.asNanos();
                const steps = (behindNs / periodNs) + 1;
                const advanceNs = if (steps > u64.MAX / periodNs) u64.MAX else (steps * periodNs);
                next = target.addDuration(Duration.fromNanos(advanceNs));
            }
            self.nextTick = next;
        }
    }
}

// ============================================================================
// Canonical Async I/O interfaces & generic async I/O helpers
// ============================================================================

public interface AsyncReader {
    func read(&self, buf: mut_slice[u8]) -> Task[Result[usize, IoError]];
}

public interface AsyncWriter {
    func write(&self, buf: slice[u8]) -> Task[Result[usize, IoError]];
    func flush(&self) -> Task[Result[tuple[], IoError]];
}

template[R: type] where (R is AsyncReader)
public async func asyncReadExact(reader: &R, buf: mut_slice[u8]) -> Task[Result[tuple[], IoError]] {
    var offset: usize = 0;
    const total = buf.len();
    while (offset < total) {
        var r = await reader.read(buf[offset..total]);
        if (r.isErr()) {
            return Result[tuple[], IoError].err(r.takeError());
        }
        const n = r.value();
        if (n == 0) {
            return Result[tuple[], IoError].err(IoError(IoErrorKind.UnexpectedEof, "unexpected EOF in asyncReadExact"));
        }
        offset += n;
    }
    return Result[tuple[], IoError].ok(());
}

template[W: type] where (W is AsyncWriter)
public async func asyncWriteAll(writer: &W, buf: slice[u8]) -> Task[Result[tuple[], IoError]] {
    var offset: usize = 0;
    const total = buf.len();
    while (offset < total) {
        var r = await writer.write(buf[offset..total]);
        if (r.isErr()) {
            return Result[tuple[], IoError].err(r.takeError());
        }
        const n = r.value();
        if (n == 0) {
            return Result[tuple[], IoError].err(IoError(IoErrorKind.WriteZero, "write zero in asyncWriteAll"));
        }
        offset += n;
    }
    return Result[tuple[], IoError].ok(());
}

template[R: type, W: type] where (R is AsyncReader && W is AsyncWriter)
public async func asyncCopy(reader: &R, writer: &W) -> Task[Result[u64, IoError]] {
    var buf: array[u8, 8192] = [0; 8192];
    var total: u64 = 0;
    while (true) {
        const dst: mut_slice[u8] = buf;
        var rr = await reader.read(dst);
        if (rr.isErr()) {
            return Result[u64, IoError].err(rr.takeError());
        }
        const n = rr.value();
        if (n == 0) {
            return Result[u64, IoError].ok(total);
        }
        const src: slice[u8] = buf;
        var wr = await asyncWriteAll[W](writer, src[0..n]);
        if (wr.isErr()) {
            return Result[u64, IoError].err(wr.takeError());
        }
        total += cast[u64](n);
    }
}

public comptime const PollEventRead: u32 = 1;
public comptime const PollEventWrite: u32 = 2;
public comptime const PollEventErr: u32 = 4;

#[repr("C")]
public struct IoReadyResult {
    public var revents: u32;
    public var osErr: i32;

    public func __construct__(&self, revents: u32 = 0, osErr: i32 = 0) -> void {
        self.revents = revents;
        self.osErr = osErr;
    }
}

comptime {
    if (typeInfo(IoReadyResult).size.value() != 8) {
        compileError("IoReadyResult ABI layout mismatch: expected 8 bytes matching task_reactor.c InkNetWaitResult");
    }
}

// Reactor-backed non-blocking socket readiness task (events: 1 = read, 2 = write).
public func waitIoReady(sock: i64, events: u32) -> Task[IoReadyResult] {
    var f: *u8 = nullptr;
    var d: *const u8 = nullptr;
    rtNetWaitReadyCreate(sock, events, addrOf(f), addrOf(d));
    return Task[IoReadyResult](f, d);
}

// ============================================================================
// Structured concurrency combinators: join, TaskGroup, JoinHandle, race, timeout
// ============================================================================

template[T: type]
private func addBranch(state: *u8, task: Task[T]) -> void {
    const (f, d) = task.intoRawParts();
    const layout = slotLayout[T]();
    rtCombineAdd(state, f, d, layout.size, layout.align, layout.drop);
}

#[noncopyable, repr("C")]
private struct JoinSlots {
    public var state: *u8;

    public func __deinit__(&self) -> void {
        if (self.state != nullptr) {
            rtJoinRelease(self.state);
        }
    }
}

template[T: type]
private func takeJoined(state: *u8) -> (comptime if (T == void) tuple[] else T) {
    const slot = rtJoinTakeNext(state);
    comptime if (T == void) ${
        return ();
    } else ${
        return takeSlot[T](slot);
    }
}

template[Ts: type...]
private async func collectJoined(task: Task[JoinSlots]) -> Task[tuple[(comptime if (Ts == void) tuple[] else Ts)...]] {
    var results = await move(task);
    return (takeJoined[Ts](results.state)...);
}

template[Ts: type...]
public func join(tasks: Task[Ts]...) -> Task[tuple[(comptime if (Ts == void) tuple[] else Ts)...]] {
    var f: *u8 = nullptr;
    var d: *const u8 = nullptr;
    rtCombineCreate(0, packLen(Ts), addrOf(f), addrOf(d));
    comptime for (var i: usize = 0; i < packLen(Ts); i += 1) {
        addBranch(f, move(tasks...[i]));
    }
    return collectJoined[Ts...](Task[JoinSlots](f, d));
}

#[noncopyable, nonmovable]
public struct TaskGroup {
    private var state: *u8;

    public func __construct__(&self) -> void {
        self.state = rtGroupCreate();
    }

    template[T: type]
    public func spawn(&self, task: Task[T]) -> JoinHandle[T] {
        const (f, d) = task.intoRawParts();
        const layout = slotLayout[T]();
        const h = rtGroupSpawn(self.state, f, d, layout.size, layout.align, layout.drop);
        return JoinHandle[T](h);
    }

    public func requestCancel(&self) -> void {
        rtGroupRequestCancel(self.state);
    }

    public func finish(&self) -> Task[void] {
        var f: *u8 = nullptr;
        var d: *const u8 = nullptr;
        rtGroupFinishCreate(self.state, addrOf(f), addrOf(d));
        return Task[void](f, d);
    }

    public func __deinit__(&self) -> void {
        if (self.state != nullptr) {
            rtGroupDestroy(self.state);
            self.state = nullptr;
        }
    }
}

template[T: type]
#[noncopyable]
public struct JoinHandle {
    private var state: *u8;

    private func __construct__(&self, state: *u8) -> void {
        self.state = state;
    }

    public func requestCancel(&self) -> void {
        if (self.state != nullptr) {
            rtJoinHandleRequestCancel(self.state);
        }
    }

    public func wait(self) -> Task[T] {
        var owned = move(self);
        const st = owned.state;
        owned.state = nullptr;
        var f: *u8 = nullptr;
        var d: *const u8 = nullptr;
        rtJoinHandleWaitCreate(st, addrOf(f), addrOf(d));
        return Task[T](f, d);
    }

    public func __move_assign__(&self, other: &Self) -> void {
        if (addrOf(self) == addrOf(other)) {
            return;
        }
        if (self.state != nullptr) {
            rtJoinHandleDestroy(self.state);
        }
        self.state = other.state;
        other.state = nullptr;
    }

    public func __deinit__(&self) -> void {
        if (self.state != nullptr) {
            rtJoinHandleDestroy(self.state);
            self.state = nullptr;
        }
    }
}

template[T: type]
public func wait(handle: JoinHandle[T]) -> Task[T] {
    return move(handle).wait();
}

// Scoped TaskGroup helper: runs `body` with a live TaskGroup and always awaits `group.finish()` before returning.
template[R: type] where (R == void || (isMovable(R) && !typeInfo(R).isComptimeOnly))
public async func withTaskGroup(body: func(&TaskGroup) -> Task[R]) -> Task[R] {
    var group = TaskGroup();
    comptime if (R == void) ${
        await body(group);
        await group.finish();
        return;
    } else ${
        var res = await body(group);
        await group.finish();
        return move(res);
    }
}

template[T: type]
private func consumeResult(state: &*u8) -> T {
    comptime if (T == void) ${
        state = nullptr;
        return;
    } else ${
        const slot = state;
        state = nullptr;
        return takeSlot[T](slot);
    }
}

template[T: type]
private func discardResult(state: &*u8) -> void {
    if (state != nullptr) {
        _ = consumeResult[T](state);
    }
}

template[T: type]
#[noncopyable, repr("C")]
public struct RaceResult {
    public const index: usize;
    private var state: *u8;

    public func take(self) -> T {
        return consumeResult[T](self.state);
    }

    public func __deinit__(&self) -> void {
        discardResult[T](self.state);
    }
}

template[T: type, Ts: type...] where ((Ts == T)...)
public func race(first: Task[T], rest: Task[Ts]...) -> Task[RaceResult[T]] {
    var f: *u8 = nullptr;
    var d: *const u8 = nullptr;
    rtCombineCreate(1, packLen(Ts) + 1, addrOf(f), addrOf(d));
    addBranch(f, move(first));
    comptime for (var i: usize = 0; i < packLen(Ts); i += 1) {
        addBranch(f, move(rest...[i]));
    }
    return Task[RaceResult[T]](f, d);
}

template[A: type, B: type] where (isMovable(A) && isMovable(B) && !typeInfo(A).isComptimeOnly && !typeInfo(B).isComptimeOnly)
public struct Either {
    private var firstActive: bool;
    private var firstVal: optional[A];
    private var secondVal: optional[B];

    private func __construct__(&self, firstActive: bool, firstVal: optional[A], secondVal: optional[B]) -> void {
        self.firstActive = firstActive;
        self.firstVal = move(firstVal);
        self.secondVal = move(secondVal);
    }

    public static func first(value: A) -> Self {
        return Self(true, optional[A](move(value)), optional[B]());
    }

    public static func second(value: B) -> Self {
        return Self(false, optional[A](), optional[B](move(value)));
    }

    public func isFirst(&const self) -> bool {
        return self.firstActive;
    }

    public func isSecond(&const self) -> bool {
        return !self.firstActive;
    }

    public func first(&const self) -> &const A {
        return self.firstVal.value();
    }

    public func second(&const self) -> &const B {
        return self.secondVal.value();
    }

    public func takeFirst(self) -> A {
        var owned = move(self);
        return owned.firstVal.take();
    }

    public func takeSecond(self) -> B {
        var owned = move(self);
        return owned.secondVal.take();
    }

    public func intoFirst(self) -> optional[A] {
        var owned = move(self);
        return move(owned.firstVal);
    }

    public func intoSecond(self) -> optional[B] {
        var owned = move(self);
        return move(owned.secondVal);
    }
}

template[A: type, B: type]
private async func mapSelectFirst(task: Task[A]) -> Task[Either[(comptime if (A == void) tuple[] else A), (comptime if (B == void) tuple[] else B)]] {
    comptime if (A == void) ${
        await move(task);
        return Either[tuple[], (comptime if (B == void) tuple[] else B)].first(());
    } else ${
        var val = await move(task);
        return Either[A, (comptime if (B == void) tuple[] else B)].first(move(val));
    }
}

template[A: type, B: type]
private async func mapSelectSecond(task: Task[B]) -> Task[Either[(comptime if (A == void) tuple[] else A), (comptime if (B == void) tuple[] else B)]] {
    comptime if (B == void) ${
        await move(task);
        return Either[(comptime if (A == void) tuple[] else A), tuple[]].second(());
    } else ${
        var val = await move(task);
        return Either[(comptime if (A == void) tuple[] else A), B].second(move(val));
    }
}

// Heterogeneous 2-way race: awaits whichever task completes first and cancels the loser.
// Void branches are normalized to `tuple[]` in the resulting `Either`.
template[A: type, B: type] where ((A == void || (isMovable(A) && !typeInfo(A).isComptimeOnly)) && (B == void || (isMovable(B) && !typeInfo(B).isComptimeOnly)))
public async func select2(first: Task[A], second: Task[B]) -> Task[Either[(comptime if (A == void) tuple[] else A), (comptime if (B == void) tuple[] else B)]] {
    var winner = await race(mapSelectFirst[A, B](move(first)), mapSelectSecond[A, B](move(second)));
    return move(winner).take();
}

template[T: type]
#[noncopyable, repr("C")]
public struct TimeoutResult {
    private var state: *u8;

    public func timedOut(&const self) -> bool {
        return self.state == nullptr;
    }

    public func take(self) -> T {
        if (self.state == nullptr) {
            trapContractAssertion();
        }
        return consumeResult[T](self.state);
    }

    public func __deinit__(&self) -> void {
        discardResult[T](self.state);
    }
}

template[T: type]
public func timeout(task: Task[T], duration: Duration) -> Task[TimeoutResult[T]] {
    const (f, d) = task.intoRawParts();
    var outF: *u8 = nullptr;
    var outD: *const u8 = nullptr;
    const layout = slotLayout[T]();
    rtTimeoutNsCreate(f, d, duration.asNanos(), layout.size, layout.align, layout.drop, addrOf(outF), addrOf(outD));
    return Task[TimeoutResult[T]](outF, outD);
}

template[T: type]
public func timeout(task: Task[T], milliseconds: u64) -> Task[TimeoutResult[T]] {
    const (f, d) = task.intoRawParts();
    var outF: *u8 = nullptr;
    var outD: *const u8 = nullptr;
    const layout = slotLayout[T]();
    rtTimeoutNsCreate(f, d, millisToNanosSaturating(milliseconds), layout.size, layout.align, layout.drop, addrOf(outF), addrOf(outD));
    return Task[TimeoutResult[T]](outF, outD);
}

template[T: type]
public func timeoutMillis(task: Task[T], milliseconds: u64) -> Task[TimeoutResult[T]] {
    return timeout[T](move(task), milliseconds);
}

template[T: type]
public func timeoutDuration(task: Task[T], duration: Duration) -> Task[TimeoutResult[T]] {
    return timeout[T](move(task), duration);
}

// ============================================================================
// CompletionSource[T] & fromCallback[T]
// ============================================================================

template[T: type]
public struct CompletionSource {
    private var state: *u8;

    private func __construct__(&self, state: *u8) -> void {
        self.state = state;
    }

    public func __copy__(&const self) -> Self {
        return Self(rtCompletionRetain(self.state));
    }

    public func __assign__(&self, other: &const Self) -> void {
        const next = other.state;
        if (self.state == next) {
            return;
        }
        const retained = if (next != nullptr) rtCompletionRetain(next) else nullptr;
        if (self.state != nullptr) {
            rtCompletionRelease(self.state);
        }
        self.state = retained;
    }

    public func __move_assign__(&self, other: &Self) -> void {
        if (std.builtin.addrOf(self) == std.builtin.addrOf(other)) {
            return;
        }
        swap(self.state, other.state);
    }

    public func __deinit__(&self) -> void {
        if (self.state != nullptr) {
            rtCompletionRelease(self.state);
            self.state = nullptr;
        }
    }

    comptime if (T == void) ${
        // Returns true if this call published completion, false if already completed or cancelled.
        public func complete(&const self) -> bool {
            var slot: *u8 = nullptr;
            if (rtCompletionTryAcquire(self.state, addrOf(slot)) != 0) {
                rtCompletionFinishPublish(self.state);
                return true;
            }
            return false;
        }
    } else ${
        comptime if (isMovable(T) && !isRefType[T]()) ${
            // Attempts to publish `value`. Returns None on success, or Some(value) if already completed/cancelled.
            public func tryComplete(&const self, value: T) -> optional[T] {
                var slot: *u8 = nullptr;
                if (rtCompletionTryAcquire(self.state, addrOf(slot)) != 0) {
                    _ = new[ptrCast[*T](slot)] T(move(value));
                    rtCompletionFinishPublish(self.state);
                    return optional[T]();
                }
                return optional[T](move(value));
            }
        }

        // Returns true if this call published completion, false if already completed or cancelled.
        public func complete(&const self, value: T) -> bool {
            var slot: *u8 = nullptr;
            if (rtCompletionTryAcquire(self.state, addrOf(slot)) != 0) {
                comptime if (isRefType[T]()) ${
                    _ = new[ptrCast[*tuple[T]](slot)] tuple[T]((value,));
                } else ${
                    _ = new[ptrCast[*T](slot)] T(move(value));
                }
                rtCompletionFinishPublish(self.state);
                return true;
            }
            return false;
        }
    }

    public func confirmStopped(&const self) -> void {
        rtCompletionConfirmStopped(self.state);
    }
}

template[T: type]
private func boxValue(value: T) -> *u8 {
    const slot = allocBuffer[T](1).asMutPtr();
    _ = new[slot] T(move(value));
    return ptrCast[*u8](slot);
}

template[T: type]
#[abi("C")]
private func dropBox(context: *u8) -> void {
    _ = takeSlot[T](context);
}

#[abi("C")]
private func cancelCallback(context: *u8) -> void {
    (*ptrCast[*func() -> void](context))();
}

template[T: type]
#[abi("C")]
private func startCallback(context: *u8, source: *u8, cancelContext: **u8, cancel: *#[abi("C")] func(*u8) -> void, drop: *#[abi("C")] func(*u8) -> void) -> void {
    const start = ptrCast[*func(CompletionSource[T]) -> func() -> void](context);
    const stop = (*start)(CompletionSource[T](source));
    *cancelContext = boxValue[func() -> void](move(stop));
    *cancel = cancelCallback;
    *drop = dropBox[func() -> void];
}

template[T: type]
public func fromCallback(start: func(CompletionSource[T]) -> func() -> void) -> Task[T] {
    const context = boxValue[func(CompletionSource[T]) -> func() -> void](move(start));
    const layout = slotLayout[T]();
    var f: *u8 = nullptr;
    var d: *const u8 = nullptr;
    rtCallbackTaskCreate(context, startCallback[T], dropBox[func(CompletionSource[T]) -> func() -> void], layout.size, layout.align, layout.drop, addrOf(f), addrOf(d));
    return Task[T](f, d);
}

// ============================================================================
// ThreadPool — Blocking/CPU offload pool returning Task[R]
// ============================================================================

template[A: type, R: type]
private using JobPayload = tuple[func_ptr(A) -> R, A];

template[A: type, R: type]
#[abi("C"), allow(manual_move)]
private func invokeJob(slot: *u8, output: *u8) -> void {
    var (entry, input) = move(*ptrCast[*JobPayload[A, R]](slot));
    comptime if (R == void) ${
        entry(move(input));
    } elif (isRefType[R]()) ${
        _ = new[ptrCast[*tuple[R]](output)] tuple[R]((entry(move(input)),));
    } else ${
        _ = new[ptrCast[*R](output)] R(entry(move(input)));
    }
}

template[R: type] where (!typeInfo(R).isComptimeOnly)
#[abi("C"), allow(manual_move)]
private func invokeClosureJob(slot: *u8, output: *u8) -> void {
    var f = move(*ptrCast[*func() -> R](slot));
    comptime if (R == void) ${
        f();
    } elif (isRefType[R]()) ${
        _ = new[ptrCast[*tuple[R]](output)] tuple[R]((f(),));
    } else ${
        _ = new[ptrCast[*R](output)] R(f());
    }
}

#[noncopyable]
public struct ThreadPool {
    private var state: *u8;

    public func __construct__(&self, workers: usize = 0) -> void {
        const n = if (workers == 0) cpuCount() else workers;
        self.state = rtThreadPoolCreate(if (n == 0) cast[usize](1) else n);
    }

    template[A: type, R: type] where (isMovable(A))
    public func submit(&const self, entry: func_ptr(A) -> R, input: A) -> Task[R] {
        if (self.state == nullptr || entry == nullptr) {
            trapContractAssertion();
        }
        var payload = ResultSlot[JobPayload[A, R]](value = (entry, move(input)));
        const inputLayout = slotLayout[JobPayload[A, R]]();
        const resultLayout = slotLayout[R]();
        var f: *u8 = nullptr;
        var d: *const u8 = nullptr;
        rtThreadPoolSubmit(self.state, ptrCast[*u8](addrOf(payload.value)), inputLayout.size, inputLayout.align, inputLayout.drop, resultLayout.size, resultLayout.align, resultLayout.drop, invokeJob[A, R], addrOf(f), addrOf(d));
        return Task[R](f, d);
    }

    template[R: type] where (!typeInfo(R).isComptimeOnly)
    public func submitClosure(&const self, job: func() -> R) -> Task[R] {
        if (self.state == nullptr) {
            trapContractAssertion();
        }
        var payload = ResultSlot[func() -> R](value = move(job));
        const inputLayout = slotLayout[func() -> R]();
        const resultLayout = slotLayout[R]();
        var f: *u8 = nullptr;
        var d: *const u8 = nullptr;
        rtThreadPoolSubmit(self.state, ptrCast[*u8](addrOf(payload.value)), inputLayout.size, inputLayout.align, inputLayout.drop, resultLayout.size, resultLayout.align, resultLayout.drop, invokeClosureJob[R], addrOf(f), addrOf(d));
        return Task[R](f, d);
    }

    public func shutdown(&self) -> void {
        if (self.state != nullptr) {
            rtThreadPoolDestroy(self.state);
            self.state = nullptr;
        }
    }

    public func __move_assign__(&self, other: &Self) -> void {
        if (addrOf(self) == addrOf(other)) {
            return;
        }
        if (self.state != nullptr) {
            rtThreadPoolDestroy(self.state);
        }
        self.state = other.state;
        other.state = nullptr;
    }

    public func __deinit__(&self) -> void {
        if (self.state != nullptr) {
            rtThreadPoolDestroy(self.state);
            self.state = nullptr;
        }
    }
}

// ============================================================================
// MtJoinHandle[T] & MultiThreadExecutor — Cooperative M:N multi-threaded executor
// ============================================================================

template[T: type]
#[noncopyable]
public struct MtJoinHandle {
    private var handle: *u8;

    private func __construct__(&self, handle: *u8) -> void {
        self.handle = handle;
    }

    public func requestCancel(&const self) -> void {
        if (self.handle != nullptr) {
            rtMtHandleRequestCancel(self.handle);
        }
    }

    // Cooperatively await completion of the spawned task from inside any async task.
    public func wait(self) -> Task[T] {
        var owned = move(self);
        const h = owned.handle;
        owned.handle = nullptr;
        var f: *u8 = nullptr;
        var d: *const u8 = nullptr;
        rtMtHandleWaitCreate(h, addrOf(f), addrOf(d));
        return Task[T](f, d);
    }

    // Blocking join from an external (non-worker) OS thread.
    // Returns true/Some(val) if the task completed normally, false/None if cancelled.
    comptime if (T == void) ${
        public func join(self) -> bool {
            var owned = move(self);
            const h = owned.handle;
            owned.handle = nullptr;
            if (h == nullptr) {
                return false;
            }
            const ok = rtMtHandleJoin(h, nullptr) != 0;
            rtMtHandleDestroy(h);
            return ok;
        }
    } elif (!isRefType[T]()) ${
        public func join(self) -> optional[T] {
            var owned = move(self);
            const h = owned.handle;
            owned.handle = nullptr;
            if (h == nullptr) {
                return optional[T]();
            }
            var out = ResultSlot[T]();
            const ok = rtMtHandleJoin(h, ptrCast[*u8](addrOf(out.value))) != 0;
            rtMtHandleDestroy(h);
            if (!ok) {
                return optional[T]();
            }
            return optional[T](move(out).value);
        }
    }

    public func __move_assign__(&self, other: &Self) -> void {
        if (addrOf(self) == addrOf(other)) {
            return;
        }
        if (self.handle != nullptr) {
            rtMtHandleDestroy(self.handle);
        }
        self.handle = other.handle;
        other.handle = nullptr;
    }

    public func __deinit__(&self) -> void {
        if (self.handle != nullptr) {
            rtMtHandleDestroy(self.handle);
            self.handle = nullptr;
        }
    }
}

#[noncopyable]
public struct MultiThreadExecutor {
    private var state: *u8;
    private var workers: usize;

    public func __construct__(&self, workerCount: usize = 0) -> void {
        const n = if (workerCount == 0) cpuCount() else workerCount;
        const actual = if (n == 0) cast[usize](1) else n;
        self.state = rtMtExecutorCreate(actual);
        self.workers = actual;
    }

    public func workerCount(&const self) -> usize {
        return self.workers;
    }

    template[T: type]
    public func spawn(&const self, task: Task[T]) -> MtJoinHandle[T] {
        const (f, d) = task.intoRawParts();
        const layout = slotLayout[T]();
        const h = rtMtExecutorSpawn(self.state, f, d, layout.size, layout.align, layout.drop);
        return MtJoinHandle[T](h);
    }

    template[T: type]
    public func blockOn(&const self, task: Task[T]) -> T {
        const (f, d) = task.intoRawParts();
        comptime if (T == void) ${
            rtMtExecutorBlockOn(self.state, f, d, nullptr);
            return;
        } elif (isRefType[T]()) ${
            var out = ResultSlot[tuple[T]]();
            rtMtExecutorBlockOn(self.state, f, d, ptrCast[*u8](addrOf(out.value)));
            return out.value[0];
        } else ${
            var out = ResultSlot[T]();
            rtMtExecutorBlockOn(self.state, f, d, ptrCast[*u8](addrOf(out.value)));
            return move(out).value;
        }
    }

    public func shutdown(&self) -> void {
        if (self.state != nullptr) {
            rtMtExecutorShutdown(self.state);
        }
    }

    public func __move_assign__(&self, other: &Self) -> void {
        if (addrOf(self) == addrOf(other)) {
            return;
        }
        if (self.state != nullptr) {
            rtMtExecutorDestroy(self.state);
        }
        self.state = other.state;
        self.workers = other.workers;
        other.state = nullptr;
        other.workers = 0;
    }

    public func __deinit__(&self) -> void {
        if (self.state != nullptr) {
            rtMtExecutorDestroy(self.state);
            self.state = nullptr;
        }
    }
}
