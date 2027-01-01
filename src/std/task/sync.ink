// std.task.sync — Cancellation-safe DeferAction, WaitQueue, CancellationToken, AsyncNotify, AsyncSemaphore, and AsyncMutex.

from std.atomic import Atomic, MemoryOrder, atomicThreadFence;
from std.collections import List;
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
// Reusable O(1) cancellation-safe WaitQueue[T] (indexed intrusive doubly-linked list)
// ============================================================================

private comptime const WaitNone: usize = usize.MAX;

template[T: type]
#[noncopyable]
private struct WaitNode {
    public var gen: u32;
    public var active: bool;
    public var prev: usize;
    public var next: usize;
    public var source: optional[CompletionSource[T]];

    public func __construct__(&self, gen: u32, source: CompletionSource[T]) -> void {
        self.gen = gen;
        self.active = true;
        self.prev = WaitNone;
        self.next = WaitNone;
        self.source = optional[CompletionSource[T]](move(source));
    }
}

template[T: type]
#[noncopyable]
public struct WaitQueue {
    private var nodes: List[WaitNode[T]];
    private var head: usize;
    private var tail: usize;
    private var freeHead: usize;
    private var liveCount: usize;
    private var nextGen: u32;

    public func __construct__(&self) -> void {
        self.nodes = List[WaitNode[T]]();
        self.head = WaitNone;
        self.tail = WaitNone;
        self.freeHead = WaitNone;
        self.liveCount = 0;
        self.nextGen = 1;
    }

    public func push(&self, source: CompletionSource[T]) -> u64 {
        const gen = self.nextGen;
        self.nextGen = self.nextGen.wrappingAdd(1);
        if (self.nextGen == 0) {
            self.nextGen = 1;
        }
        var idx: usize = WaitNone;
        if (self.freeHead != WaitNone) {
            idx = self.freeHead;
            self.freeHead = self.nodes[idx].next;
            self.nodes[idx].gen = gen;
            self.nodes[idx].active = true;
            self.nodes[idx].prev = self.tail;
            self.nodes[idx].next = WaitNone;
            self.nodes[idx].source = optional[CompletionSource[T]](move(source));
        } else {
            idx = self.nodes.len();
            self.nodes.push(WaitNode[T](gen, move(source)));
            self.nodes[idx].prev = self.tail;
            self.nodes[idx].next = WaitNone;
        }
        if (self.tail != WaitNone) {
            self.nodes[self.tail].next = idx;
        } else {
            self.head = idx;
        }
        self.tail = idx;
        self.liveCount += 1;
        return (cast[u64](gen) << 32) | cast[u64](cast[u32](idx));
    }

    private func unlinkNode(&self, idx: usize) -> void {
        const p = self.nodes[idx].prev;
        const n = self.nodes[idx].next;
        if (p != WaitNone) {
            self.nodes[p].next = n;
        } else {
            self.head = n;
        }
        if (n != WaitNone) {
            self.nodes[n].prev = p;
        } else {
            self.tail = p;
        }
        self.nodes[idx].active = false;
        self.nodes[idx].prev = WaitNone;
        self.nodes[idx].next = self.freeHead;
        self.freeHead = idx;
        self.liveCount -= 1;
    }

    public func removeById(&self, id: u64) -> bool {
        const idx = cast[usize](cast[u32](id & 0xFFFFFFFF));
        const gen = cast[u32](id >> 32);
        if (idx >= self.nodes.len()) {
            return false;
        }
        if (!self.nodes[idx].active || self.nodes[idx].gen != gen) {
            return false;
        }
        self.nodes[idx].source.reset();
        self.unlinkNode(idx);
        return true;
    }

    public func popFront(&self) -> optional[CompletionSource[T]] {
        if (self.head == WaitNone) {
            return optional[CompletionSource[T]]();
        }
        const idx = self.head;
        var src = self.nodes[idx].source.take();
        self.unlinkNode(idx);
        return optional[CompletionSource[T]](move(src));
    }

    public func drainAll(&self) -> List[CompletionSource[T]] {
        var out = List[CompletionSource[T]].withCapacity(self.liveCount);
        while (self.head != WaitNone) {
            const idx = self.head;
            out.push(self.nodes[idx].source.take());
            self.unlinkNode(idx);
        }
        return out;
    }

    public func isEmpty(&const self) -> bool {
        return self.liveCount == 0;
    }
}

private async func readyVoidTask() -> Task[void] {}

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
        if (self.isCancelled()) {
            return readyVoidTask();
        }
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
// AsyncNotify — Cancellation-safe single/broadcast async notification (atomic fast path)
// ============================================================================

#[noncopyable, nonmovable]
private struct NotifyState {
    public var storedPermits: Atomic[u8];
    public var waiterCount: Atomic[usize];
    public var mtx: RawMutex;
    #[mutable]
    public var waiters: WaitQueue[DeferAction];

    public func __construct__(&self) -> void {
        self.storedPermits = Atomic[u8](0);
        self.waiterCount = Atomic[usize](0);
        self.mtx = RawMutex();
        self.waiters = WaitQueue[DeferAction]();
    }
}

private func notifyOneState(state: &const Arc[NotifyState]) -> void {
    const s: &const NotifyState = state.get();
    if (s.waiterCount.load(MemoryOrder.Acquire) == 0) {
        s.storedPermits.store(1, MemoryOrder.Release);
        atomicThreadFence(MemoryOrder.SeqCst);
        if (s.waiterCount.load(MemoryOrder.Acquire) == 0) {
            return;
        }
        // A waiter raced with our fast store; consume our stored permit if still present and wake under lock.
        if (s.storedPermits.exchange(0, MemoryOrder.AcqRel) == 0) {
            return;
        }
    }
    while (true) {
        var waiter = optional[CompletionSource[DeferAction]]();
        {
            var g = s.mtx.lock();
            _ = &g;
            if (!s.waiters.isEmpty()) {
                waiter = s.waiters.popFront();
                _ = s.waiterCount.fetchSub(1, MemoryOrder.Release);
            } else {
                s.storedPermits.store(1, MemoryOrder.Release);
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
            if (s.storedPermits.exchange(0, MemoryOrder.AcqRel) != 0) {
                immediate = true;
            } else {
                id = s.waiters.push(src);
                _ = s.waiterCount.fetchAdd(1, MemoryOrder.SeqCst);
                // Re-check stored permit after publishing waiterCount (closes race with lock-free notifyOne).
                if (s.storedPermits.exchange(0, MemoryOrder.AcqRel) != 0) {
                    if (s.waiters.removeById(id)) {
                        _ = s.waiterCount.fetchSub(1, MemoryOrder.Release);
                    }
                    immediate = true;
                }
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
                if (sh.waiters.removeById(id)) {
                    _ = sh.waiterCount.fetchSub(1, MemoryOrder.Release);
                }
            }
            src.confirmStopped();
        };
    });
}

private async func waitNotifiedState(st: Arc[NotifyState]) -> Task[void] {
    if (st.get().storedPermits.exchange(0, MemoryOrder.AcqRel) != 0) {
        return;
    }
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
        if (s.waiterCount.load(MemoryOrder.Acquire) == 0) {
            return;
        }
        var toWake = List[CompletionSource[DeferAction]]();
        {
            var g = s.mtx.lock();
            _ = &g;
            toWake = s.waiters.drainAll();
            _ = s.waiterCount.fetchSub(toWake.len(), MemoryOrder.Release);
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
        if (self.state.get().storedPermits.exchange(0, MemoryOrder.AcqRel) != 0) {
            return readyVoidTask();
        }
        return waitNotifiedState(self.state.clone());
    }

    public func clone(&const self) -> Self {
        return Self(self.state.clone());
    }
}

// ============================================================================
// AsyncSemaphore & AsyncMutex[T] — Lock-free fast paths + cancellation safety
// ============================================================================

#[noncopyable, nonmovable]
private struct AsyncSemState {
    public var permits: Atomic[usize];
    public var waiterCount: Atomic[usize];
    public var mtx: RawMutex;
    #[mutable]
    public var waiters: WaitQueue[DeferAction];

    public func __construct__(&self, permits: usize) -> void {
        self.permits = Atomic[usize](permits);
        self.waiterCount = Atomic[usize](0);
        self.mtx = RawMutex();
        self.waiters = WaitQueue[DeferAction]();
    }
}

private func tryTakeSemPermit(s: &const AsyncSemState) -> bool {
    var cur = s.permits.load(MemoryOrder.Acquire);
    while (cur > 0) {
        const (ok, observed) = s.permits.compareExchangeWeakObserved(cur, cur - 1, MemoryOrder.AcqRel, MemoryOrder.Acquire);
        if (ok) {
            return true;
        }
        cur = observed;
    }
    return false;
}

private func releasePermitToState(state: &const Arc[AsyncSemState]) -> void {
    const s: &const AsyncSemState = state.get();
    if (s.waiterCount.load(MemoryOrder.Acquire) == 0) {
        _ = s.permits.fetchAdd(1, MemoryOrder.Release);
        atomicThreadFence(MemoryOrder.SeqCst);
        if (s.waiterCount.load(MemoryOrder.Acquire) == 0) {
            return;
        }
        if (!tryTakeSemPermit(s)) {
            return;
        }
    }
    while (true) {
        var waiter = optional[CompletionSource[DeferAction]]();
        {
            var g = s.mtx.lock();
            _ = &g;
            if (!s.waiters.isEmpty()) {
                waiter = s.waiters.popFront();
                _ = s.waiterCount.fetchSub(1, MemoryOrder.Release);
            } else {
                _ = s.permits.fetchAdd(1, MemoryOrder.Release);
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
            if (tryTakeSemPermit(s)) {
                immediate = true;
            } else {
                id = s.waiters.push(src);
                _ = s.waiterCount.fetchAdd(1, MemoryOrder.SeqCst);
                if (tryTakeSemPermit(s)) {
                    if (s.waiters.removeById(id)) {
                        _ = s.waiterCount.fetchSub(1, MemoryOrder.Release);
                    }
                    immediate = true;
                }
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
                if (sh.waiters.removeById(id)) {
                    _ = sh.waiterCount.fetchSub(1, MemoryOrder.Release);
                }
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
    if (!tryTakeSemPermit(st.get())) {
        var action = await acquireSemAction(st.clone());
        action.disarm();
    }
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
        return self.state.get().permits.load(MemoryOrder.Acquire);
    }

    public func tryAcquire(&const self) -> optional[AsyncSemaphorePermit] {
        if (!tryTakeSemPermit(self.state.get())) {
            return optional[AsyncSemaphorePermit]();
        }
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
    var fast = inner.get().sem.tryAcquire();
    if (fast.hasValue()) {
        return AsyncMutexGuard[T](fast.take(), move(inner));
    }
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
