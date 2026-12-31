// std.concurrency — Atomics, Mutex, LockedMutex, RwLock, Condvar, Semaphore, Barrier, Latch, Once/LazyLock, OS Threads, TLS, and sync Channels.

from std.core import MaybeUninit;
from std.collections import Deque;
from std.memory import Arc, Box;
from std.time import Duration;

public enum MemoryOrder {
    case Relaxed, Consume, Acquire, Release, AcqRel, SeqCst;
}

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

#[abi("C"), linkImport("__ink_rwlock_create")]
private func rtRwLockCreate() -> *u8;

#[abi("C"), linkImport("__ink_rwlock_destroy")]
private func rtRwLockDestroy(rw: *u8) -> void;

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

#[abi("C"), linkImport("__ink_condvar_create")]
private func rtCondvarCreate() -> *u8;

#[abi("C"), linkImport("__ink_condvar_destroy")]
private func rtCondvarDestroy(cv: *u8) -> void;

#[abi("C"), linkImport("__ink_condvar_wait")]
private func rtCondvarWait(cv: *u8, rawMutex: *u8) -> void;

#[abi("C"), linkImport("__ink_condvar_wait_ms")]
private func rtCondvarWaitMs(cv: *u8, rawMutex: *u8, millis: u64) -> bool;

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

#[abi("C"), linkImport("__ink_tls_create")]
private func rtTlsCreate() -> u64;

#[abi("C"), linkImport("__ink_tls_destroy")]
private func rtTlsDestroy(key: u64) -> void;

#[abi("C"), linkImport("__ink_tls_get")]
private func rtTlsGet(key: u64) -> *u8;

#[abi("C"), linkImport("__ink_tls_set")]
private func rtTlsSet(key: u64, val: *u8) -> void;

template[T: type]
private func __ink_atomic_load(ptr: *u8, order: MemoryOrder) -> T {}

template[T: type]
private func __ink_atomic_store(ptr: *u8, value: T, order: MemoryOrder) -> void {}

template[T: type]
private func __ink_atomic_exchange(ptr: *u8, value: T, order: MemoryOrder) -> T {}

template[T: type]
private func __ink_atomic_compare_exchange(ptr: *u8, expected: T, desired: T, success: MemoryOrder, failure: MemoryOrder) -> tuple[bool, T] {}

private func __ink_atomic_fence(order: MemoryOrder) -> void {}

// ============================================================================
// Raw Mutex & MutexGuard
// ============================================================================

#[noncopyable, nonmovable]
public struct Mutex {
    // 160 bytes, 8-byte aligned inline storage matching INK_MUTEX_STORAGE_BYTES / INK_MUTEX_STORAGE_ALIGN.
    #[mutable]
    private var storage: array[u64, 20];

    public func __construct__(&self) -> void {
        self.storage = [0; 20];
        rtMutexInit(ptrCast[*u8](addrOf(self.storage)));
    }

    public func lock(&const self) -> MutexGuard {
        const raw = ptrCast[*u8](addrOf(self.storage));
        rtMutexLock(raw);
        return MutexGuard(raw);
    }

    public func tryLock(&const self) -> optional[MutexGuard] {
        const raw = ptrCast[*u8](addrOf(self.storage));
        if (rtMutexTryLock(raw)) {
            return optional[MutexGuard](MutexGuard(raw));
        }
        return optional[MutexGuard]();
    }

    public func __deinit__(&self) -> void {
        rtMutexDestroy(ptrCast[*u8](addrOf(self.storage)));
    }
}

#[noncopyable]
public struct MutexGuard {
    private var raw: *u8;

    private func __construct__(&self, raw: *u8) -> void {
        self.raw = raw;
    }

    func rawMutexPtr(&const self) -> *u8 {
        return self.raw;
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
// Atomic[T], AtomicPtr[T], and memory fence
// ============================================================================

public func atomicThreadFence(order: MemoryOrder) -> void {
    __ink_atomic_fence(order);
}

private func defaultFailureOrder(success: MemoryOrder) -> MemoryOrder {
    if (success == MemoryOrder.Release) {
        return MemoryOrder.Relaxed;
    }
    if (success == MemoryOrder.AcqRel) {
        return MemoryOrder.Acquire;
    }
    return success;
}

template[T: type] where (T == bool || typeInfo(T).kind == TypeKind.Int || typeInfo(T).kind == TypeKind.UInt)
#[noncopyable, nonmovable]
public struct Atomic {
    #[mutable]
    private var value: T;

    public func __construct__(&self, value: T) -> void {
        self.value = value;
    }

    public func load(&const self, order: MemoryOrder = MemoryOrder.SeqCst) -> T {
        return __ink_atomic_load[T](ptrCast[*u8](addrOf(self.value)), order);
    }

    public func store(&const self, value: T, order: MemoryOrder = MemoryOrder.SeqCst) -> void {
        __ink_atomic_store[T](ptrCast[*u8](addrOf(self.value)), value, order);
    }

    public func exchange(&const self, value: T, order: MemoryOrder = MemoryOrder.SeqCst) -> T {
        return __ink_atomic_exchange[T](ptrCast[*u8](addrOf(self.value)), value, order);
    }

    public func compareExchange(&const self, expected: T, desired: T, order: MemoryOrder = MemoryOrder.SeqCst) -> bool {
        const (ok, _) = self.compareExchangeObserved(expected, desired, order, defaultFailureOrder(order));
        return ok;
    }

    public func compareExchange(&const self, expected: T, desired: T, success: MemoryOrder, failure: MemoryOrder) -> bool {
        const (ok, _) = self.compareExchangeObserved(expected, desired, success, failure);
        return ok;
    }

    public func compareExchangeObserved(&const self, expected: T, desired: T, order: MemoryOrder = MemoryOrder.SeqCst) -> tuple[bool, T] {
        return self.compareExchangeObserved(expected, desired, order, defaultFailureOrder(order));
    }

    public func compareExchangeObserved(&const self, expected: T, desired: T, success: MemoryOrder, failure: MemoryOrder) -> tuple[bool, T] {
        return __ink_atomic_compare_exchange[T](ptrCast[*u8](addrOf(self.value)), expected, desired, success, failure);
    }

    comptime if (typeInfo(T).kind == TypeKind.Int || typeInfo(T).kind == TypeKind.UInt) ${
        public func fetchAdd(&const self, delta: T, order: MemoryOrder = MemoryOrder.SeqCst) -> T {
            var cur = self.load(MemoryOrder.Relaxed);
            while (true) {
                const next = cur.wrappingAdd(delta);
                const (ok, observed) = self.compareExchangeObserved(cur, next, order, MemoryOrder.Relaxed);
                if (ok) {
                    return cur;
                }
                cur = observed;
            }
        }

        public func fetchSub(&const self, delta: T, order: MemoryOrder = MemoryOrder.SeqCst) -> T {
            var cur = self.load(MemoryOrder.Relaxed);
            while (true) {
                const next = cur.wrappingSub(delta);
                const (ok, observed) = self.compareExchangeObserved(cur, next, order, MemoryOrder.Relaxed);
                if (ok) {
                    return cur;
                }
                cur = observed;
            }
        }

        public func fetchAnd(&const self, mask: T, order: MemoryOrder = MemoryOrder.SeqCst) -> T {
            var cur = self.load(MemoryOrder.Relaxed);
            while (true) {
                const next = cur & mask;
                const (ok, observed) = self.compareExchangeObserved(cur, next, order, MemoryOrder.Relaxed);
                if (ok) {
                    return cur;
                }
                cur = observed;
            }
        }

        public func fetchOr(&const self, mask: T, order: MemoryOrder = MemoryOrder.SeqCst) -> T {
            var cur = self.load(MemoryOrder.Relaxed);
            while (true) {
                const next = cur | mask;
                const (ok, observed) = self.compareExchangeObserved(cur, next, order, MemoryOrder.Relaxed);
                if (ok) {
                    return cur;
                }
                cur = observed;
            }
        }

        public func fetchXor(&const self, mask: T, order: MemoryOrder = MemoryOrder.SeqCst) -> T {
            var cur = self.load(MemoryOrder.Relaxed);
            while (true) {
                const next = cur ^ mask;
                const (ok, observed) = self.compareExchangeObserved(cur, next, order, MemoryOrder.Relaxed);
                if (ok) {
                    return cur;
                }
                cur = observed;
            }
        }

        public func fetchMax(&const self, val: T, order: MemoryOrder = MemoryOrder.SeqCst) -> T {
            var cur = self.load(MemoryOrder.Relaxed);
            while (true) {
                const next = if (val > cur) val else cur;
                const (ok, observed) = self.compareExchangeObserved(cur, next, order, MemoryOrder.Relaxed);
                if (ok) {
                    return cur;
                }
                cur = observed;
            }
        }

        public func fetchMin(&const self, val: T, order: MemoryOrder = MemoryOrder.SeqCst) -> T {
            var cur = self.load(MemoryOrder.Relaxed);
            while (true) {
                const next = if (val < cur) val else cur;
                const (ok, observed) = self.compareExchangeObserved(cur, next, order, MemoryOrder.Relaxed);
                if (ok) {
                    return cur;
                }
                cur = observed;
            }
        }
    }
}

template[T: type]
#[noncopyable, nonmovable]
public struct AtomicPtr {
    private var bits: Atomic[usize];

    public func __construct__(&self, ptr: *T = nullptr) -> void {
        self.bits = Atomic[usize](ptrAddr(ptr));
    }

    public func load(&const self, order: MemoryOrder = MemoryOrder.SeqCst) -> *T {
        return (*T).fromAddr(self.bits.load(order));
    }

    public func store(&const self, ptr: *T, order: MemoryOrder = MemoryOrder.SeqCst) -> void {
        self.bits.store(ptrAddr(ptr), order);
    }

    public func exchange(&const self, ptr: *T, order: MemoryOrder = MemoryOrder.SeqCst) -> *T {
        return (*T).fromAddr(self.bits.exchange(ptrAddr(ptr), order));
    }

    public func compareExchange(&const self, expected: *T, desired: *T, order: MemoryOrder = MemoryOrder.SeqCst) -> bool {
        return self.bits.compareExchange(ptrAddr(expected), ptrAddr(desired), order);
    }
}

// ============================================================================
// LockedMutex[T] — Data-owning Mutex with RAII guard access
// ============================================================================

template[T: type]
#[noncopyable]
public struct LockedGuard {
    private var guard: MutexGuard;
    private var data: *T;

    private func __construct__(&self, guard: MutexGuard, data: *T) -> void {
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

    public func rawGuard(&self) -> &MutexGuard {
        return self.guard;
    }
}

template[T: type]
#[noncopyable, nonmovable]
public struct LockedMutex {
    private var mtx: Mutex;
    #[mutable]
    private var data: T;

    comptime if (isMovable(T)) ${
        public func __construct__(&self, value: T) -> void {
            self.mtx = Mutex();
            self.data = move(value);
        }
    }

    public func lock(&const self) -> LockedGuard[T] {
        var g = self.mtx.lock();
        return LockedGuard[T](move(g), addrOf(self.data));
    }

    public func tryLock(&const self) -> optional[LockedGuard[T]] {
        var g = self.mtx.tryLock();
        if (!g.hasValue()) {
            return optional[LockedGuard[T]]();
        }
        return optional[LockedGuard[T]](LockedGuard[T](g.take(), addrOf(self.data)));
    }

    public func getMut(&self) -> &T {
        return self.data;
    }
}

// ============================================================================
// RawRwLock & RwLock[T] — Reader-Writer Lock
// ============================================================================

#[noncopyable, nonmovable]
public struct RawRwLock {
    private var handle: *u8;

    public func __construct__(&self) -> void {
        self.handle = rtRwLockCreate();
    }

    public func readLock(&const self) -> void { rtRwLockReadLock(self.handle); }
    public func tryReadLock(&const self) -> bool { return rtRwLockTryReadLock(self.handle); }
    public func readUnlock(&const self) -> void { rtRwLockReadUnlock(self.handle); }
    public func writeLock(&const self) -> void { rtRwLockWriteLock(self.handle); }
    public func tryWriteLock(&const self) -> bool { return rtRwLockTryWriteLock(self.handle); }
    public func writeUnlock(&const self) -> void { rtRwLockWriteUnlock(self.handle); }

    public func __deinit__(&self) -> void {
        if (self.handle != nullptr) {
            rtRwLockDestroy(self.handle);
            self.handle = nullptr;
        }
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
    private var handle: *u8;
    #[mutable]
    private var data: T;

    comptime if (isMovable(T)) ${
        public func __construct__(&self, value: T) -> void {
            self.handle = rtRwLockCreate();
            self.data = move(value);
        }
    }

    public func read(&const self) -> RwLockReadGuard[T] {
        rtRwLockReadLock(self.handle);
        return RwLockReadGuard[T](self.handle, addrOf(self.data));
    }

    public func tryRead(&const self) -> optional[RwLockReadGuard[T]] {
        if (!rtRwLockTryReadLock(self.handle)) {
            return optional[RwLockReadGuard[T]]();
        }
        return optional[RwLockReadGuard[T]](RwLockReadGuard[T](self.handle, addrOf(self.data)));
    }

    public func write(&const self) -> RwLockWriteGuard[T] {
        rtRwLockWriteLock(self.handle);
        return RwLockWriteGuard[T](self.handle, addrOf(self.data));
    }

    public func tryWrite(&const self) -> optional[RwLockWriteGuard[T]] {
        if (!rtRwLockTryWriteLock(self.handle)) {
            return optional[RwLockWriteGuard[T]]();
        }
        return optional[RwLockWriteGuard[T]](RwLockWriteGuard[T](self.handle, addrOf(self.data)));
    }

    public func __deinit__(&self) -> void {
        if (self.handle != nullptr) {
            rtRwLockDestroy(self.handle);
            self.handle = nullptr;
        }
    }
}

// ============================================================================
// Condvar — Condition variable paired with MutexGuard
// ============================================================================

#[noncopyable, nonmovable]
public struct Condvar {
    private var handle: *u8;

    public func __construct__(&self) -> void {
        self.handle = rtCondvarCreate();
    }

    public func wait(&const self, guard: &MutexGuard) -> void {
        rtCondvarWait(self.handle, guard.rawMutexPtr());
    }

    // Returns true if notified before timeout, false if timed out.
    public func waitTimeout(&const self, guard: &MutexGuard, timeout: Duration) -> bool {
        return rtCondvarWaitMs(self.handle, guard.rawMutexPtr(), timeout.asMillis());
    }

    public func notifyOne(&const self) -> void {
        rtCondvarNotifyOne(self.handle);
    }

    public func notifyAll(&const self) -> void {
        rtCondvarNotifyAll(self.handle);
    }

    public func __deinit__(&self) -> void {
        if (self.handle != nullptr) {
            rtCondvarDestroy(self.handle);
            self.handle = nullptr;
        }
    }
}

// ============================================================================
// Semaphore, Barrier, Latch, Once, OnceCell, LazyLock
// ============================================================================

#[noncopyable, nonmovable]
public struct Semaphore {
    private var mtx: Mutex;
    private var cv: Condvar;
    #[mutable]
    private var permits: usize;

    public func __construct__(&self, initialPermits: usize) -> void {
        self.mtx = Mutex();
        self.cv = Condvar();
        self.permits = initialPermits;
    }

    public func available(&const self) -> usize {
        var g = self.mtx.lock();
        _ = &g;
        return self.permits;
    }

    public func acquire(&const self, count: usize = 1) -> void {
        var g = self.mtx.lock();
        while (self.permits < count) {
            self.cv.wait(g);
        }
        self.permits -= count;
    }

    public func tryAcquire(&const self, count: usize = 1) -> bool {
        var g = self.mtx.lock();
        _ = &g;
        if (self.permits < count) {
            return false;
        }
        self.permits -= count;
        return true;
    }

    public func release(&const self, count: usize = 1) -> void {
        var g = self.mtx.lock();
        _ = &g;
        self.permits += count;
        if (count == 1) {
            self.cv.notifyOne();
        } else {
            self.cv.notifyAll();
        }
    }
}

#[noncopyable, nonmovable]
public struct Barrier {
    private var mtx: Mutex;
    private var cv: Condvar;
    private var total: usize;
    #[mutable]
    private var arrived: usize;
    #[mutable]
    private var generation: u64;

    public func __construct__(&self, parties: usize) -> void {
        self.mtx = Mutex();
        self.cv = Condvar();
        self.total = if (parties == 0) cast[usize](1) else parties;
        self.arrived = 0;
        self.generation = 0;
    }

    // Blocks until all parties arrive; returns true for exactly one leader thread per generation.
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
    private var mtx: Mutex;
    private var cv: Condvar;
    #[mutable]
    private var count: usize;

    public func __construct__(&self, initialCount: usize) -> void {
        self.mtx = Mutex();
        self.cv = Condvar();
        self.count = initialCount;
    }

    public func remaining(&const self) -> usize {
        var g = self.mtx.lock();
        _ = &g;
        return self.count;
    }

    public func countDown(&const self, n: usize = 1) -> void {
        var g = self.mtx.lock();
        _ = &g;
        if (self.count <= n) {
            self.count = 0;
            self.cv.notifyAll();
        } else {
            self.count -= n;
        }
    }

    public func wait(&const self) -> void {
        var g = self.mtx.lock();
        while (self.count > 0) {
            self.cv.wait(g);
        }
    }
}

#[noncopyable, nonmovable]
public struct Once {
    private var done: Atomic[u8];
    private var mtx: Mutex;

    public func __construct__(&self) -> void {
        self.done = Atomic[u8](0);
        self.mtx = Mutex();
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
    private var mtx: Mutex;
    #[mutable]
    private var slot: MaybeUninit[T];

    public func __construct__(&self) -> void {
        self.initFlag = Atomic[u8](0);
        self.mtx = Mutex();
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

    public func set(&const self, value: T) -> bool {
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
    private var cell: OnceCell[T];
    private var initFn: func() -> T;

    public func __construct__(&self, initFn: func() -> T) -> void {
        self.cell = OnceCell[T]();
        self.initFn = move(initFn);
    }

    public func get(&const self) -> &const T {
        return self.cell.getOrInit(self.initFn);
    }

    public func __deref__(&const self) -> &const T {
        return self.get();
    }
}

// ============================================================================
// OS Threads & ThreadLocal[T]
// ============================================================================

template[T: type] where (!typeInfo(T).isComptimeOnly)
#[noncopyable]
private struct ThreadStartCtx {
    public var body: func() -> T;
    public var result: optional[T];

    public func __construct__(&self, body: func() -> T) -> void {
        self.body = move(body);
        self.result = optional[T]();
    }
}

template[T: type] where (!typeInfo(T).isComptimeOnly)
#[abi("C")]
private func threadTrampoline(rawCtx: *u8) -> void {
    const ctx = ptrCast[*ThreadStartCtx[T]](rawCtx);
    var res = (ctx->body)();
    ctx->result = optional[T](move(res));
}

#[noncopyable]
private struct VoidThreadStartCtx {
    public var body: func() -> void;

    public func __construct__(&self, body: func() -> void) -> void {
        self.body = move(body);
    }
}

#[abi("C")]
private func voidThreadTrampoline(rawCtx: *u8) -> void {
    const ctx = ptrCast[*VoidThreadStartCtx](rawCtx);
    (ctx->body)();
}

template[T: type] where (isMovable(T) && !typeInfo(T).isComptimeOnly)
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
        const c = owned.ctx;
        owned.handle = nullptr;
        owned.ctx = nullptr;
        _ = rtThreadJoin(h);
        var val = c->result.take();
        delete c;
        return val;
    }

    public func __deinit__(&self) -> void {
        if (self.handle != nullptr) {
            _ = rtThreadJoin(self.handle);
            self.handle = nullptr;
        }
        if (self.ctx != nullptr) {
            delete self.ctx;
            self.ctx = nullptr;
        }
    }
}

#[noncopyable]
public struct VoidThreadHandle {
    private var handle: *u8;
    private var ctx: *VoidThreadStartCtx;

    private func __construct__(&self, handle: *u8, ctx: *VoidThreadStartCtx) -> void {
        self.handle = handle;
        self.ctx = ctx;
    }

    public func join(self) -> void {
        var owned = move(self);
        const h = owned.handle;
        const c = owned.ctx;
        owned.handle = nullptr;
        owned.ctx = nullptr;
        if (h != nullptr) {
            _ = rtThreadJoin(h);
        }
        if (c != nullptr) {
            delete c;
        }
    }

    public func __deinit__(&self) -> void {
        if (self.handle != nullptr) {
            _ = rtThreadJoin(self.handle);
            self.handle = nullptr;
        }
        if (self.ctx != nullptr) {
            delete self.ctx;
            self.ctx = nullptr;
        }
    }
}

public struct Thread {
    template[T: type] where (isMovable(T) && !typeInfo(T).isComptimeOnly)
    public static func spawn(f: func() -> T) -> ThreadJoinHandle[T] {
        const ctx = new ThreadStartCtx[T](move(f));
        var err: i32 = 0;
        const h = rtThreadSpawn(threadTrampoline[T], ptrCast[*u8](ctx), addrOf(err));
        return ThreadJoinHandle[T](h, ctx);
    }

    public static func spawnVoid(f: func() -> void) -> VoidThreadHandle {
        const ctx = new VoidThreadStartCtx(move(f));
        var err: i32 = 0;
        const h = rtThreadSpawn(voidThreadTrampoline, ptrCast[*u8](ctx), addrOf(err));
        return VoidThreadHandle(h, ctx);
    }

    public static func currentId() -> u64 {
        return rtThreadCurrentId();
    }

    public static func yieldNow() -> void {
        rtThreadYield();
    }
}

#[noncopyable]
public struct ThreadLocalPtr {
    private var key: u64;

    public func __construct__(&self) -> void {
        self.key = rtTlsCreate();
    }

    public func get(&const self) -> *u8 {
        return rtTlsGet(self.key);
    }

    public func set(&const self, val: *u8) -> void {
        rtTlsSet(self.key, val);
    }

    public func __deinit__(&self) -> void {
        if (self.key != 0) {
            rtTlsDestroy(self.key);
            self.key = 0;
        }
    }
}

// ============================================================================
// Sync MPMC Channel[T] (bounded & unbounded) and Oneshot[T]
// ============================================================================

template[T: type] where (isMovable(T))
#[noncopyable, nonmovable]
private struct ChannelShared {
    public var mtx: Mutex;
    public var notEmpty: Condvar;
    public var notFull: Condvar;
    #[mutable]
    public var queue: Deque[T];
    public var capacity: usize; // 0 = unbounded
    #[mutable]
    public var closed: bool;
    #[mutable]
    public var senderCount: usize;

    public func __construct__(&self, capacity: usize) -> void {
        self.mtx = Mutex();
        self.notEmpty = Condvar();
        self.notFull = Condvar();
        self.queue = Deque[T]();
        self.capacity = capacity;
        self.closed = false;
        self.senderCount = 1;
    }
}

template[T: type] where (isMovable(T))
public struct Sender {
    private var shared: Arc[ChannelShared[T]];

    private func __construct__(&self, shared: Arc[ChannelShared[T]]) -> void {
        self.shared = move(shared);
    }

    public func send(&const self, value: T) -> bool {
        const s: &const ChannelShared[T] = self.shared.get();
        var g = s.mtx.lock();
        while (!s.closed && s.capacity > 0 && s.queue.len() >= s.capacity) {
            s.notFull.wait(g);
        }
        if (s.closed) {
            return false;
        }
        s.queue.pushBack(move(value));
        s.notEmpty.notifyOne();
        return true;
    }

    public func trySend(&const self, value: T) -> bool {
        const s: &const ChannelShared[T] = self.shared.get();
        var g = s.mtx.lock();
        _ = &g;
        if (s.closed || (s.capacity > 0 && s.queue.len() >= s.capacity)) {
            return false;
        }
        s.queue.pushBack(move(value));
        s.notEmpty.notifyOne();
        return true;
    }

    public func close(&const self) -> void {
        const s: &const ChannelShared[T] = self.shared.get();
        var g = s.mtx.lock();
        _ = &g;
        s.closed = true;
        s.notEmpty.notifyAll();
        s.notFull.notifyAll();
    }

    public func isClosed(&const self) -> bool {
        const s: &const ChannelShared[T] = self.shared.get();
        var g = s.mtx.lock();
        _ = &g;
        return s.closed;
    }

    public func clone(&const self) -> Self {
        const s: &const ChannelShared[T] = self.shared.get();
        var g = s.mtx.lock();
        _ = &g;
        s.senderCount += 1;
        return Self(self.shared.clone());
    }

    public func __copy__(&const self) -> Self {
        return self.clone();
    }

    public func __deinit__(&self) -> void {
        if (self.shared.strongCount() > 0) {
            const s: &const ChannelShared[T] = self.shared.get();
            var g = s.mtx.lock();
            _ = &g;
            if (s.senderCount > 0) {
                s.senderCount -= 1;
                if (s.senderCount == 0) {
                    s.closed = true;
                    s.notEmpty.notifyAll();
                }
            }
        }
    }
}

template[T: type] where (isMovable(T))
public struct Receiver {
    private var shared: Arc[ChannelShared[T]];

    private func __construct__(&self, shared: Arc[ChannelShared[T]]) -> void {
        self.shared = move(shared);
    }

    public func recv(&const self) -> optional[T] {
        const s: &const ChannelShared[T] = self.shared.get();
        var g = s.mtx.lock();
        while (s.queue.isEmpty() && !s.closed) {
            s.notEmpty.wait(g);
        }
        var item = s.queue.popFront();
        if (item.hasValue()) {
            s.notFull.notifyOne();
        }
        return item;
    }

    public func tryRecv(&const self) -> optional[T] {
        const s: &const ChannelShared[T] = self.shared.get();
        var g = s.mtx.lock();
        _ = &g;
        var item = s.queue.popFront();
        if (item.hasValue()) {
            s.notFull.notifyOne();
        }
        return item;
    }

    public func recvTimeout(&const self, timeout: Duration) -> optional[T] {
        const s: &const ChannelShared[T] = self.shared.get();
        var g = s.mtx.lock();
        if (s.queue.isEmpty() && !s.closed) {
            _ = s.notEmpty.waitTimeout(g, timeout);
        }
        var item = s.queue.popFront();
        if (item.hasValue()) {
            s.notFull.notifyOne();
        }
        return item;
    }

    public func len(&const self) -> usize {
        const s: &const ChannelShared[T] = self.shared.get();
        var g = s.mtx.lock();
        _ = &g;
        return s.queue.len();
    }

    public func isClosed(&const self) -> bool {
        const s: &const ChannelShared[T] = self.shared.get();
        var g = s.mtx.lock();
        _ = &g;
        return s.closed && s.queue.isEmpty();
    }

    public func clone(&const self) -> Self {
        return Self(self.shared.clone());
    }

    public func __copy__(&const self) -> Self {
        return self.clone();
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
#[noncopyable, nonmovable]
private struct OneshotShared {
    public var mtx: Mutex;
    public var cv: Condvar;
    #[mutable]
    public var value: optional[T];
    #[mutable]
    public var done: bool;

    public func __construct__(&self) -> void {
        self.mtx = Mutex();
        self.cv = Condvar();
        self.value = optional[T]();
        self.done = false;
    }
}

template[T: type] where (isMovable(T))
#[noncopyable]
public struct OneshotSender {
    private var shared: Arc[OneshotShared[T]];
    #[mutable]
    private var sent: bool;

    private func __construct__(&self, shared: Arc[OneshotShared[T]]) -> void {
        self.shared = move(shared);
        self.sent = false;
    }

    public func send(&const self, value: T) -> bool {
        if (self.sent) {
            return false;
        }
        self.sent = true;
        const s: &const OneshotShared[T] = self.shared.get();
        var g = s.mtx.lock();
        _ = &g;
        if (s.done) {
            return false;
        }
        s.value = optional[T](move(value));
        s.done = true;
        s.cv.notifyAll();
        return true;
    }

    public func __deinit__(&self) -> void {
        if (!self.sent && self.shared.strongCount() > 0) {
            const s: &const OneshotShared[T] = self.shared.get();
            var g = s.mtx.lock();
            _ = &g;
            s.done = true;
            s.cv.notifyAll();
        }
    }
}

template[T: type] where (isMovable(T))
#[noncopyable]
public struct OneshotReceiver {
    private var shared: Arc[OneshotShared[T]];

    private func __construct__(&self, shared: Arc[OneshotShared[T]]) -> void {
        self.shared = move(shared);
    }

    public func recv(&const self) -> optional[T] {
        const s: &const OneshotShared[T] = self.shared.get();
        var g = s.mtx.lock();
        while (!s.done) {
            s.cv.wait(g);
        }
        if (s.value.hasValue()) {
            return optional[T](s.value.take());
        }
        return optional[T]();
    }
}

template[T: type] where (isMovable(T))
public func oneshot() -> tuple[OneshotSender[T], OneshotReceiver[T]] {
    var shared = Arc[OneshotShared[T]].make();
    var rx = OneshotReceiver[T](shared.clone());
    var tx = OneshotSender[T](move(shared));
    return (move(tx), move(rx));
}
