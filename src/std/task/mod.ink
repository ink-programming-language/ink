// std.task — Task handle, local executor, combinators, and thread pool (docs/std/task.md).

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
private func rtGroupSpawn(group: *u8, frame: *u8, dispatch: *const u8, resSize: usize, resAlign: usize, resDrop: *const u8) -> *u8;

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

#[abi("C"), linkImport("__ink_timeout_create")]
private func rtTimeoutCreate(frame: *u8, dispatch: *const u8, ms: u64, resSize: usize, resAlign: usize, resDrop: *const u8, outFrame: **u8, outDispatch: **const u8) -> void;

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

#[abi("C"), linkImport("__ink_threadpool_create")]
private func rtThreadPoolCreate(workers: usize) -> *u8;

#[abi("C"), linkImport("__ink_threadpool_destroy")]
private func rtThreadPoolDestroy(pool: *u8) -> void;

#[abi("C"), linkImport("__ink_trap")]
private func rtTrap(code: u32) -> void;

template[T: type]
#[noncopyable]
public struct Task {
    private var frame: *u8;
    private var dispatch: *const u8;

    private func __construct__(&self, frame: *u8, dispatch: *const u8) -> void {
        self.frame = frame;
        self.dispatch = dispatch;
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
        const f = task.frame;
        const d = task.dispatch;
        task.frame = nullptr;
        task.dispatch = nullptr;
        comptime if (T == void) ${
            rtExecutorRun(self.state, f, d, nullptr);
            return;
        } else ${
            const buf = allocBuffer[T](1);
            const rawOut = ptrCast[*u8](buf.asMutPtr());
            rtExecutorRun(self.state, f, d, rawOut);
            var result = move(*buf.asMutPtr());
            freeBuffer[T](buf);
            return result;
        }
    }

    public func start(&self, task: Task[void]) -> void {
        const f = task.frame;
        const d = task.dispatch;
        task.frame = nullptr;
        task.dispatch = nullptr;
        rtExecutorStart(self.state, f, d);
    }

    public func tick(&self) -> RunState {
        const code = rtExecutorTick(self.state);
        if (code == 1) {
            return RunState.Completed;
        }
        if (code == 2) {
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

template[Ts: type...]
public func join(tasks: Task[Ts]...) -> Task[tuple[(comptime if (Ts == void) tuple[] else Ts)...]] {
    _ = tasks;
    rtTrap(11);
    while (true) {}
}

#[noncopyable, nonmovable]
public struct TaskGroup {
    private var state: *u8;

    public func __construct__(&self) -> void {
        self.state = rtGroupCreate();
    }

    template[T: type]
    public func spawn(&self, task: Task[T]) -> JoinHandle[T] {
        const f = task.frame;
        const d = task.dispatch;
        task.frame = nullptr;
        task.dispatch = nullptr;
        comptime if (T == void) ${
            const h = rtGroupSpawn(self.state, f, d, 0, 1, nullptr);
            return JoinHandle[T](h);
        } else ${
            const ti = typeInfo(T);
            const h = rtGroupSpawn(self.state, f, d, ti.size, ti.align, nullptr);
            return JoinHandle[T](h);
        }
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
#[noncopyable]
public struct RaceResult {
    public const index: usize;
    private var state: *u8;

    public func take(self) -> T {
        _ = self;
        rtTrap(11);
        while (true) {}
    }

    public func __deinit__(&self) -> void {
        _ = self;
    }
}

template[T: type, Ts: type...] where ((Ts == T)...)
public func race(first: Task[T], rest: Task[Ts]...) -> Task[RaceResult[T]] {
    _ = move(first);
    _ = rest;
    rtTrap(11);
    while (true) {}
}

template[T: type]
#[noncopyable]
public struct TimeoutResult {
    private var state: *u8;

    public func timedOut(&const self) -> bool {
        return self.state == nullptr;
    }

    public func take(self) -> T {
        if (self.state == nullptr) {
            rtTrap(11);
        }
        const ptr = self.state;
        self.state = nullptr;
        comptime if (T == void) ${
            return;
        } else ${
            const typed = ptrCast[*T](ptr);
            var val = move(*typed);
            const slice = mut_slice[T].fromRawParts(typed, 1);
            freeBuffer[T](slice);
            return val;
        }
    }

    public func __deinit__(&self) -> void {
        if (self.state != nullptr) {
            const ptr = self.state;
            self.state = nullptr;
            comptime if (T != void) ${
                const typed = ptrCast[*T](ptr);
                var dropped = move(*typed);
                _ = move(dropped);
                const slice = mut_slice[T].fromRawParts(typed, 1);
                freeBuffer[T](slice);
            }
        }
    }
}

template[T: type]
public func timeout(task: Task[T], milliseconds: u64) -> Task[TimeoutResult[T]] {
    const f = task.frame;
    const d = task.dispatch;
    task.frame = nullptr;
    task.dispatch = nullptr;
    var outF: *u8 = nullptr;
    var outD: *const u8 = nullptr;
    comptime if (T == void) ${
        rtTimeoutCreate(f, d, milliseconds, 0, 1, nullptr, addrOf(outF), addrOf(outD));
    } else ${
        const ti = typeInfo(T);
        rtTimeoutCreate(f, d, milliseconds, ti.size, ti.align, nullptr, addrOf(outF), addrOf(outD));
    }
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
                _ = new[ptrCast[*T](slot)] T(move(value));
                rtCompletionFinishPublish(self.state);
            }
        }
    }

    public func confirmStopped(&const self) -> void {
        rtCompletionConfirmStopped(self.state);
    }
}

template[T: type]
public func fromCallback(start: func(CompletionSource[T]) -> func() -> void) -> Task[T] {
    _ = move(start);
    rtTrap(11);
    while (true) {}
}

#[noncopyable]
public struct ThreadPool {
    private var state: *u8;

    public func __construct__(&self, workers: usize) -> void {
        self.state = rtThreadPoolCreate(workers);
    }

    template[A: type, R: type] where (isMovable(A))
    public func submit(&self, entry: func_ptr(A) -> R, input: A) -> Task[R] {
        _ = self;
        _ = entry;
        _ = move(input);
        rtTrap(11);
        while (true) {}
    }

    public func __deinit__(&self) -> void {
        if (self.state != nullptr) {
            rtThreadPoolDestroy(self.state);
            self.state = nullptr;
        }
    }
}
