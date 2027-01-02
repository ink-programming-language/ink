// std.concurrency — RawMutex, Mutex[T], RawRwLock, RwLock[T], Condvar, Semaphore, Barrier, Latch, Once/OnceCell/LazyLock, OS Threads, TLS, sync Channels, and re-exported std.atomic primitives.

from std.core import MaybeUninit, Result, trapCapacityOverflow, trapContractAssertion;
from std.atomic import Atomic as _Atomic, AtomicPtr as _AtomicPtr, MemoryOrder as _MemoryOrder, atomicThreadFence as _atomicThreadFence, spinLoopHint as _spinLoopHint;
from std.collections import Deque;
from std.debug import panic;
from std.io import IoError;
from std.memory import Arc;
from std.time import Duration, Instant;

// ============================================================================
// Re-exports from std.atomic for convenience
// ============================================================================

public using MemoryOrder = _MemoryOrder;

template[T: type]
public using Atomic = _Atomic[T];

template[T: type]
public using AtomicPtr = _AtomicPtr[T];

public using AtomicBool = _Atomic[bool];
public using AtomicI8 = _Atomic[i8];
public using AtomicU8 = _Atomic[u8];
public using AtomicI16 = _Atomic[i16];
public using AtomicU16 = _Atomic[u16];
public using AtomicI32 = _Atomic[i32];
public using AtomicU32 = _Atomic[u32];
public using AtomicI64 = _Atomic[i64];
public using AtomicU64 = _Atomic[u64];
public using AtomicIsize = _Atomic[isize];
public using AtomicUsize = _Atomic[usize];

public func atomicThreadFence(order: MemoryOrder) -> void {
    _atomicThreadFence(order);
}

public func spinLoopHint() -> void {
    _spinLoopHint();
}

// ============================================================================
// Runtime C ABI bindings
// ============================================================================

#[abi("C"), linkImport("__ink_mutex_init")]
private func rtMutexInit(raw: *u8) -> void;

#[abi("C"), linkImport("__ink_mutex_destroy")]
private func rtMutexDestroy(raw: *u8) -> void;

#[abi("C"), linkImport("__ink_mutex_lock")]
private func rtMutexLock(raw: *u8) -> void;

#[abi("C"), linkImport("__ink_mutex_try_lock")]
private func rtMutexTryLock(raw: *u8) -> bool;

#[abi("C"), linkImport("__ink_mutex_unlock")]
private func rtMutexUnlock(raw: *u8) -> void;

#[abi("C"), linkImport("__ink_rwlock_init")]
private func rtRwLockInit(raw: *u8) -> void;

#[abi("C"), linkImport("__ink_rwlock_destroy_inline")]
private func rtRwLockDestroyInline(rw: *u8) -> void;

#[abi("C"), linkImport("__ink_rwlock_read_lock")]
private func rtRwLockReadLock(rw: *u8) -> void;

#[abi("C"), linkImport("__ink_rwlock_try_read_lock")]
private func rtRwLockTryReadLock(rw: *u8) -> bool;

#[abi("C"), linkImport("__ink_rwlock_read_unlock")]
private func rtRwLockReadUnlock(rw: *u8) -> void;

#[abi("C"), linkImport("__ink_rwlock_write_lock")]
private func rtRwLockWriteLock(rw: *u8) -> void;

#[abi("C"), linkImport("__ink_rwlock_try_write_lock")]
private func rtRwLockTryWriteLock(rw: *u8) -> bool;

#[abi("C"), linkImport("__ink_rwlock_write_unlock")]
private func rtRwLockWriteUnlock(rw: *u8) -> void;

#[abi("C"), linkImport("__ink_condvar_init")]
private func rtCondvarInit(raw: *u8) -> void;

#[abi("C"), linkImport("__ink_condvar_destroy_inline")]
private func rtCondvarDestroyInline(cv: *u8) -> void;

#[abi("C"), linkImport("__ink_condvar_wait")]
private func rtCondvarWait(cv: *u8, rawMutex: *u8) -> void;

#[abi("C"), linkImport("__ink_condvar_wait_ns")]
private func rtCondvarWaitNs(cv: *u8, rawMutex: *u8, nanos: u64) -> bool;

#[abi("C"), linkImport("__ink_condvar_notify_one")]
private func rtCondvarNotifyOne(cv: *u8) -> void;

#[abi("C"), linkImport("__ink_condvar_notify_all")]
private func rtCondvarNotifyAll(cv: *u8) -> void;

private using NativeThreadEntry = #[abi("C")] func(*u8) -> void;

#[abi("C"), linkImport("__ink_thread_spawn")]
private func rtThreadSpawn(entry: NativeThreadEntry, arg: *u8, outErr: *i32) -> *u8;

#[abi("C"), linkImport("__ink_thread_join")]
private func rtThreadJoin(handle: *u8) -> i32;

#[abi("C"), linkImport("__ink_thread_detach")]
private func rtThreadDetach(handle: *u8) -> void;

#[abi("C"), linkImport("__ink_thread_current_id")]
private func rtThreadCurrentId() -> u64;

#[abi("C"), linkImport("__ink_thread_yield")]
private func rtThreadYield() -> void;

#[abi("C"), linkImport("__ink_time_sleep_ns")]
private func rtTimeSleepNs(nanos: u64) -> void;

public using NativeTlsDestructor = #[abi("C")] func(*u8) -> void;

#[abi("C"), linkImport("__ink_tls_create")]
private func rtTlsCreate() -> u64;

#[abi("C"), linkImport("__ink_tls_create_with_dtor")]
private func rtTlsCreateWithDtor(dtor: NativeTlsDestructor) -> u64;

#[abi("C"), linkImport("__ink_tls_destroy")]
private func rtTlsDestroy(key: u64) -> void;

#[abi("C"), linkImport("__ink_tls_get")]
private func rtTlsGet(key: u64) -> *u8;

#[abi("C"), linkImport("__ink_tls_set")]
private func rtTlsSet(key: u64, val: *u8) -> void;

comptime {
    if (typeInfo(array[u64, 20]).size.value() != 160 || typeInfo(array[u64, 20]).align.value() != 8) {
        compileError("RawMutex inline storage ABI mismatch: expected 160 bytes with 8-byte alignment");
    }
    if (typeInfo(array[u64, 28]).size.value() != 224 || typeInfo(array[u64, 28]).align.value() != 8) {
        compileError("RawRwLock inline storage ABI mismatch: expected 224 bytes with 8-byte alignment");
    }
    if (typeInfo(array[u64, 16]).size.value() != 128 || typeInfo(array[u64, 16]).align.value() != 8) {
        compileError("Condvar inline storage ABI mismatch: expected 128 bytes with 8-byte alignment");
    }
}

// ============================================================================
// RawMutex & RawMutexGuard — Unwrapped OS mutex primitive
// ============================================================================

#[noncopyable, nonmovable]
public struct RawMutex {
    // 160 bytes, 8-byte aligned inline storage matching INK_MUTEX_STORAGE_BYTES / INK_MUTEX_STORAGE_ALIGN.
    #[mutable]
    private var storage: array[u64, 20];

    public func __construct__(&self) -> void {
        self.storage = [0; 20];
        rtMutexInit(ptrCast[*u8](addrOf(self.storage)));
    }

    public func lock(&const self) -> RawMutexGuard {
        const raw = ptrCast[*u8](addrOf(self.storage));
        rtMutexLock(raw);
        return RawMutexGuard(raw);
    }

    public func tryLock(&const self) -> optional[RawMutexGuard] {
        const raw = ptrCast[*u8](addrOf(self.storage));
        if (rtMutexTryLock(raw)) {
            return optional[RawMutexGuard](RawMutexGuard(raw));
        }
        return optional[RawMutexGuard]();
    }

    public func __deinit__(&self) -> void {
        rtMutexDestroy(ptrCast[*u8](addrOf(self.storage)));
    }
}

#[noncopyable]
public struct RawMutexGuard {
    private var raw: *u8;

    private func __construct__(&self, raw: *u8) -> void {
        self.raw = raw;
    }

    func rawMutexPtr(&const self) -> *u8 {
        return self.raw;
    }

    func unlockNow(&self) -> void {
        if (self.raw != nullptr) {
            rtMutexUnlock(self.raw);
            self.raw = nullptr;
        }
    }

    public func __move_assign__(&self, other: &Self) -> void {
        if (addrOf(self) == addrOf(other)) {
            return;
        }
        if (self.raw != nullptr) {
            rtMutexUnlock(self.raw);
        }
        self.raw = other.raw;
        other.raw = nullptr;
    }

    public func __deinit__(&self) -> void {
        if (self.raw != nullptr) {
            rtMutexUnlock(self.raw);
            self.raw = nullptr;
        }
    }
}

// ============================================================================
// Mutex[T] & MutexGuard[T] — Data-owning Mutex with RAII guard access
// ============================================================================

template[T: type]
#[noncopyable]
public struct MutexGuard {
    private var guard: RawMutexGuard;
    private var data: *T;

    private func __construct__(&self, guard: RawMutexGuard, data: *T) -> void {
        self.guard = move(guard);
        self.data = data;
    }

    public func get(&const self) -> &const T {
        return *self.data;
    }

    public func getMut(&self) -> &T {
        return *self.data;
    }

    public func __deref__(&const self) -> &const T {
        return *self.data;
    }

    public func __deref__(&self) -> &T {
        return *self.data;
    }

    func rawMutexPtr(&const self) -> *u8 {
        return self.guard.rawMutexPtr();
    }

    public func __move_assign__(&self, other: &Self) -> void {
        if (addrOf(self) == addrOf(other)) {
            return;
        }
        // Release self's current mutex immediately instead of deferring unlock until other drops.
        self.guard.unlockNow();
        swap(self.guard, other.guard);
        self.data = other.data;
        other.data = nullptr;
    }
}

template[T: type]
#[noncopyable, nonmovable]
public struct Mutex {
    private var mtx: RawMutex;
    #[mutable]
    private var data: T;

    comptime if (isMovable(T)) ${
        public func __construct__(&self, value: T) -> void {
            self.mtx = RawMutex();
            self.data = move(value);
        }
    }

    public func lock(&const self) -> MutexGuard[T] {
        var g = self.mtx.lock();
        return MutexGuard[T](move(g), addrOf(self.data));
    }

    public func tryLock(&const self) -> optional[MutexGuard[T]] {
        var g = self.mtx.tryLock();
        if (!g.hasValue()) {
            return optional[MutexGuard[T]]();
        }
        return optional[MutexGuard[T]](MutexGuard[T](g.take(), addrOf(self.data)));
    }

    public func getMut(&self) -> &T {
        return self.data;
    }
}

// ============================================================================
// RawRwLock & RwLock[T] — Reader-Writer Lock (zero-alloc inline storage)
// ============================================================================

#[noncopyable, nonmovable]
public struct RawRwLock {
    // 224 bytes, 8-byte aligned inline storage matching INK_RWLOCK_STORAGE_BYTES / INK_RWLOCK_STORAGE_ALIGN.
    #[mutable]
    private var storage: array[u64, 28];

    public func __construct__(&self) -> void {
        self.storage = [0; 28];
        rtRwLockInit(ptrCast[*u8](addrOf(self.storage)));
    }

    func rawHandle(&const self) -> *u8 {
        return ptrCast[*u8](addrOf(self.storage));
    }

    public func readLock(&const self) -> void { rtRwLockReadLock(self.rawHandle()); }
    public func tryReadLock(&const self) -> bool { return rtRwLockTryReadLock(self.rawHandle()); }
    public func readUnlock(&const self) -> void { rtRwLockReadUnlock(self.rawHandle()); }
    public func writeLock(&const self) -> void { rtRwLockWriteLock(self.rawHandle()); }
    public func tryWriteLock(&const self) -> bool { return rtRwLockTryWriteLock(self.rawHandle()); }
    public func writeUnlock(&const self) -> void { rtRwLockWriteUnlock(self.rawHandle()); }

    public func __deinit__(&self) -> void {
        rtRwLockDestroyInline(ptrCast[*u8](addrOf(self.storage)));
    }
}

template[T: type]
#[noncopyable]
public struct RwLockReadGuard {
    private var rw: *u8;
    private var data: *const T;

    private func __construct__(&self, rw: *u8, data: *const T) -> void {
        self.rw = rw;
        self.data = data;
    }

    public func get(&const self) -> &const T { return *self.data; }
    public func __deref__(&const self) -> &const T { return *self.data; }

    public func __move_assign__(&self, other: &Self) -> void {
        if (addrOf(self) == addrOf(other)) { return; }
        if (self.rw != nullptr) { rtRwLockReadUnlock(self.rw); }
        self.rw = other.rw;
        self.data = other.data;
        other.rw = nullptr;
        other.data = nullptr;
    }

    public func __deinit__(&self) -> void {
        if (self.rw != nullptr) {
            rtRwLockReadUnlock(self.rw);
            self.rw = nullptr;
        }
    }
}

template[T: type]
#[noncopyable]
public struct RwLockWriteGuard {
    private var rw: *u8;
    private var data: *T;

    private func __construct__(&self, rw: *u8, data: *T) -> void {
        self.rw = rw;
        self.data = data;
    }

    public func get(&const self) -> &const T { return *self.data; }
    public func getMut(&self) -> &T { return *self.data; }
    public func __deref__(&const self) -> &const T { return *self.data; }
    public func __deref__(&self) -> &T { return *self.data; }

    public func __move_assign__(&self, other: &Self) -> void {
        if (addrOf(self) == addrOf(other)) { return; }
        if (self.rw != nullptr) { rtRwLockWriteUnlock(self.rw); }
        self.rw = other.rw;
        self.data = other.data;
        other.rw = nullptr;
        other.data = nullptr;
    }

    public func __deinit__(&self) -> void {
        if (self.rw != nullptr) {
            rtRwLockWriteUnlock(self.rw);
            self.rw = nullptr;
        }
    }
}

template[T: type]
#[noncopyable, nonmovable]
public struct RwLock {
    private var raw: RawRwLock;
    #[mutable]
    private var data: T;

    comptime if (isMovable(T)) ${
        public func __construct__(&self, value: T) -> void {
            self.raw = RawRwLock();
            self.data = move(value);
        }
    }

    public func read(&const self) -> RwLockReadGuard[T] {
        self.raw.readLock();
        return RwLockReadGuard[T](self.raw.rawHandle(), addrOf(self.data));
    }

    public func tryRead(&const self) -> optional[RwLockReadGuard[T]] {
        if (!self.raw.tryReadLock()) {
            return optional[RwLockReadGuard[T]]();
        }
        return optional[RwLockReadGuard[T]](RwLockReadGuard[T](self.raw.rawHandle(), addrOf(self.data)));
    }

    public func write(&const self) -> RwLockWriteGuard[T] {
        self.raw.writeLock();
        return RwLockWriteGuard[T](self.raw.rawHandle(), addrOf(self.data));
    }

    public func tryWrite(&const self) -> optional[RwLockWriteGuard[T]] {
        if (!self.raw.tryWriteLock()) {
            return optional[RwLockWriteGuard[T]]();
        }
        return optional[RwLockWriteGuard[T]](RwLockWriteGuard[T](self.raw.rawHandle(), addrOf(self.data)));
    }

    public func getMut(&self) -> &T {
        return self.data;
    }
}

// ============================================================================
// Condvar — Zero-alloc inline condition variable paired with RawMutexGuard or MutexGuard[T]
// ============================================================================

#[noncopyable, nonmovable]
public struct Condvar {
    // 128 bytes, 8-byte aligned inline storage matching INK_CONDVAR_STORAGE_BYTES / INK_CONDVAR_STORAGE_ALIGN.
    #[mutable]
    private var storage: array[u64, 16];

    public func __construct__(&self) -> void {
        self.storage = [0; 16];
        rtCondvarInit(ptrCast[*u8](addrOf(self.storage)));
    }

    private func rawHandle(&const self) -> *u8 {
        return ptrCast[*u8](addrOf(self.storage));
    }

    public func wait(&const self, guard: &RawMutexGuard) -> void {
        rtCondvarWait(self.rawHandle(), guard.rawMutexPtr());
    }

    // Returns true if notified before timeout, false if timed out (nanosecond resolution).
    public func waitTimeout(&const self, guard: &RawMutexGuard, timeout: Duration) -> bool {
        return rtCondvarWaitNs(self.rawHandle(), guard.rawMutexPtr(), timeout.asNanos());
    }

    public func waitWhile(&const self, guard: &RawMutexGuard, pred: func() -> bool) -> void {
        while (pred()) {
            self.wait(guard);
        }
    }

    template[T: type]
    public func wait(&const self, guard: &MutexGuard[T]) -> void {
        rtCondvarWait(self.rawHandle(), guard.rawMutexPtr());
    }

    template[T: type]
    public func waitTimeout(&const self, guard: &MutexGuard[T], timeout: Duration) -> bool {
        return rtCondvarWaitNs(self.rawHandle(), guard.rawMutexPtr(), timeout.asNanos());
    }

    template[T: type]
    public func waitWhile(&const self, guard: &MutexGuard[T], pred: func(&const T) -> bool) -> void {
        while (pred(guard.get())) {
            self.wait[T](guard);
        }
    }

    public func notifyOne(&const self) -> void {
        rtCondvarNotifyOne(self.rawHandle());
    }

    public func notifyAll(&const self) -> void {
        rtCondvarNotifyAll(self.rawHandle());
    }

    public func __deinit__(&self) -> void {
        rtCondvarDestroyInline(ptrCast[*u8](addrOf(self.storage)));
    }
}

// ============================================================================
// Semaphore, Barrier, Latch, Once, OnceCell, LazyLock (atomic fast paths + handoff-safe destruction)
// ============================================================================

private comptime const SyncCountMax: usize = usize.MAX >> 1;

#[noncopyable, nonmovable]
public struct Semaphore {
    // Packed state: (permits << 1) | hasWaitersBit.
    // Fast path runs completely lock-free only when hasWaitersBit == 0 so release() never
    // touches mtx/cv after publishing permits on the uncontended path (handoff-destruction safe).
    private var state: Atomic[usize];
    private var mtx: RawMutex;
    private var cv: Condvar;
    #[mutable]
    private var waiterCount: usize;

    public func __construct__(&self, initialPermits: usize) -> void {
        if (initialPermits > SyncCountMax) {
            trapCapacityOverflow();
        }
        self.state = Atomic[usize](initialPermits << 1);
        self.mtx = RawMutex();
        self.cv = Condvar();
        self.waiterCount = 0;
    }

    public func available(&const self) -> usize {
        return self.state.load(MemoryOrder.Acquire) >> 1;
    }

    public func tryAcquire(&const self, count: usize = 1) -> bool {
        if (count == 0) {
            return true;
        }
        var cur = self.state.load(MemoryOrder.Acquire);
        while ((cur & 1) == 0 && (cur >> 1) >= count) {
            const desired = ((cur >> 1) - count) << 1;
            const (ok, observed) = self.state.compareExchangeWeakObserved(cur, desired, MemoryOrder.AcqRel, MemoryOrder.Acquire);
            if (ok) {
                return true;
            }
            cur = observed;
        }
        if ((cur & 1) == 0) {
            return false;
        }
        var g = self.mtx.lock();
        _ = &g;
        var lcur = self.state.load(MemoryOrder.Acquire);
        while ((lcur >> 1) >= count) {
            const nextBit: usize = if (self.waiterCount > 0) cast[usize](1) else cast[usize](0);
            const desired = (((lcur >> 1) - count) << 1) | nextBit;
            const (ok, observed) = self.state.compareExchangeWeakObserved(lcur, desired, MemoryOrder.AcqRel, MemoryOrder.Acquire);
            if (ok) {
                return true;
            }
            lcur = observed;
        }
        return false;
    }

    public func acquire(&const self, count: usize = 1) -> void {
        if (count == 0) {
            return;
        }
        var cur = self.state.load(MemoryOrder.Acquire);
        while ((cur & 1) == 0 && (cur >> 1) >= count) {
            const desired = ((cur >> 1) - count) << 1;
            const (ok, observed) = self.state.compareExchangeWeakObserved(cur, desired, MemoryOrder.AcqRel, MemoryOrder.Acquire);
            if (ok) {
                return;
            }
            cur = observed;
        }
        var g = self.mtx.lock();
        self.waiterCount += 1;
        var sc = self.state.load(MemoryOrder.Acquire);
        while ((sc & 1) == 0) {
            const (ok, observed) = self.state.compareExchangeWeakObserved(sc, sc | 1, MemoryOrder.AcqRel, MemoryOrder.Acquire);
            if (ok) {
                break;
            }
            sc = observed;
        }
        while (true) {
            const s = self.state.load(MemoryOrder.Acquire);
            if ((s >> 1) >= count) {
                const nextWaiters = self.waiterCount - 1;
                const nextBit: usize = if (nextWaiters > 0) cast[usize](1) else cast[usize](0);
                const desired = (((s >> 1) - count) << 1) | nextBit;
                const (ok, _) = self.state.compareExchangeWeakObserved(s, desired, MemoryOrder.AcqRel, MemoryOrder.Acquire);
                if (ok) {
                    self.waiterCount = nextWaiters;
                    return;
                }
                continue;
            }
            self.cv.wait(g);
        }
    }

    public func release(&const self, count: usize = 1) -> void {
        if (count == 0) {
            return;
        }
        var cur = self.state.load(MemoryOrder.Acquire);
        while (true) {
            if ((cur & 1) != 0) {
                // Waiters present: add permits and notifyAll while holding mtx (handoff-destruction safe).
                var g = self.mtx.lock();
                _ = &g;
                var lcur = self.state.load(MemoryOrder.Acquire);
                while (true) {
                    const rem = lcur >> 1;
                    const nextOpt = rem.checkedAdd(count);
                    if (!nextOpt.hasValue() || nextOpt.value() > SyncCountMax) {
                        trapCapacityOverflow();
                    }
                    const desired = (nextOpt.value() << 1) | (lcur & 1);
                    const (ok, observed) = self.state.compareExchangeWeakObserved(lcur, desired, MemoryOrder.Release, MemoryOrder.Acquire);
                    if (ok) {
                        break;
                    }
                    lcur = observed;
                }
                if (self.waiterCount > 0) {
                    self.cv.notifyAll();
                }
                return;
            }
            const rem = cur >> 1;
            const nextOpt = rem.checkedAdd(count);
            if (!nextOpt.hasValue() || nextOpt.value() > SyncCountMax) {
                trapCapacityOverflow();
            }
            const desired = nextOpt.value() << 1;
            const (ok, observed) = self.state.compareExchangeWeakObserved(cur, desired, MemoryOrder.Release, MemoryOrder.Acquire);
            if (ok) {
                return;
            }
            cur = observed;
        }
    }
}

#[noncopyable, nonmovable]
public struct Barrier {
    private var mtx: RawMutex;
    private var cv: Condvar;
    private var total: usize;
    #[mutable]
    private var arrived: usize;
    #[mutable]
    private var generation: u64;

    public func __construct__(&self, parties: usize) -> void {
        self.mtx = RawMutex();
        self.cv = Condvar();
        self.total = if (parties == 0) cast[usize](1) else parties;
        self.arrived = 0;
        self.generation = 0;
    }

    // Blocks until all parties arrive; returns true for exactly one leader thread per generation.
    // Notifies waiters while holding mtx so a waking waiter cannot destroy Barrier before notifyAll finishes.
    public func wait(&const self) -> bool {
        var g = self.mtx.lock();
        const myGen = self.generation;
        self.arrived += 1;
        if (self.arrived == self.total) {
            self.arrived = 0;
            self.generation += 1;
            self.cv.notifyAll();
            return true;
        }
        while (self.generation == myGen) {
            self.cv.wait(g);
        }
        return false;
    }
}

#[noncopyable, nonmovable]
public struct Latch {
    // Packed state: (remaining << 1) | slowFlag.
    // Once any waiter enters slow path, slowFlag stays 1 so wait() always serializes through mtx
    // and countDown() notifies while holding mtx (immune to handoff-destruction UAF).
    private var state: Atomic[usize];
    private var mtx: RawMutex;
    private var cv: Condvar;

    public func __construct__(&self, initialCount: usize) -> void {
        if (initialCount > SyncCountMax) {
            trapCapacityOverflow();
        }
        self.state = Atomic[usize](initialCount << 1);
        self.mtx = RawMutex();
        self.cv = Condvar();
    }

    public func remaining(&const self) -> usize {
        return self.state.load(MemoryOrder.Acquire) >> 1;
    }

    public func countDown(&const self, n: usize = 1) -> void {
        if (n == 0) {
            return;
        }
        var cur = self.state.load(MemoryOrder.Acquire);
        while ((cur >> 1) > 0) {
            const rem = cur >> 1;
            const nextRem: usize = if (rem <= n) cast[usize](0) else (rem - n);
            const slow = cur & 1;
            if (nextRem == 0 && slow != 0) {
                var g = self.mtx.lock();
                _ = &g;
                var lcur = self.state.load(MemoryOrder.Acquire);
                var hitZero = false;
                while ((lcur >> 1) > 0) {
                    const lrem = lcur >> 1;
                    const lnext: usize = if (lrem <= n) cast[usize](0) else (lrem - n);
                    const ldesired = (lnext << 1) | (lcur & 1);
                    const (ok, observed) = self.state.compareExchangeWeakObserved(lcur, ldesired, MemoryOrder.AcqRel, MemoryOrder.Acquire);
                    if (ok) {
                        hitZero = (lnext == 0);
                        break;
                    }
                    lcur = observed;
                }
                if (hitZero) {
                    self.cv.notifyAll();
                }
                return;
            }
            const desired = (nextRem << 1) | slow;
            const (ok, observed) = self.state.compareExchangeWeakObserved(cur, desired, MemoryOrder.AcqRel, MemoryOrder.Acquire);
            if (ok) {
                return;
            }
            cur = observed;
        }
    }

    public func wait(&const self) -> void {
        if (self.state.load(MemoryOrder.Acquire) == 0) {
            return;
        }
        var g = self.mtx.lock();
        var cur = self.state.load(MemoryOrder.Acquire);
        while ((cur >> 1) > 0 && (cur & 1) == 0) {
            const (ok, observed) = self.state.compareExchangeWeakObserved(cur, cur | 1, MemoryOrder.AcqRel, MemoryOrder.Acquire);
            if (ok) {
                break;
            }
            cur = observed;
        }
        while ((self.state.load(MemoryOrder.Acquire) >> 1) > 0) {
            self.cv.wait(g);
        }
    }
}

#[noncopyable, nonmovable]
public struct Once {
    private var done: Atomic[u8];
    private var mtx: RawMutex;

    public func __construct__(&self) -> void {
        self.done = Atomic[u8](0);
        self.mtx = RawMutex();
    }

    public func isCompleted(&const self) -> bool {
        return self.done.load(MemoryOrder.Acquire) != 0;
    }

    public func callOnce(&const self, f: func() -> void) -> void {
        if (self.done.load(MemoryOrder.Acquire) != 0) {
            return;
        }
        var g = self.mtx.lock();
        _ = &g;
        if (self.done.load(MemoryOrder.Relaxed) == 0) {
            f();
            self.done.store(1, MemoryOrder.Release);
        }
    }
}

template[T: type] where (isMovable(T) && !typeInfo(T).isComptimeOnly)
#[noncopyable, nonmovable]
public struct OnceCell {
    private var initFlag: Atomic[u8];
    private var mtx: RawMutex;
    #[mutable]
    private var slot: MaybeUninit[T];

    public func __construct__(&self) -> void {
        self.initFlag = Atomic[u8](0);
        self.mtx = RawMutex();
        self.slot = MaybeUninit[T].uninit();
    }

    public func isInitialized(&const self) -> bool {
        return self.initFlag.load(MemoryOrder.Acquire) != 0;
    }

    public func get(&const self) -> *const T {
        if (self.initFlag.load(MemoryOrder.Acquire) == 0) {
            return nullptr;
        }
        return self.slot.asPtr();
    }

    public func getMut(&self) -> *T {
        if (self.initFlag.load(MemoryOrder.Acquire) == 0) {
            return nullptr;
        }
        return self.slot.asMutPtr();
    }

    public func take(&self) -> optional[T] {
        if (self.initFlag.load(MemoryOrder.Acquire) == 0) {
            return optional[T]();
        }
        var old = MaybeUninit[T].uninit();
        swap(self.slot, old);
        self.initFlag.store(0, MemoryOrder.Release);
        return optional[T](move(old).assumeInit());
    }

    public func set(&const self, value: T) -> bool {
        if (self.initFlag.load(MemoryOrder.Acquire) != 0) {
            return false;
        }
        var g = self.mtx.lock();
        _ = &g;
        if (self.initFlag.load(MemoryOrder.Relaxed) != 0) {
            return false;
        }
        _ = self.slot.write(move(value));
        self.initFlag.store(1, MemoryOrder.Release);
        return true;
    }

    public func getOrInit(&const self, initFn: func() -> T) -> &const T {
        if (self.initFlag.load(MemoryOrder.Acquire) != 0) {
            return self.slot.assumeInitRef();
        }
        var g = self.mtx.lock();
        _ = &g;
        if (self.initFlag.load(MemoryOrder.Relaxed) == 0) {
            _ = self.slot.write(initFn());
            self.initFlag.store(1, MemoryOrder.Release);
        }
        return self.slot.assumeInitRef();
    }

    template[E: type] where (isMovable(E) && !typeInfo(E).isComptimeOnly)
    public func getOrTryInit(&const self, initFn: func() -> Result[T, E]) -> Result[*const T, E] {
        if (self.initFlag.load(MemoryOrder.Acquire) != 0) {
            return Result[*const T, E].ok(self.slot.asPtr());
        }
        var g = self.mtx.lock();
        _ = &g;
        if (self.initFlag.load(MemoryOrder.Relaxed) != 0) {
            return Result[*const T, E].ok(self.slot.asPtr());
        }
        var res = initFn();
        if (res.isErr()) {
            return Result[*const T, E].err(res.takeError());
        }
        _ = self.slot.write(res.take());
        self.initFlag.store(1, MemoryOrder.Release);
        return Result[*const T, E].ok(self.slot.asPtr());
    }

    public func __deinit__(&self) -> void {
        if (self.initFlag.load(MemoryOrder.Acquire) != 0) {
            self.slot.assumeInitDrop();
            self.initFlag.store(0, MemoryOrder.Relaxed);
        }
    }
}

template[T: type] where (isMovable(T) && !typeInfo(T).isComptimeOnly)
#[noncopyable, nonmovable]
public struct LazyLock {
    private var initFlag: Atomic[u8];
    private var mtx: RawMutex;
    #[mutable]
    private var slot: MaybeUninit[T];
    #[mutable]
    private var initFn: optional[func() -> T];

    public func __construct__(&self, initFn: func() -> T) -> void {
        self.initFlag = Atomic[u8](0);
        self.mtx = RawMutex();
        self.slot = MaybeUninit[T].uninit();
        self.initFn = optional[func() -> T](move(initFn));
    }

    public func isInitialized(&const self) -> bool {
        return self.initFlag.load(MemoryOrder.Acquire) != 0;
    }

    public func get(&const self) -> &const T {
        if (self.initFlag.load(MemoryOrder.Acquire) != 0) {
            return self.slot.assumeInitRef();
        }
        var g = self.mtx.lock();
        _ = &g;
        if (self.initFlag.load(MemoryOrder.Relaxed) == 0) {
            var fn = self.initFn.take();
            _ = self.slot.write(fn());
            self.initFlag.store(1, MemoryOrder.Release);
        }
        return self.slot.assumeInitRef();
    }

    public func __deref__(&const self) -> &const T {
        return self.get();
    }

    public func __deinit__(&self) -> void {
        if (self.initFlag.load(MemoryOrder.Acquire) != 0) {
            self.slot.assumeInitDrop();
            self.initFlag.store(0, MemoryOrder.Relaxed);
        }
    }
}

// ============================================================================
// OS Threads & ThreadLocalPtr (single-allocation thread context + join error checks)
// ============================================================================

template[T: type] where (T == void || (isMovable(T) && !typeInfo(T).isComptimeOnly))
#[noncopyable, nonmovable]
private struct ThreadStartCtx {
    public var refs: Atomic[usize];
    #[mutable]
    public var body: optional[func() -> T];
    comptime if (T != void) ${
        #[mutable]
        public var result: optional[T];
    }

    public func __construct__(&self, body: func() -> T) -> void {
        self.refs = Atomic[usize](2); // 1 for parent handle + 1 for spawned thread
        self.body = optional[func() -> T](move(body));
        comptime if (T != void) ${
            self.result = optional[T]();
        }
    }
}

template[T: type] where (T == void || (isMovable(T) && !typeInfo(T).isComptimeOnly))
private func releaseThreadCtx(ctx: *ThreadStartCtx[T]) -> void {
    if (ctx == nullptr) {
        return;
    }
    if (ctx->refs.fetchSub(1, MemoryOrder.Release) == 1) {
        atomicThreadFence(MemoryOrder.Acquire);
        delete ctx;
    }
}

template[T: type] where (T == void || (isMovable(T) && !typeInfo(T).isComptimeOnly))
#[abi("C")]
private func threadTrampoline(rawCtx: *u8) -> void {
    const ctx = ptrCast[*ThreadStartCtx[T]](rawCtx);
    var body = ctx->body.take();
    comptime if (T == void) ${
        body();
    } else ${
        var res = body();
        _ = ctx->result.insert(move(res));
    }
    releaseThreadCtx[T](ctx);
}

template[T: type] where (T == void || (isMovable(T) && !typeInfo(T).isComptimeOnly))
#[noncopyable]
public struct ThreadJoinHandle {
    private var handle: *u8;
    private var ctx: *ThreadStartCtx[T];

    private func __construct__(&self, handle: *u8, ctx: *ThreadStartCtx[T]) -> void {
        self.handle = handle;
        self.ctx = ctx;
    }

    public func isJoinable(&const self) -> bool {
        return self.handle != nullptr;
    }

    public func join(self) -> T {
        var owned = move(self);
        const h = owned.handle;
        owned.handle = nullptr;
        if (h == nullptr) {
            panic("ThreadJoinHandle.join called on an already joined or detached handle");
        }
        const err = rtThreadJoin(h);
        if (err != 0) {
            panic("ThreadJoinHandle.join failed: " + IoError.fromOsError(err).message());
        }
        comptime if (T == void) ${
            return;
        } else ${
            if (owned.ctx == nullptr || !owned.ctx->result.hasValue()) {
                panic("ThreadJoinHandle.join missing thread return value");
            }
            return owned.ctx->result.take();
        }
    }

    public func detach(self) -> void {
        var owned = move(self);
        const h = owned.handle;
        owned.handle = nullptr;
        if (h != nullptr) {
            rtThreadDetach(h);
        }
    }

    public func __move_assign__(&self, other: &Self) -> void {
        if (addrOf(self) == addrOf(other)) {
            return;
        }
        if (self.handle != nullptr) {
            const err = rtThreadJoin(self.handle);
            self.handle = nullptr;
            if (err != 0) {
                panic("ThreadJoinHandle join failed during move-assign: " + IoError.fromOsError(err).message());
            }
        }
        releaseThreadCtx[T](self.ctx);
        self.handle = other.handle;
        self.ctx = other.ctx;
        other.handle = nullptr;
        other.ctx = nullptr;
    }

    public func __deinit__(&self) -> void {
        if (self.handle != nullptr) {
            const err = rtThreadJoin(self.handle);
            self.handle = nullptr;
            if (err != 0) {
                panic("ThreadJoinHandle join failed during drop: " + IoError.fromOsError(err).message());
            }
        }
        releaseThreadCtx[T](self.ctx);
        self.ctx = nullptr;
    }
}

public using VoidThreadHandle = ThreadJoinHandle[void];

public struct Thread {
    template[T: type] where (T == void || (isMovable(T) && !typeInfo(T).isComptimeOnly))
    public static func trySpawn(f: func() -> T) -> Result[ThreadJoinHandle[T], IoError] {
        const ctx = new ThreadStartCtx[T](move(f));
        var err: i32 = 0;
        const h = rtThreadSpawn(threadTrampoline[T], ptrCast[*u8](ctx), addrOf(err));
        if (h == nullptr) {
            delete ctx;
            return Result[ThreadJoinHandle[T], IoError].err(IoError.fromOsError(err));
        }
        return Result[ThreadJoinHandle[T], IoError].ok(ThreadJoinHandle[T](h, ctx));
    }

    template[T: type] where (T == void || (isMovable(T) && !typeInfo(T).isComptimeOnly))
    public static func spawn(f: func() -> T) -> ThreadJoinHandle[T] {
        var res = Self.trySpawn[T](move(f));
        if (res.isErr()) {
            panic("Thread.spawn failed: " + res.error().message());
        }
        return res.take();
    }

    public static func trySpawnVoid(f: func() -> void) -> Result[VoidThreadHandle, IoError] {
        return Self.trySpawn[void](move(f));
    }

    public static func spawnVoid(f: func() -> void) -> VoidThreadHandle {
        return Self.spawn[void](move(f));
    }

    public static func currentId() -> u64 {
        return rtThreadCurrentId();
    }

    public static func yieldNow() -> void {
        rtThreadYield();
    }

    public static func sleep(duration: Duration) -> void {
        rtTimeSleepNs(duration.asNanos());
    }
}

#[noncopyable]
public struct ThreadLocalPtr {
    private var key: u64;
    private var active: bool;

    public func __construct__(&self) -> void {
        self.key = rtTlsCreate();
        self.active = true;
    }

    private func __construct__(&self, key: u64) -> void {
        self.key = key;
        self.active = key != 0;
    }

    public static func withDestructor(dtor: NativeTlsDestructor) -> Self {
        return Self(rtTlsCreateWithDtor(dtor));
    }

    public func get(&const self) -> *u8 {
        if (!self.active) {
            return nullptr;
        }
        return rtTlsGet(self.key);
    }

    public func set(&const self, val: *u8) -> void {
        if (self.active) {
            rtTlsSet(self.key, val);
        }
    }

    public func __move_assign__(&self, other: &Self) -> void {
        if (addrOf(self) == addrOf(other)) {
            return;
        }
        if (self.active) {
            rtTlsDestroy(self.key);
        }
        self.key = other.key;
        self.active = other.active;
        other.key = 0;
        other.active = false;
    }

    public func __deinit__(&self) -> void {
        if (self.active) {
            rtTlsDestroy(self.key);
            self.key = 0;
            self.active = false;
        }
    }
}

// ============================================================================
// Sync MPMC Channel[T] (bounded & unbounded) and Oneshot[T]
// ============================================================================

public enum TryRecvError {
    case Empty, Disconnected;
}

extend TryRecvError {
    public func toString(&const self) -> string {
        switch (self) {
            case TryRecvError.Empty: { return "channel empty"; }
            case TryRecvError.Disconnected: { return "channel disconnected"; }
        }
    }
}

public enum TrySendErrorKind {
    case Full, Disconnected;
}

extend TrySendErrorKind {
    public func toString(&const self) -> string {
        switch (self) {
            case TrySendErrorKind.Full: { return "channel full"; }
            case TrySendErrorKind.Disconnected: { return "channel disconnected"; }
        }
    }
}

template[T: type] where (isMovable(T))
public struct SendError {
    public var value: T;

    public func __construct__(&self, value: T) -> void {
        self.value = move(value);
    }

    public func intoValue(self) -> T {
        var owned = move(self);
        return move(owned.value);
    }
}

template[T: type] where (isMovable(T))
public struct TrySendError {
    public var kind: TrySendErrorKind;
    public var value: T;

    public func __construct__(&self, kind: TrySendErrorKind, value: T) -> void {
        self.kind = kind;
        self.value = move(value);
    }

    public func isFull(&const self) -> bool {
        return self.kind == TrySendErrorKind.Full;
    }

    public func isDisconnected(&const self) -> bool {
        return self.kind == TrySendErrorKind.Disconnected;
    }

    public func intoValue(self) -> T {
        var owned = move(self);
        return move(owned.value);
    }
}

template[T: type] where (isMovable(T))
#[noncopyable, nonmovable]
private struct ChannelShared {
    public var mtx: RawMutex;
    public var notEmpty: Condvar;
    public var notFull: Condvar;
    #[mutable]
    public var queue: Deque[T];
    public var capacity: usize; // 0 = unbounded
    #[mutable]
    public var closed: bool;
    #[mutable]
    public var senderCount: usize;
    #[mutable]
    public var receiverCount: usize;

    public func __construct__(&self, capacity: usize) -> void {
        self.mtx = RawMutex();
        self.notEmpty = Condvar();
        self.notFull = Condvar();
        self.queue = Deque[T]();
        self.capacity = capacity;
        self.closed = false;
        self.senderCount = 1;
        self.receiverCount = 1;
    }
}

template[T: type] where (isMovable(T))
public struct Sender {
    private var shared: optional[Arc[ChannelShared[T]]];

    private func __construct__(&self) -> void {
        self.shared = optional[Arc[ChannelShared[T]]]();
    }

    private func __construct__(&self, shared: Arc[ChannelShared[T]]) -> void {
        self.shared = optional[Arc[ChannelShared[T]]](move(shared));
    }

    private func releaseSender(&self) -> void {
        if (!self.shared.hasValue()) {
            return;
        }
        var owned = self.shared.take();
        if (owned.strongCount() > 0) {
            const s: &const ChannelShared[T] = owned.get();
            var shouldNotify = false;
            {
                var g = s.mtx.lock();
                _ = &g;
                if (s.senderCount > 0) {
                    s.senderCount -= 1;
                    if (s.senderCount == 0) {
                        s.closed = true;
                        shouldNotify = true;
                    }
                }
            }
            if (shouldNotify) {
                s.notEmpty.notifyAll();
            }
        }
    }

    public func sendResult(&const self, value: T) -> Result[tuple[], SendError[T]] {
        if (!self.shared.hasValue()) {
            return Result[tuple[], SendError[T]].err(SendError[T](move(value)));
        }
        const s: &const ChannelShared[T] = self.shared.value().get();
        {
            var g = s.mtx.lock();
            while (!s.closed && s.capacity > 0 && s.queue.len() >= s.capacity) {
                s.notFull.wait(g);
            }
            if (s.closed) {
                return Result[tuple[], SendError[T]].err(SendError[T](move(value)));
            }
            s.queue.pushBack(move(value));
        }
        s.notEmpty.notifyOne();
        return Result[tuple[], SendError[T]].ok(());
    }

    public func send(&const self, value: T) -> bool {
        return self.sendResult(move(value)).isOk();
    }

    public func trySendResult(&const self, value: T) -> Result[tuple[], TrySendError[T]] {
        if (!self.shared.hasValue()) {
            return Result[tuple[], TrySendError[T]].err(TrySendError[T](TrySendErrorKind.Disconnected, move(value)));
        }
        const s: &const ChannelShared[T] = self.shared.value().get();
        {
            var g = s.mtx.lock();
            _ = &g;
            if (s.closed) {
                return Result[tuple[], TrySendError[T]].err(TrySendError[T](TrySendErrorKind.Disconnected, move(value)));
            }
            if (s.capacity > 0 && s.queue.len() >= s.capacity) {
                return Result[tuple[], TrySendError[T]].err(TrySendError[T](TrySendErrorKind.Full, move(value)));
            }
            s.queue.pushBack(move(value));
        }
        s.notEmpty.notifyOne();
        return Result[tuple[], TrySendError[T]].ok(());
    }

    public func trySend(&const self, value: T) -> bool {
        return self.trySendResult(move(value)).isOk();
    }

    public func sendTimeout(&const self, value: T, timeout: Duration) -> Result[tuple[], TrySendError[T]] {
        if (!self.shared.hasValue()) {
            return Result[tuple[], TrySendError[T]].err(TrySendError[T](TrySendErrorKind.Disconnected, move(value)));
        }
        const s: &const ChannelShared[T] = self.shared.value().get();
        const deadline = Instant.now().addDuration(timeout);
        {
            var g = s.mtx.lock();
            while (!s.closed && s.capacity > 0 && s.queue.len() >= s.capacity) {
                const now = Instant.now();
                if (now >= deadline) {
                    return Result[tuple[], TrySendError[T]].err(TrySendError[T](TrySendErrorKind.Full, move(value)));
                }
                const rem = deadline.durationSince(now);
                _ = s.notFull.waitTimeout(g, rem);
            }
            if (s.closed) {
                return Result[tuple[], TrySendError[T]].err(TrySendError[T](TrySendErrorKind.Disconnected, move(value)));
            }
            s.queue.pushBack(move(value));
        }
        s.notEmpty.notifyOne();
        return Result[tuple[], TrySendError[T]].ok(());
    }

    public func close(&const self) -> void {
        if (!self.shared.hasValue()) {
            return;
        }
        const s: &const ChannelShared[T] = self.shared.value().get();
        {
            var g = s.mtx.lock();
            _ = &g;
            s.closed = true;
        }
        s.notEmpty.notifyAll();
        s.notFull.notifyAll();
    }

    public func isClosed(&const self) -> bool {
        if (!self.shared.hasValue()) {
            return true;
        }
        const s: &const ChannelShared[T] = self.shared.value().get();
        var g = s.mtx.lock();
        _ = &g;
        return s.closed;
    }

    public func clone(&const self) -> Self {
        if (!self.shared.hasValue()) {
            return Self();
        }
        const s: &const ChannelShared[T] = self.shared.value().get();
        {
            var g = s.mtx.lock();
            _ = &g;
            s.senderCount += 1;
        }
        return Self(self.shared.value().clone());
    }

    public func __copy__(&const self) -> Self {
        return self.clone();
    }

    public func __assign__(&self, other: &const Self) -> void {
        if (addrOf(self) == addrOf(other)) {
            return;
        }
        self.releaseSender();
        if (other.shared.hasValue()) {
            const s: &const ChannelShared[T] = other.shared.value().get();
            {
                var g = s.mtx.lock();
                _ = &g;
                s.senderCount += 1;
            }
            self.shared = optional[Arc[ChannelShared[T]]](other.shared.value().clone());
        }
    }

    public func __move_assign__(&self, other: &Self) -> void {
        if (addrOf(self) == addrOf(other)) {
            return;
        }
        self.releaseSender();
        swap(self.shared, other.shared);
    }

    public func __deinit__(&self) -> void {
        self.releaseSender();
    }
}

template[T: type] where (isMovable(T))
#[noncopyable]
public struct ReceiverIterator {
    private var shared: optional[Arc[ChannelShared[T]]];

    func __construct__(&self, shared: optional[Arc[ChannelShared[T]]]) -> void {
        self.shared = move(shared);
    }

    private func releaseIter(&self) -> void {
        if (!self.shared.hasValue()) {
            return;
        }
        var owned = self.shared.take();
        if (owned.strongCount() > 0) {
            const s: &const ChannelShared[T] = owned.get();
            var shouldNotify = false;
            {
                var g = s.mtx.lock();
                _ = &g;
                if (s.receiverCount > 0) {
                    s.receiverCount -= 1;
                    if (s.receiverCount == 0) {
                        s.closed = true;
                        s.queue.clear();
                        shouldNotify = true;
                    }
                }
            }
            if (shouldNotify) {
                s.notFull.notifyAll();
            }
        }
    }

    public func __next__(&self) -> optional[T] {
        if (!self.shared.hasValue()) {
            return optional[T]();
        }
        const s: &const ChannelShared[T] = self.shared.value().get();
        var item = optional[T]();
        {
            var g = s.mtx.lock();
            while (s.queue.isEmpty() && !s.closed) {
                s.notEmpty.wait(g);
            }
            item = s.queue.popFront();
        }
        if (item.hasValue()) {
            s.notFull.notifyOne();
        }
        return item;
    }

    public func __move_assign__(&self, other: &Self) -> void {
        if (addrOf(self) == addrOf(other)) {
            return;
        }
        self.releaseIter();
        swap(self.shared, other.shared);
    }

    public func __deinit__(&self) -> void {
        self.releaseIter();
    }
}

template[T: type] where (isMovable(T))
public struct Receiver {
    private var shared: optional[Arc[ChannelShared[T]]];

    private func __construct__(&self) -> void {
        self.shared = optional[Arc[ChannelShared[T]]]();
    }

    private func __construct__(&self, shared: Arc[ChannelShared[T]]) -> void {
        self.shared = optional[Arc[ChannelShared[T]]](move(shared));
    }

    private func releaseReceiver(&self) -> void {
        if (!self.shared.hasValue()) {
            return;
        }
        var owned = self.shared.take();
        if (owned.strongCount() > 0) {
            const s: &const ChannelShared[T] = owned.get();
            var shouldNotify = false;
            {
                var g = s.mtx.lock();
                _ = &g;
                if (s.receiverCount > 0) {
                    s.receiverCount -= 1;
                    if (s.receiverCount == 0) {
                        s.closed = true;
                        s.queue.clear();
                        shouldNotify = true;
                    }
                }
            }
            if (shouldNotify) {
                s.notFull.notifyAll();
            }
        }
    }

    public func recv(&const self) -> optional[T] {
        if (!self.shared.hasValue()) {
            return optional[T]();
        }
        const s: &const ChannelShared[T] = self.shared.value().get();
        var item = optional[T]();
        {
            var g = s.mtx.lock();
            while (s.queue.isEmpty() && !s.closed) {
                s.notEmpty.wait(g);
            }
            item = s.queue.popFront();
        }
        if (item.hasValue()) {
            s.notFull.notifyOne();
        }
        return item;
    }

    public func tryRecvResult(&const self) -> Result[T, TryRecvError] {
        if (!self.shared.hasValue()) {
            return Result[T, TryRecvError].err(TryRecvError.Disconnected);
        }
        const s: &const ChannelShared[T] = self.shared.value().get();
        var item = optional[T]();
        var isClosed = false;
        {
            var g = s.mtx.lock();
            _ = &g;
            item = s.queue.popFront();
            if (!item.hasValue()) {
                isClosed = s.closed;
            }
        }
        if (item.hasValue()) {
            s.notFull.notifyOne();
            return Result[T, TryRecvError].ok(item.take());
        }
        return Result[T, TryRecvError].err(if (isClosed) TryRecvError.Disconnected else TryRecvError.Empty);
    }

    public func tryRecv(&const self) -> optional[T] {
        var res = self.tryRecvResult();
        if (res.isOk()) {
            return optional[T](res.take());
        }
        return optional[T]();
    }

    public func recvTimeoutResult(&const self, timeout: Duration) -> Result[T, TryRecvError] {
        if (!self.shared.hasValue()) {
            return Result[T, TryRecvError].err(TryRecvError.Disconnected);
        }
        const s: &const ChannelShared[T] = self.shared.value().get();
        const deadline = Instant.now().addDuration(timeout);
        var item = optional[T]();
        var isClosed = false;
        {
            var g = s.mtx.lock();
            while (s.queue.isEmpty() && !s.closed) {
                const now = Instant.now();
                if (now >= deadline) {
                    break;
                }
                const rem = deadline.durationSince(now);
                _ = s.notEmpty.waitTimeout(g, rem);
            }
            item = s.queue.popFront();
            if (!item.hasValue()) {
                isClosed = s.closed;
            }
        }
        if (item.hasValue()) {
            s.notFull.notifyOne();
            return Result[T, TryRecvError].ok(item.take());
        }
        return Result[T, TryRecvError].err(if (isClosed) TryRecvError.Disconnected else TryRecvError.Empty);
    }

    public func recvTimeout(&const self, timeout: Duration) -> optional[T] {
        var res = self.recvTimeoutResult(timeout);
        if (res.isOk()) {
            return optional[T](res.take());
        }
        return optional[T]();
    }

    public func len(&const self) -> usize {
        if (!self.shared.hasValue()) {
            return 0;
        }
        const s: &const ChannelShared[T] = self.shared.value().get();
        var g = s.mtx.lock();
        _ = &g;
        return s.queue.len();
    }

    public func isClosed(&const self) -> bool {
        if (!self.shared.hasValue()) {
            return true;
        }
        const s: &const ChannelShared[T] = self.shared.value().get();
        var g = s.mtx.lock();
        _ = &g;
        return s.closed && s.queue.isEmpty();
    }

    public func __iter__(&const self) -> ReceiverIterator[T] {
        if (!self.shared.hasValue()) {
            return ReceiverIterator[T](optional[Arc[ChannelShared[T]]]());
        }
        const s: &const ChannelShared[T] = self.shared.value().get();
        {
            var g = s.mtx.lock();
            _ = &g;
            s.receiverCount += 1;
        }
        return ReceiverIterator[T](optional[Arc[ChannelShared[T]]](self.shared.value().clone()));
    }

    public func clone(&const self) -> Self {
        if (!self.shared.hasValue()) {
            return Self();
        }
        const s: &const ChannelShared[T] = self.shared.value().get();
        {
            var g = s.mtx.lock();
            _ = &g;
            s.receiverCount += 1;
        }
        return Self(self.shared.value().clone());
    }

    public func __copy__(&const self) -> Self {
        return self.clone();
    }

    public func __assign__(&self, other: &const Self) -> void {
        if (addrOf(self) == addrOf(other)) {
            return;
        }
        self.releaseReceiver();
        if (other.shared.hasValue()) {
            const s: &const ChannelShared[T] = other.shared.value().get();
            {
                var g = s.mtx.lock();
                _ = &g;
                s.receiverCount += 1;
            }
            self.shared = optional[Arc[ChannelShared[T]]](other.shared.value().clone());
        }
    }

    public func __move_assign__(&self, other: &Self) -> void {
        if (addrOf(self) == addrOf(other)) {
            return;
        }
        self.releaseReceiver();
        swap(self.shared, other.shared);
    }

    public func __deinit__(&self) -> void {
        self.releaseReceiver();
    }
}

template[T: type] where (isMovable(T))
public func channel(capacity: usize = 0) -> tuple[Sender[T], Receiver[T]] {
    var shared = Arc[ChannelShared[T]].make(capacity);
    var rx = Receiver[T](shared.clone());
    var tx = Sender[T](move(shared));
    return (move(tx), move(rx));
}

template[T: type] where (isMovable(T))
public func unboundedChannel() -> tuple[Sender[T], Receiver[T]] {
    return channel[T](0);
}

template[T: type] where (isMovable(T))
public func boundedChannel(capacity: usize) -> tuple[Sender[T], Receiver[T]] {
    if (capacity == 0) {
        trapContractAssertion();
    }
    return channel[T](capacity);
}

template[T: type] where (isMovable(T))
#[noncopyable, nonmovable]
private struct OneshotShared {
    public var mtx: RawMutex;
    public var cv: Condvar;
    #[mutable]
    public var value: optional[T];
    #[mutable]
    public var done: bool;

    public func __construct__(&self) -> void {
        self.mtx = RawMutex();
        self.cv = Condvar();
        self.value = optional[T]();
        self.done = false;
    }
}

template[T: type] where (isMovable(T))
#[noncopyable]
public struct OneshotSender {
    private var shared: Arc[OneshotShared[T]];
    private var active: bool;

    private func __construct__(&self, shared: Arc[OneshotShared[T]]) -> void {
        self.shared = move(shared);
        self.active = true;
    }

    private func closeWithoutSending(&self) -> void {
        if (!self.active) {
            return;
        }
        self.active = false;
        if (self.shared.strongCount() > 0) {
            const s: &const OneshotShared[T] = self.shared.get();
            {
                var g = s.mtx.lock();
                _ = &g;
                s.done = true;
            }
            s.cv.notifyAll();
        }
    }

    public func send(self, value: T) -> bool {
        var owned = move(self);
        if (!owned.active) {
            return false;
        }
        owned.active = false;
        const s: &const OneshotShared[T] = owned.shared.get();
        {
            var g = s.mtx.lock();
            _ = &g;
            if (s.done) {
                return false;
            }
            _ = s.value.insert(move(value));
            s.done = true;
        }
        s.cv.notifyAll();
        return true;
    }

    public func __move_assign__(&self, other: &Self) -> void {
        if (addrOf(self) == addrOf(other)) {
            return;
        }
        self.closeWithoutSending();
        swap(self.shared, other.shared);
        self.active = other.active;
        other.active = false;
    }

    public func __deinit__(&self) -> void {
        self.closeWithoutSending();
    }
}

template[T: type] where (isMovable(T))
#[noncopyable]
public struct OneshotReceiver {
    private var shared: Arc[OneshotShared[T]];
    private var active: bool;

    private func __construct__(&self, shared: Arc[OneshotShared[T]]) -> void {
        self.shared = move(shared);
        self.active = true;
    }

    private func closeReceiver(&self) -> void {
        if (!self.active) {
            return;
        }
        self.active = false;
        if (self.shared.strongCount() > 0) {
            const s: &const OneshotShared[T] = self.shared.get();
            var g = s.mtx.lock();
            _ = &g;
            s.done = true;
        }
    }

    public func tryRecv(&self) -> optional[T] {
        if (!self.active) {
            return optional[T]();
        }
        const s: &const OneshotShared[T] = self.shared.get();
        var g = s.mtx.lock();
        _ = &g;
        if (s.value.hasValue()) {
            self.active = false;
            return optional[T](s.value.take());
        }
        return optional[T]();
    }

    public func recv(self) -> optional[T] {
        var owned = move(self);
        if (!owned.active) {
            return optional[T]();
        }
        owned.active = false;
        const s: &const OneshotShared[T] = owned.shared.get();
        var g = s.mtx.lock();
        while (!s.done) {
            s.cv.wait(g);
        }
        if (s.value.hasValue()) {
            return optional[T](s.value.take());
        }
        return optional[T]();
    }

    public func __move_assign__(&self, other: &Self) -> void {
        if (addrOf(self) == addrOf(other)) {
            return;
        }
        self.closeReceiver();
        swap(self.shared, other.shared);
        self.active = other.active;
        other.active = false;
    }

    public func __deinit__(&self) -> void {
        self.closeReceiver();
    }
}

template[T: type] where (isMovable(T))
public func oneshot() -> tuple[OneshotSender[T], OneshotReceiver[T]] {
    var shared = Arc[OneshotShared[T]].make();
    var rx = OneshotReceiver[T](shared.clone());
    var tx = OneshotSender[T](move(shared));
    return (move(tx), move(rx));
}
