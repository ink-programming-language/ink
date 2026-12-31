// std.task — Task handle, local & multi-thread executors, combinators, Duration timers, CancellationToken, AsyncNotify, AsyncSemaphore, AsyncMutex, AsyncChannel, and ThreadPool.

from std.collections import Deque, List;
from std.memory import Arc;
from std.time import Duration, Instant;
from std.concurrency import Atomic, MemoryOrder, Mutex, Sender, Thread, VoidThreadHandle, channel;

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

#[abi("C"), linkImport("__ink_yield_now_create")]
private func rtYieldNowCreate(outFrame: **u8, outDispatch: **const u8) -> void;

#[abi("C"), linkImport("__ink_sleep_create")]
private func rtSleepCreate(ms: u64, outFrame: **u8, outDispatch: **const u8) -> void;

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

#[abi("C"), linkImport("__ink_timeout_create")]
private func rtTimeoutCreate(frame: *u8, dispatch: *const u8, ms: u64, resSize: usize, resAlign: usize, resDrop: NativeAction, outFrame: **u8, outDispatch: **const u8) -> void;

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
private func rtThreadPoolSubmit(pool: *u8, entry: *u8, input: *u8, inputSize: usize, inputAlign: usize, inputDrop: NativeAction, size: usize, align: usize, resultDrop: NativeAction, invoke: #[abi("C")] func(*u8, *u8, *u8) -> void, outFrame: **u8, outDispatch: **const u8) -> void;

#[abi("C"), linkImport("__ink_threadpool_create")]
private func rtThreadPoolCreate(workers: usize) -> *u8;

#[abi("C"), linkImport("__ink_threadpool_destroy")]
private func rtThreadPoolDestroy(pool: *u8) -> void;

private comptime const ContractAssertion: u32 = 11;
private comptime const RunStateCompleted: u8 = 1;
private comptime const RunStateCancelled: u8 = 2;

#[abi("C"), linkImport("__ink_trap")]
private func rtTrap(code: u32) -> void;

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

    public func __deinit__(&self) -> void {
        if (self.state != nullptr) {
            rtExecutorDestroy(self.state);
            self.state = nullptr;
        }
    }
}

public func yieldNow() -> Task[void] {
    var f: *u8 = nullptr;
    var d: *const u8 = nullptr;
    rtYieldNowCreate(addrOf(f), addrOf(d));
    return Task[void](f, d);
}

public func sleep(milliseconds: u64) -> Task[void] {
    var f: *u8 = nullptr;
    var d: *const u8 = nullptr;
    rtSleepCreate(milliseconds, addrOf(f), addrOf(d));
    return Task[void](f, d);
}

public func sleepDuration(duration: Duration) -> Task[void] {
    return sleep(duration.asMillis());
}

public func sleepUntil(deadline: Instant) -> Task[void] {
    const now = Instant.now();
    if (deadline <= now) {
        return yieldNow();
    }
    return sleep(deadline.durationSince(now).asMillis());
}

public struct Interval {
    private var period: Duration;
    private var nextTick: Instant;

    public func __construct__(&self, period: Duration) -> void {
        self.period = period;
        self.nextTick = Instant.now().addDuration(period);
    }

    public static func every(period: Duration) -> Self {
        return Self(period);
    }

    public func tick(&self) -> Task[void] {
        const target = self.nextTick;
        self.nextTick = target.addDuration(self.period);
        return sleepUntil(target);
    }
}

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

    public func __deinit__(&self) -> void {
        if (self.state != nullptr) {
            rtJoinHandleDestroy(self.state);
            self.state = nullptr;
        }
    }
}

template[T: type]
public func wait(handle: JoinHandle[T]) -> Task[T] {
    const st = handle.state;
    handle.state = nullptr;
    var f: *u8 = nullptr;
    var d: *const u8 = nullptr;
    rtJoinHandleWaitCreate(st, addrOf(f), addrOf(d));
    return Task[T](f, d);
}

template[T: type]
private func consumeResult(state: &*u8) -> T {
    const slot = state;
    state = nullptr;
    comptime if (T == void) ${
        return;
    } else ${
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

template[T: type]
#[noncopyable, repr("C")]
public struct TimeoutResult {
    private var state: *u8;

    public func timedOut(&const self) -> bool {
        return self.state == nullptr;
    }

    public func take(self) -> T {
        if (self.state == nullptr) {
            rtTrap(ContractAssertion);
        }
        return consumeResult[T](self.state);
    }

    public func __deinit__(&self) -> void {
        discardResult[T](self.state);
    }
}

template[T: type]
public func timeout(task: Task[T], milliseconds: u64) -> Task[TimeoutResult[T]] {
    const (f, d) = task.intoRawParts();
    var outF: *u8 = nullptr;
    var outD: *const u8 = nullptr;
    const layout = slotLayout[T]();
    rtTimeoutCreate(f, d, milliseconds, layout.size, layout.align, layout.drop, addrOf(outF), addrOf(outD));
    return Task[TimeoutResult[T]](outF, outD);
}

template[T: type]
public func timeoutDuration(task: Task[T], duration: Duration) -> Task[TimeoutResult[T]] {
    return timeout[T](move(task), duration.asMillis());
}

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
        if (self.state == other.state) {
            return;
        }
        if (self.state != nullptr) {
            rtCompletionRelease(self.state);
        }
        self.state = rtCompletionRetain(other.state);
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
        public func complete(&const self) -> void {
            var slot: *u8 = nullptr;
            if (rtCompletionTryAcquire(self.state, addrOf(slot)) != 0) {
                rtCompletionFinishPublish(self.state);
            }
        }
    } else ${
        public func complete(&const self, value: T) -> void {
            var slot: *u8 = nullptr;
            if (rtCompletionTryAcquire(self.state, addrOf(slot)) != 0) {
                comptime if (isRefType[T]()) ${
                    _ = new[ptrCast[*tuple[T]](slot)] tuple[T]((value,));
                } else ${
                    _ = new[ptrCast[*T](slot)] T(move(value));
                }
                rtCompletionFinishPublish(self.state);
            }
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

template[A: type, R: type]
private using JobPayload = tuple[func_ptr(A) -> R, A];

template[A: type, R: type]
#[abi("C"), allow(manual_move)]
private func invokeJob(_: *u8, slot: *u8, output: *u8) -> void {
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
private func invokeClosureJob(_: *u8, slot: *u8, output: *u8) -> void {
    var f = move(*ptrCast[*func() -> R](slot));
    comptime if (R == void) ${
        f();
    } else ${
        _ = new[ptrCast[*R](output)] R(f());
    }
}

#[noncopyable]
public struct ThreadPool {
    private var state: *u8;

    public func __construct__(&self, workers: usize) -> void {
        self.state = rtThreadPoolCreate(workers);
    }

    template[A: type, R: type] where (isMovable(A))
    public func submit(&self, entry: func_ptr(A) -> R, input: A) -> Task[R] {
        if (entry == nullptr) {
            rtTrap(ContractAssertion);
        }
        var payload = ResultSlot[JobPayload[A, R]](value = (entry, move(input)));
        const inputLayout = slotLayout[JobPayload[A, R]]();
        const resultLayout = slotLayout[R]();
        var f: *u8 = nullptr;
        var d: *const u8 = nullptr;
        rtThreadPoolSubmit(self.state, self.state, ptrCast[*u8](addrOf(payload.value)), inputLayout.size, inputLayout.align, inputLayout.drop, resultLayout.size, resultLayout.align, resultLayout.drop, invokeJob[A, R], addrOf(f), addrOf(d));
        return Task[R](f, d);
    }

    template[R: type] where (!typeInfo(R).isComptimeOnly)
    public func submitClosure(&self, job: func() -> R) -> Task[R] {
        var payload = ResultSlot[func() -> R](value = move(job));
        const inputLayout = slotLayout[func() -> R]();
        const resultLayout = slotLayout[R]();
        var f: *u8 = nullptr;
        var d: *const u8 = nullptr;
        rtThreadPoolSubmit(self.state, self.state, ptrCast[*u8](addrOf(payload.value)), inputLayout.size, inputLayout.align, inputLayout.drop, resultLayout.size, resultLayout.align, resultLayout.drop, invokeClosureJob[R], addrOf(f), addrOf(d));
        return Task[R](f, d);
    }

    public func __deinit__(&self) -> void {
        if (self.state != nullptr) {
            rtThreadPoolDestroy(self.state);
            self.state = nullptr;
        }
    }
}

// ============================================================================
// CancellationSource & CancellationToken — Cooperative async cancellation
// ============================================================================

#[noncopyable, nonmovable]
private struct CancelState {
    public var mtx: Mutex;
    public var cancelled: Atomic[u8];
    #[mutable]
    public var waiters: List[CompletionSource[void]];

    public func __construct__(&self) -> void {
        self.mtx = Mutex();
        self.cancelled = Atomic[u8](0);
        self.waiters = List[CompletionSource[void]]();
    }
}

public struct CancellationToken {
    private var state: Arc[CancelState];

    private func __construct__(&self, state: Arc[CancelState]) -> void {
        self.state = move(state);
    }

    public func isCancelled(&const self) -> bool {
        return self.state.get().cancelled.load(MemoryOrder.Acquire) != 0;
    }

    public func cancelled(&const self) -> Task[void] {
        const st = self.state.clone();
        return fromCallback[void](lambda[st = move(st)](src: CompletionSource[void]) -> func() -> void {
            const s: &const CancelState = st.get();
            var g = s.mtx.lock();
            _ = &g;
            if (s.cancelled.load(MemoryOrder.Acquire) != 0) {
                src.complete();
            } else {
                s.waiters.push(src);
            }
            return lambda[src = move(src)]() -> void {
                src.confirmStopped();
            };
        });
    }

    public func clone(&const self) -> Self {
        return Self(self.state.clone());
    }

    public func __copy__(&const self) -> Self {
        return self.clone();
    }
}

public struct CancellationSource {
    private var state: Arc[CancelState];

    public func __construct__(&self) -> void {
        self.state = Arc[CancelState].make();
    }

    private func __construct__(&self, existing: Arc[CancelState]) -> void {
        self.state = move(existing);
    }

    public func token(&const self) -> CancellationToken {
        return CancellationToken(self.state.clone());
    }

    public func isCancelled(&const self) -> bool {
        return self.state.get().cancelled.load(MemoryOrder.Acquire) != 0;
    }

    public func cancel(&const self) -> void {
        const s: &const CancelState = self.state.get();
        var toWake = List[CompletionSource[void]]();
        {
            var g = s.mtx.lock();
            _ = &g;
            if (s.cancelled.exchange(1, MemoryOrder.AcqRel) != 0) {
                return;
            }
            while (!s.waiters.isEmpty()) {
                var w = s.waiters.pop();
                toWake.push(w.take());
            }
        }
        for (var i: usize = 0; i < toWake.len(); i += 1) {
            toWake[i].complete();
        }
    }

    public func clone(&const self) -> Self {
        return Self(self.state.clone());
    }

    public func __copy__(&const self) -> Self {
        return self.clone();
    }
}

// ============================================================================
// AsyncNotify — Single/broadcast async task notification primitive
// ============================================================================

#[noncopyable, nonmovable]
private struct NotifyState {
    public var mtx: Mutex;
    #[mutable]
    public var storedPermits: usize;
    #[mutable]
    public var waiters: Deque[CompletionSource[void]];

    public func __construct__(&self) -> void {
        self.mtx = Mutex();
        self.storedPermits = 0;
        self.waiters = Deque[CompletionSource[void]]();
    }
}

public struct AsyncNotify {
    private var state: Arc[NotifyState];

    public func __construct__(&self) -> void {
        self.state = Arc[NotifyState].make();
    }

    private func __construct__(&self, existing: Arc[NotifyState]) -> void {
        self.state = move(existing);
    }

    public func notifyOne(&const self) -> void {
        const s: &const NotifyState = self.state.get();
        var waiter = optional[CompletionSource[void]]();
        {
            var g = s.mtx.lock();
            _ = &g;
            if (!s.waiters.isEmpty()) {
                waiter = s.waiters.popFront();
            } else {
                s.storedPermits = 1;
            }
        }
        if (waiter.hasValue()) {
            waiter.value().complete();
        }
    }

    public func notifyAll(&const self) -> void {
        const s: &const NotifyState = self.state.get();
        var toWake = List[CompletionSource[void]]();
        {
            var g = s.mtx.lock();
            _ = &g;
            while (!s.waiters.isEmpty()) {
                var w = s.waiters.popFront();
                toWake.push(w.take());
            }
        }
        for (var i: usize = 0; i < toWake.len(); i += 1) {
            toWake[i].complete();
        }
    }

    public func notified(&const self) -> Task[void] {
        const st = self.state.clone();
        return fromCallback[void](lambda[st = move(st)](src: CompletionSource[void]) -> func() -> void {
            const s: &const NotifyState = st.get();
            var g = s.mtx.lock();
            _ = &g;
            if (s.storedPermits > 0) {
                s.storedPermits -= 1;
                src.complete();
            } else {
                s.waiters.pushBack(src);
            }
            return lambda[src = move(src)]() -> void {
                src.confirmStopped();
            };
        });
    }

    public func clone(&const self) -> Self {
        return Self(self.state.clone());
    }

    public func __copy__(&const self) -> Self {
        return self.clone();
    }
}

// ============================================================================
// AsyncSemaphore & AsyncMutex[T] — Non-blocking async synchronization
// ============================================================================

#[noncopyable, nonmovable]
private struct AsyncSemState {
    public var mtx: Mutex;
    #[mutable]
    public var permits: usize;
    #[mutable]
    public var waiters: Deque[CompletionSource[void]];

    public func __construct__(&self, permits: usize) -> void {
        self.mtx = Mutex();
        self.permits = permits;
        self.waiters = Deque[CompletionSource[void]]();
    }
}

#[noncopyable]
public struct AsyncSemaphorePermit {
    private var state: Arc[AsyncSemState];
    private var active: bool;

    private func __construct__(&self, state: Arc[AsyncSemState]) -> void {
        self.state = move(state);
        self.active = true;
    }

    public func release(self) -> void {
        var owned = move(self);
        owned.dropPermit();
    }

    private func dropPermit(&self) -> void {
        if (!self.active) {
            return;
        }
        self.active = false;
        const s: &const AsyncSemState = self.state.get();
        var waiter = optional[CompletionSource[void]]();
        {
            var g = s.mtx.lock();
            _ = &g;
            if (!s.waiters.isEmpty()) {
                waiter = s.waiters.popFront();
            } else {
                s.permits += 1;
            }
        }
        if (waiter.hasValue()) {
            waiter.value().complete();
        }
    }

    public func __deinit__(&self) -> void {
        self.dropPermit();
    }
}

public struct AsyncSemaphore {
    private var state: Arc[AsyncSemState];

    public func __construct__(&self, permits: usize) -> void {
        self.state = Arc[AsyncSemState].make(permits);
    }

    private func __construct__(&self, existing: Arc[AsyncSemState]) -> void {
        self.state = move(existing);
    }

    public func available(&const self) -> usize {
        const s: &const AsyncSemState = self.state.get();
        var g = s.mtx.lock();
        _ = &g;
        return s.permits;
    }

    public func tryAcquire(&const self) -> optional[AsyncSemaphorePermit] {
        const s: &const AsyncSemState = self.state.get();
        var g = s.mtx.lock();
        _ = &g;
        if (s.permits == 0) {
            return optional[AsyncSemaphorePermit]();
        }
        s.permits -= 1;
        return optional[AsyncSemaphorePermit](AsyncSemaphorePermit(self.state.clone()));
    }

    public async func acquire(&const self) -> Task[AsyncSemaphorePermit] {
        const st = self.state.clone();
        await fromCallback[void](lambda[st = move(st)](src: CompletionSource[void]) -> func() -> void {
            const s: &const AsyncSemState = st.get();
            var g = s.mtx.lock();
            _ = &g;
            if (s.permits > 0) {
                s.permits -= 1;
                src.complete();
            } else {
                s.waiters.pushBack(src);
            }
            return lambda[src = move(src)]() -> void {
                src.confirmStopped();
            };
        });
        return AsyncSemaphorePermit(self.state.clone());
    }

    public func clone(&const self) -> Self {
        return Self(self.state.clone());
    }

    public func __copy__(&const self) -> Self {
        return self.clone();
    }
}

template[T: type] where (isMovable(T))
#[noncopyable, nonmovable]
private struct AsyncMutexInner {
    public var sem: AsyncSemaphore;
    #[mutable]
    public var data: T;

    public func __construct__(&self, value: T) -> void {
        self.sem = AsyncSemaphore(1);
        self.data = move(value);
    }
}

template[T: type] where (isMovable(T))
#[noncopyable]
public struct AsyncMutexGuard {
    private var permit: AsyncSemaphorePermit;
    private var inner: Arc[AsyncMutexInner[T]];

    private func __construct__(&self, permit: AsyncSemaphorePermit, inner: Arc[AsyncMutexInner[T]]) -> void {
        self.permit = move(permit);
        self.inner = move(inner);
    }

    public func get(&const self) -> &const T {
        return self.inner.get().data;
    }

    public func getMut(&self) -> &T {
        return self.inner.get().data;
    }

    public func __deref__(&const self) -> &const T {
        return self.inner.get().data;
    }

    public func __deref__(&self) -> &T {
        return self.inner.get().data;
    }
}

template[T: type] where (isMovable(T))
public struct AsyncMutex {
    private var inner: Arc[AsyncMutexInner[T]];

    public func __construct__(&self, value: T) -> void {
        self.inner = Arc[AsyncMutexInner[T]].make(move(value));
    }

    private func __construct__(&self, existing: Arc[AsyncMutexInner[T]], _tag: u8) -> void {
        self.inner = move(existing);
    }

    public async func lock(&const self) -> Task[AsyncMutexGuard[T]] {
        var permit = await self.inner.get().sem.acquire();
        return AsyncMutexGuard[T](move(permit), self.inner.clone());
    }

    public func tryLock(&const self) -> optional[AsyncMutexGuard[T]] {
        var permit = self.inner.get().sem.tryAcquire();
        if (!permit.hasValue()) {
            return optional[AsyncMutexGuard[T]]();
        }
        return optional[AsyncMutexGuard[T]](AsyncMutexGuard[T](permit.take(), self.inner.clone()));
    }

    public func clone(&const self) -> Self {
        return Self(self.inner.clone(), 0);
    }

    public func __copy__(&const self) -> Self {
        return self.clone();
    }
}

// ============================================================================
// AsyncChannel[T] — Async MPMC channel (bounded/unbounded) + AsyncOneshot[T]
// ============================================================================

template[T: type] where (isMovable(T))
#[noncopyable, nonmovable]
private struct AsyncChanState {
    public var mtx: Mutex;
    #[mutable]
    public var queue: Deque[T];
    public var capacity: usize;
    #[mutable]
    public var closed: bool;
    #[mutable]
    public var senderCount: usize;
    #[mutable]
    public var recvWaiters: Deque[CompletionSource[void]];
    #[mutable]
    public var sendWaiters: Deque[CompletionSource[void]];

    public func __construct__(&self, capacity: usize) -> void {
        self.mtx = Mutex();
        self.queue = Deque[T]();
        self.capacity = capacity;
        self.closed = false;
        self.senderCount = 1;
        self.recvWaiters = Deque[CompletionSource[void]]();
        self.sendWaiters = Deque[CompletionSource[void]]();
    }
}

template[T: type] where (isMovable(T))
public struct AsyncSender {
    private var state: Arc[AsyncChanState[T]];

    private func __construct__(&self, state: Arc[AsyncChanState[T]]) -> void {
        self.state = move(state);
    }

    public func trySend(&const self, value: T) -> bool {
        const s: &const AsyncChanState[T] = self.state.get();
        var wake = optional[CompletionSource[void]]();
        {
            var g = s.mtx.lock();
            _ = &g;
            if (s.closed || (s.capacity > 0 && s.queue.len() >= s.capacity)) {
                return false;
            }
            s.queue.pushBack(move(value));
            if (!s.recvWaiters.isEmpty()) {
                wake = s.recvWaiters.popFront();
            }
        }
        if (wake.hasValue()) {
            wake.value().complete();
        }
        return true;
    }

    public async func send(&const self, value: T) -> Task[bool] {
        var pending = optional[T](move(value));
        while (true) {
            const s: &const AsyncChanState[T] = self.state.get();
            var wake = optional[CompletionSource[void]]();
            var needWait = false;
            {
                var g = s.mtx.lock();
                _ = &g;
                if (s.closed) {
                    return false;
                }
                if (s.capacity == 0 || s.queue.len() < s.capacity) {
                    s.queue.pushBack(pending.take());
                    if (!s.recvWaiters.isEmpty()) {
                        wake = s.recvWaiters.popFront();
                    }
                } else {
                    needWait = true;
                }
            }
            if (!needWait) {
                if (wake.hasValue()) {
                    wake.value().complete();
                }
                return true;
            }
            const st = self.state.clone();
            await fromCallback[void](lambda[st = move(st)](src: CompletionSource[void]) -> func() -> void {
                const sh: &const AsyncChanState[T] = st.get();
                var g = sh.mtx.lock();
                _ = &g;
                if (sh.closed || sh.capacity == 0 || sh.queue.len() < sh.capacity) {
                    src.complete();
                } else {
                    sh.sendWaiters.pushBack(src);
                }
                return lambda[src = move(src)]() -> void {
                    src.confirmStopped();
                };
            });
        }
    }

    public func close(&const self) -> void {
        const s: &const AsyncChanState[T] = self.state.get();
        var toWake = List[CompletionSource[void]]();
        {
            var g = s.mtx.lock();
            _ = &g;
            s.closed = true;
            while (!s.recvWaiters.isEmpty()) { var w = s.recvWaiters.popFront(); toWake.push(w.take()); }
            while (!s.sendWaiters.isEmpty()) { var w = s.sendWaiters.popFront(); toWake.push(w.take()); }
        }
        for (var i: usize = 0; i < toWake.len(); i += 1) {
            toWake[i].complete();
        }
    }

    public func clone(&const self) -> Self {
        const s: &const AsyncChanState[T] = self.state.get();
        var g = s.mtx.lock();
        _ = &g;
        s.senderCount += 1;
        return Self(self.state.clone());
    }

    public func __copy__(&const self) -> Self {
        return self.clone();
    }

    public func __deinit__(&self) -> void {
        if (self.state.strongCount() > 0) {
            const s: &const AsyncChanState[T] = self.state.get();
            var toWake = List[CompletionSource[void]]();
            {
                var g = s.mtx.lock();
                _ = &g;
                if (s.senderCount > 0) {
                    s.senderCount -= 1;
                    if (s.senderCount == 0) {
                        s.closed = true;
                        while (!s.recvWaiters.isEmpty()) { var w = s.recvWaiters.popFront(); toWake.push(w.take()); }
                    }
                }
            }
            for (var i: usize = 0; i < toWake.len(); i += 1) {
                toWake[i].complete();
            }
        }
    }
}

template[T: type] where (isMovable(T))
public struct AsyncReceiver {
    private var state: Arc[AsyncChanState[T]];

    private func __construct__(&self, state: Arc[AsyncChanState[T]]) -> void {
        self.state = move(state);
    }

    public func tryRecv(&const self) -> optional[T] {
        const s: &const AsyncChanState[T] = self.state.get();
        var item = optional[T]();
        var wake = optional[CompletionSource[void]]();
        {
            var g = s.mtx.lock();
            _ = &g;
            item = s.queue.popFront();
            if (item.hasValue() && !s.sendWaiters.isEmpty()) {
                wake = s.sendWaiters.popFront();
            }
        }
        if (wake.hasValue()) {
            wake.value().complete();
        }
        return item;
    }

    public async func recv(&const self) -> Task[optional[T]] {
        while (true) {
            const s: &const AsyncChanState[T] = self.state.get();
            var item = optional[T]();
            var wake = optional[CompletionSource[void]]();
            var isClosed = false;
            {
                var g = s.mtx.lock();
                _ = &g;
                item = s.queue.popFront();
                if (item.hasValue()) {
                    if (!s.sendWaiters.isEmpty()) {
                        wake = s.sendWaiters.popFront();
                    }
                } elif (s.closed) {
                    isClosed = true;
                }
            }
            if (wake.hasValue()) {
                wake.value().complete();
            }
            if (item.hasValue()) {
                return item;
            }
            if (isClosed) {
                return optional[T]();
            }
            const st = self.state.clone();
            await fromCallback[void](lambda[st = move(st)](src: CompletionSource[void]) -> func() -> void {
                const sh: &const AsyncChanState[T] = st.get();
                var g = sh.mtx.lock();
                _ = &g;
                if (!sh.queue.isEmpty() || sh.closed) {
                    src.complete();
                } else {
                    sh.recvWaiters.pushBack(src);
                }
                return lambda[src = move(src)]() -> void {
                    src.confirmStopped();
                };
            });
        }
    }

    public func clone(&const self) -> Self {
        return Self(self.state.clone());
    }

    public func __copy__(&const self) -> Self {
        return self.clone();
    }
}

template[T: type] where (isMovable(T))
public func asyncChannel(capacity: usize = 0) -> tuple[AsyncSender[T], AsyncReceiver[T]] {
    var st = Arc[AsyncChanState[T]].make(capacity);
    var rx = AsyncReceiver[T](st.clone());
    var tx = AsyncSender[T](move(st));
    return (move(tx), move(rx));
}

template[T: type] where (isMovable(T))
public func asyncOneshot() -> tuple[AsyncSender[T], AsyncReceiver[T]] {
    return asyncChannel[T](1);
}

// ============================================================================
// MultiThreadExecutor — Worker-thread pool executing independent Tasks in parallel
// ============================================================================

#[noncopyable]
public struct MultiThreadExecutor {
    private var sender: Sender[Task[void]];
    private var workers: List[VoidThreadHandle];

    public func __construct__(&self, workerCount: usize = 2) -> void {
        const count = if (workerCount == 0) cast[usize](1) else workerCount;
        var (tx, rx) = channel[Task[void]](0);
        self.sender = move(tx);
        self.workers = List[VoidThreadHandle].withCapacity(count);
        for (var i: usize = 0; i < count; i += 1) {
            const workerRx = rx.clone();
            var handle = Thread.spawnVoid(lambda[workerRx = move(workerRx)]() -> void {
                var exec = LocalExecutor();
                while (true) {
                    var nextTask = workerRx.recv();
                    if (!nextTask.hasValue()) {
                        break;
                    }
                    exec.run[void](nextTask.take());
                }
            });
            self.workers.push(move(handle));
        }
    }

    public func workerCount(&const self) -> usize {
        return self.workers.len();
    }

    public func spawn(&const self, task: Task[void]) -> void {
        _ = self.sender.send(move(task));
    }

    template[T: type]
    public func blockOn(&const self, task: Task[T]) -> T {
        return run[T](move(task));
    }

    public func shutdown(&self) -> void {
        self.sender.close();
        while (!self.workers.isEmpty()) {
            var w = self.workers.pop();
            w.take().join();
        }
    }

    public func __deinit__(&self) -> void {
        self.shutdown();
    }
}
