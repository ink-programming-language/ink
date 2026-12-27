// std.task — Task handle, local executor, combinators, and thread pool interfaces (docs/std/task.md).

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
        swap(&self.frame, &other.frame);
        swap(&self.dispatch, &other.dispatch);
    }

    public func __deinit__(&self) -> void {}
}

template[T: type]
public func run(task: Task[T]) -> T {
    _ = move(task);
    while (true) {}
}

public enum RunState {
    case Pending, Completed, Cancelled;
}

#[noncopyable]
public struct LocalExecutor {
    private var state: *u8;

    public func __construct__(&self) -> void {
        self.state = nullptr;
    }

    template[T: type]
    public func run(&self, task: Task[T]) -> T {
        _ = self;
        _ = move(task);
        while (true) {}
    }

    public func start(&self, task: Task[void]) -> void {
        _ = self;
        _ = move(task);
    }

    public func tick(&self) -> RunState {
        _ = self;
        return RunState.Completed;
    }

    public func requestCancel(&self) -> void {
        _ = self;
    }

    public func __deinit__(&self) -> void {
        _ = self;
    }
}

public func yieldNow() -> Task[void] {
    while (true) {}
}

public func sleep(milliseconds: u64) -> Task[void] {
    _ = milliseconds;
    while (true) {}
}

template[Ts: type...]
public func join(tasks: Task[Ts]...) -> Task[tuple[(comptime if (Ts == void) tuple[] else Ts)...]] {
    while (true) {}
}

#[noncopyable, nonmovable]
public struct TaskGroup {
    private var state: *u8;

    public func __construct__(&self) -> void {
        self.state = nullptr;
    }

    template[T: type]
    public func spawn(&self, task: Task[T]) -> JoinHandle[T] {
        _ = self;
        _ = move(task);
        while (true) {}
    }

    public func requestCancel(&self) -> void {
        _ = self;
    }

    public func finish(&self) -> Task[void] {
        _ = self;
        while (true) {}
    }

    public func __deinit__(&self) -> void {
        _ = self;
    }
}

template[T: type]
#[noncopyable]
public struct JoinHandle {
    private var state: *u8;

    public func requestCancel(&self) -> void {
        _ = self;
    }

    public func __deinit__(&self) -> void {
        _ = self;
    }
}

template[T: type]
public func wait(handle: JoinHandle[T]) -> Task[T] {
    _ = move(handle);
    while (true) {}
}

template[T: type]
#[noncopyable]
public struct RaceResult {
    public const index: usize;
    private var state: *u8;

    public func take(self) -> T {
        _ = self;
        while (true) {}
    }

    public func __deinit__(&self) -> void {
        _ = self;
    }
}

template[T: type, Ts: type...] where ((Ts == T)...)
public func race(first: Task[T], rest: Task[Ts]...) -> Task[RaceResult[T]] {
    _ = move(first);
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
        _ = self;
        while (true) {}
    }

    public func __deinit__(&self) -> void {
        _ = self;
    }
}

template[T: type]
public func timeout(task: Task[T], milliseconds: u64) -> Task[TimeoutResult[T]] {
    _ = move(task);
    _ = milliseconds;
    while (true) {}
}

template[T: type]
public struct CompletionSource {
    private var state: *u8;

    public func __copy__(&const self) -> Self {
        return Self(self.state);
    }

    public func __deinit__(&self) -> void {
        _ = self;
    }

    comptime if (T == void) ${
        public func complete(&const self) -> void {
            _ = self;
        }
    } else ${
        public func complete(&const self, value: T) -> void {
            _ = self;
            _ = move(value);
        }
    }

    public func confirmStopped(&const self) -> void {
        _ = self;
    }
}

template[T: type]
public func fromCallback(start: func(CompletionSource[T]) -> func() -> void) -> Task[T] {
    _ = move(start);
    while (true) {}
}

#[noncopyable]
public struct ThreadPool {
    private var state: *u8;

    public func __construct__(&self, workers: usize) -> void {
        _ = workers;
        self.state = nullptr;
    }

    template[A: type, R: type] where (isMovable(A))
    public func submit(&self, entry: func_ptr(A) -> R, input: A) -> Task[R] {
        _ = self;
        _ = entry;
        _ = move(input);
        while (true) {}
    }

    public func __deinit__(&self) -> void {
        _ = self;
    }
}
