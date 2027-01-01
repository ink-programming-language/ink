// std.task.sync — Cancellation-safe DeferAction, WaitQueue, CancellationToken, AsyncNotify, AsyncSemaphore, and AsyncMutex.

from std.atomic import Atomic, MemoryOrder;
from std.collections import Deque, List;
from std.concurrency import RawMutex;
from std.memory import Arc;
from std.task import CompletionSource, Task, fromCallback;

// ============================================================================
// DeferAction — Non-generic RAII cancellation-relay guard
// ============================================================================

#[noncopyable]
public struct DeferAction {
    private var onDrop: optional[func() -> void];

    public func __construct__(&self, onDrop: func() -> void) -> void {
        self.onDrop = optional[func() -> void](move(onDrop));
    }

    public static func noop() -> Self {
        var out = Self();
        return out;
    }

    private func __construct__(&self) -> void {
        self.onDrop = optional[func() -> void]();
    }

    public func disarm(&self) -> void {
        self.onDrop = optional[func() -> void]();
    }

    private func runIfArmed(&self) -> void {
        if (self.onDrop.hasValue()) {
            var fn = self.onDrop.take();
            fn();
        }
    }

    public func __move_assign__(&self, other: &Self) -> void {
        if (addrOf(self) == addrOf(other)) {
            return;
        }
        self.runIfArmed();
        swap(self.onDrop, other.onDrop);
    }

    public func __deinit__(&self) -> void {
        self.runIfArmed();
    }
}

// ============================================================================
// Reusable cancellation-safe WaitQueue[T]
// ============================================================================

template[T: type]
#[noncopyable]
private struct WaitEntry {
    public var id: u64;
    public var source: CompletionSource[T];

    public func __construct__(&self, id: u64, source: CompletionSource[T]) -> void {
        self.id = id;
        self.source = move(source);
    }
}

template[T: type]
#[noncopyable]
public struct WaitQueue {
    private var nextId: u64;
    private var entries: Deque[WaitEntry[T]];

    public func __construct__(&self) -> void {
        self.nextId = 1;
        self.entries = Deque[WaitEntry[T]]();
    }

    public func push(&self, source: CompletionSource[T]) -> u64 {
        const id = self.nextId;
        self.nextId = self.nextId.wrappingAdd(1);
        if (self.nextId == 0) {
            self.nextId = 1;
        }
        self.entries.pushBack(WaitEntry[T](id, move(source)));
        return id;
    }

    public func removeById(&self, id: u64) -> bool {
        const n = self.entries.len();
        var found = false;
        for (var i: usize = 0; i < n; i += 1) {
            var eOpt = self.entries.popFront();
            var e = eOpt.take();
            if (!found && e.id == id) {
                found = true;
            } else {
                self.entries.pushBack(move(e));
            }
        }
        return found;
    }

    public func popFront(&self) -> optional[CompletionSource[T]] {
        var eOpt = self.entries.popFront();
        if (!eOpt.hasValue()) {
            return optional[CompletionSource[T]]();
        }
        var entry = eOpt.take();
        return optional[CompletionSource[T]](move(entry).source);
    }

    public func drainAll(&self) -> List[CompletionSource[T]] {
        var out = List[CompletionSource[T]].withCapacity(self.entries.len());
        while (!self.entries.isEmpty()) {
            var eOpt = self.entries.popFront();
            var entry = eOpt.take();
            out.push(move(entry).source);
        }
        return out;
    }

    public func isEmpty(&const self) -> bool {
        return self.entries.isEmpty();
    }
}

// ============================================================================
// CancellationSource & CancellationToken — Cooperative async cancellation
// ============================================================================

#[noncopyable, nonmovable]
private struct CancelState {
    public var mtx: RawMutex;
    public var cancelled: Atomic[u8];
    #[mutable]
    public var waiters: WaitQueue[void];

    public func __construct__(&self) -> void {
        self.mtx = RawMutex();
        self.cancelled = Atomic[u8](0);
        self.waiters = WaitQueue[void]();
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
            var id: u64 = 0;
            var alreadyCancelled = false;
            {
                var g = s.mtx.lock();
                _ = &g;
                if (s.cancelled.load(MemoryOrder.Acquire) != 0) {
                    alreadyCancelled = true;
                } else {
                    id = s.waiters.push(src);
                }
            }
            if (alreadyCancelled) {
                _ = src.complete();
                return lambda[src = move(src)]() -> void {
                    src.confirmStopped();
                };
            }
            return lambda[st = st.clone(), src = move(src), id]() -> void {
                const sh: &const CancelState = st.get();
                {
                    var g = sh.mtx.lock();
                    _ = &g;
                    _ = sh.waiters.removeById(id);
                }
                src.confirmStopped();
            };
        });
    }

    public func clone(&const self) -> Self {
        return Self(self.state.clone());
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
            toWake = s.waiters.drainAll();
        }
        for (var i: usize = 0; i < toWake.len(); i += 1) {
            _ = toWake[i].complete();
        }
    }

    public func clone(&const self) -> Self {
        return Self(self.state.clone());
    }
}

// ============================================================================
// AsyncNotify — Cancellation-safe single/broadcast async notification
// ============================================================================

#[noncopyable, nonmovable]
private struct NotifyState {
    public var mtx: RawMutex;
    #[mutable]
    public var storedPermits: usize;
    #[mutable]
    public var waiters: WaitQueue[DeferAction];

    public func __construct__(&self) -> void {
        self.mtx = RawMutex();
        self.storedPermits = 0;
        self.waiters = WaitQueue[DeferAction]();
    }
}

private func notifyOneState(state: &const Arc[NotifyState]) -> void {
    const s: &const NotifyState = state.get();
    while (true) {
        var waiter = optional[CompletionSource[DeferAction]]();
        {
            var g = s.mtx.lock();
            _ = &g;
            if (!s.waiters.isEmpty()) {
                waiter = s.waiters.popFront();
            } else {
                s.storedPermits = 1;
                return;
            }
        }
        if (waiter.hasValue()) {
            const relayState = state.clone();
            var token = DeferAction(lambda[relayState = move(relayState)]() -> void {
                notifyOneState(relayState);
            });
            var unused = waiter.value().tryComplete(move(token));
            if (!unused.hasValue()) {
                return;
            }
            var ret = unused.take();
            ret.disarm();
        }
    }
}

private func acquireNotifyAction(st: Arc[NotifyState]) -> Task[DeferAction] {
    return fromCallback[DeferAction](lambda[st = move(st)](src: CompletionSource[DeferAction]) -> func() -> void {
        const s: &const NotifyState = st.get();
        var id: u64 = 0;
        var immediate = false;
        {
            var g = s.mtx.lock();
            _ = &g;
            if (s.storedPermits > 0) {
                s.storedPermits -= 1;
                immediate = true;
            } else {
                id = s.waiters.push(src);
            }
        }
        if (immediate) {
            const relayState = st.clone();
            var tok = DeferAction(lambda[relayState = move(relayState)]() -> void {
                notifyOneState(relayState);
            });
            var unused = src.tryComplete(move(tok));
            if (unused.hasValue()) {
                var ret = unused.take();
                ret.disarm();
                notifyOneState(st);
            }
            return lambda[src = move(src)]() -> void {
                src.confirmStopped();
            };
        }
        return lambda[st = st.clone(), src = move(src), id]() -> void {
            const sh: &const NotifyState = st.get();
            {
                var g = sh.mtx.lock();
                _ = &g;
                _ = sh.waiters.removeById(id);
            }
            src.confirmStopped();
        };
    });
}

private async func waitNotifiedState(st: Arc[NotifyState]) -> Task[void] {
    var action = await acquireNotifyAction(move(st));
    action.disarm();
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
        notifyOneState(self.state);
    }

    public func notifyAll(&const self) -> void {
        const s: &const NotifyState = self.state.get();
        var toWake = List[CompletionSource[DeferAction]]();
        {
            var g = s.mtx.lock();
            _ = &g;
            toWake = s.waiters.drainAll();
        }
        for (var i: usize = 0; i < toWake.len(); i += 1) {
            var unused = toWake[i].tryComplete(DeferAction.noop());
            if (unused.hasValue()) {
                var ret = unused.take();
                ret.disarm();
            }
        }
    }

    public func notified(&const self) -> Task[void] {
        return waitNotifiedState(self.state.clone());
    }

    public func clone(&const self) -> Self {
        return Self(self.state.clone());
    }
}

// ============================================================================
// AsyncSemaphore & AsyncMutex[T] — Cancellation-safe async synchronization
// ============================================================================

#[noncopyable, nonmovable]
private struct AsyncSemState {
    public var mtx: RawMutex;
    #[mutable]
    public var permits: usize;
    #[mutable]
    public var waiters: WaitQueue[DeferAction];

    public func __construct__(&self, permits: usize) -> void {
        self.mtx = RawMutex();
        self.permits = permits;
        self.waiters = WaitQueue[DeferAction]();
    }
}

private func releasePermitToState(state: &const Arc[AsyncSemState]) -> void {
    const s: &const AsyncSemState = state.get();
    while (true) {
        var waiter = optional[CompletionSource[DeferAction]]();
        {
            var g = s.mtx.lock();
            _ = &g;
            if (!s.waiters.isEmpty()) {
                waiter = s.waiters.popFront();
            } else {
                s.permits += 1;
                return;
            }
        }
        if (waiter.hasValue()) {
            const relayState = state.clone();
            var guard = DeferAction(lambda[relayState = move(relayState)]() -> void {
                releasePermitToState(relayState);
            });
            var unused = waiter.value().tryComplete(move(guard));
            if (!unused.hasValue()) {
                return;
            }
            var ret = unused.take();
            ret.disarm();
        }
    }
}

private func acquireSemAction(st: Arc[AsyncSemState]) -> Task[DeferAction] {
    return fromCallback[DeferAction](lambda[st = move(st)](src: CompletionSource[DeferAction]) -> func() -> void {
        const s: &const AsyncSemState = st.get();
        var id: u64 = 0;
        var immediate = false;
        {
            var g = s.mtx.lock();
            _ = &g;
            if (s.permits > 0) {
                s.permits -= 1;
                immediate = true;
            } else {
                id = s.waiters.push(src);
            }
        }
        if (immediate) {
            const relayState = st.clone();
            var guard = DeferAction(lambda[relayState = move(relayState)]() -> void {
                releasePermitToState(relayState);
            });
            var unused = src.tryComplete(move(guard));
            if (unused.hasValue()) {
                var ret = unused.take();
                ret.disarm();
                releasePermitToState(st);
            }
            return lambda[src = move(src)]() -> void {
                src.confirmStopped();
            };
        }
        return lambda[st = st.clone(), src = move(src), id]() -> void {
            const sh: &const AsyncSemState = st.get();
            {
                var g = sh.mtx.lock();
                _ = &g;
                _ = sh.waiters.removeById(id);
            }
            src.confirmStopped();
        };
    });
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

    func dropPermit(&self) -> void {
        if (!self.active) {
            return;
        }
        self.active = false;
        releasePermitToState(self.state);
    }

    public func __move_assign__(&self, other: &Self) -> void {
        if (addrOf(self) == addrOf(other)) {
            return;
        }
        self.dropPermit();
        swap(self.state, other.state);
        self.active = other.active;
        other.active = false;
    }

    public func __deinit__(&self) -> void {
        self.dropPermit();
    }
}

private async func acquireSemPermitState(st: Arc[AsyncSemState]) -> Task[AsyncSemaphorePermit] {
    var action = await acquireSemAction(st.clone());
    action.disarm();
    return AsyncSemaphorePermit(move(st));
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

    // Clones Arc eagerly (never captures &const self across await) and guarantees zero leaked
    // permits across every cancellation interleaving via DeferAction.
    public func acquire(&const self) -> Task[AsyncSemaphorePermit] {
        return acquireSemPermitState(self.state.clone());
    }

    public func clone(&const self) -> Self {
        return Self(self.state.clone());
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

    public func __move_assign__(&self, other: &Self) -> void {
        if (addrOf(self) == addrOf(other)) {
            return;
        }
        // Release self's current permit immediately instead of deferring unlock until other drops.
        self.permit.dropPermit();
        swap(self.permit, other.permit);
        swap(self.inner, other.inner);
    }
}

template[T: type] where (isMovable(T))
private async func lockAsyncMutexInner(inner: Arc[AsyncMutexInner[T]]) -> Task[AsyncMutexGuard[T]] {
    var permit = await inner.get().sem.acquire();
    return AsyncMutexGuard[T](move(permit), move(inner));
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

    public func lock(&const self) -> Task[AsyncMutexGuard[T]] {
        return lockAsyncMutexInner[T](self.inner.clone());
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
}
