// std.task — Task handle, local executor, combinators, and thread pool (docs/std/task.md).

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

// Runtime slots contain one live value until it is moved out or dropped.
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

// Task results are void, movable values, or references. A single-field
// tuple stores the complete reference binding (including an interface view)
// without creating a pointer-to-reference or moving the borrowed object.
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

// Race and timeout transfer the same owned payload into their result wrappers.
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
public struct CompletionSource {
    private var state: *u8;

    private func __construct__(&self, state: *u8) -> void {
        self.state = state;
    }

    public func __copy__(&const self) -> Self {
        return Self(rtCompletionRetain(self.state));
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
        // Pass (entry, input) directly into the C job's owned input slot (single allocation, no double-boxing).
        var payload = ResultSlot[JobPayload[A, R]](value = (entry, move(input)));
        const inputLayout = slotLayout[JobPayload[A, R]]();
        const resultLayout = slotLayout[R]();
        var f: *u8 = nullptr;
        var d: *const u8 = nullptr;
        rtThreadPoolSubmit(self.state, self.state, ptrCast[*u8](addrOf(payload.value)), inputLayout.size, inputLayout.align, inputLayout.drop, resultLayout.size, resultLayout.align, resultLayout.drop, invokeJob[A, R], addrOf(f), addrOf(d));
        return Task[R](f, d);
    }

    public func __deinit__(&self) -> void {
        if (self.state != nullptr) {
            rtThreadPoolDestroy(self.state);
            self.state = nullptr;
        }
    }
}
