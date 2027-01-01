// std.concurrency — RawMutex, Mutex[T], RawRwLock, RwLock[T], Condvar, Semaphore, Barrier, Latch, Once/OnceCell/LazyLock, OS Threads, TLS, sync Channels, and re-exported std.atomic primitives.

from std.core import MaybeUninit, Result, trapCapacityOverflow;
from std.atomic import Atomic as _Atomic, AtomicPtr as _AtomicPtr, MemoryOrder as _MemoryOrder, atomicThreadFence as _atomicThreadFence;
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

public func atomicThreadFence(order: MemoryOrder) -> void {
    _atomicThreadFence(order);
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

    public func rawGuard(&self) -> &RawMutexGuard {
        return self.guard;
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
// RawRwLock & RwLock[T] — Reader-Writer Lock
// ============================================================================

#[noncopyable, nonmovable]
public struct RawRwLock {
    private var handle: *u8;

    public func __construct__(&self) -> void {
        self.handle = rtRwLockCreate();
    }

    func rawHandle(&const self) -> *u8 {
        return self.handle;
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
// Condvar — Condition variable paired with RawMutexGuard
// ============================================================================

#[noncopyable, nonmovable]
public struct Condvar {
    private var handle: *u8;

    public func __construct__(&self) -> void {
        self.handle = rtCondvarCreate();
    }

    public func wait(&const self, guard: &RawMutexGuard) -> void {
        rtCondvarWait(self.handle, guard.rawMutexPtr());
    }

    // Returns true if notified before timeout, false if timed out.
    public func waitTimeout(&const self, guard: &RawMutexGuard, timeout: Duration) -> bool {
        var ms = timeout.asMillis();
        if (ms == 0 && !timeout.isZero()) {
            ms = 1;
        }
        return rtCondvarWaitMs(self.handle, guard.rawMutexPtr(), ms);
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
    private var mtx: RawMutex;
    private var cv: Condvar;
    #[mutable]
    private var permits: usize;

    public func __construct__(&self, initialPermits: usize) -> void {
        self.mtx = RawMutex();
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
        const nextOpt = self.permits.checkedAdd(count);
        if (!nextOpt.hasValue()) {
            trapCapacityOverflow();
        }
        self.permits = nextOpt.value();
        // Broadcast so multi-permit waiters (acquire(k)) are never stranded behind single-permit notifications.
        self.cv.notifyAll();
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
    private var mtx: RawMutex;
    private var cv: Condvar;
    #[mutable]
    private var count: usize;

    public func __construct__(&self, initialCount: usize) -> void {
        self.mtx = RawMutex();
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
// OS Threads & ThreadLocalPtr
// ============================================================================

template[T: type] where (T == void || (isMovable(T) && !typeInfo(T).isComptimeOnly))
#[noncopyable, nonmovable]
private struct ThreadStartCtx {
    #[mutable]
    public var body: optional[func() -> T];
    comptime if (T != void) ${
        #[mutable]
        public var result: optional[T];
    }

    public func __construct__(&self, body: func() -> T) -> void {
        self.body = optional[func() -> T](move(body));
        comptime if (T != void) ${
            self.result = optional[T]();
        }
    }
}

template[T: type] where (T == void || (isMovable(T) && !typeInfo(T).isComptimeOnly))
#[abi("C")]
private func threadTrampoline(rawHolder: *u8) -> void {
    const holder = ptrCast[*Arc[ThreadStartCtx[T]]](rawHolder);
    var shared = holder->clone();
    delete holder;
    const ctx: &const ThreadStartCtx[T] = shared.get();
    var body = ctx.body.take();
    comptime if (T == void) ${
        body();
    } else ${
        var res = body();
        ctx.result = optional[T](move(res));
    }
}

template[T: type] where (T == void || (isMovable(T) && !typeInfo(T).isComptimeOnly))
#[noncopyable]
public struct ThreadJoinHandle {
    private var handle: *u8;
    private var shared: Arc[ThreadStartCtx[T]];

    private func __construct__(&self, handle: *u8, shared: Arc[ThreadStartCtx[T]]) -> void {
        self.handle = handle;
        self.shared = move(shared);
    }

    public func isJoinable(&const self) -> bool {
        return self.handle != nullptr;
    }

    public func join(self) -> T {
        var owned = move(self);
        const h = owned.handle;
        owned.handle = nullptr;
        if (h != nullptr) {
            _ = rtThreadJoin(h);
        }
        comptime if (T == void) ${
            return;
        } else ${
            return owned.shared.get().result.take();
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
            _ = rtThreadJoin(self.handle);
            self.handle = nullptr;
        }
        self.handle = other.handle;
        swap(self.shared, other.shared);
        other.handle = nullptr;
    }

    public func __deinit__(&self) -> void {
        if (self.handle != nullptr) {
            _ = rtThreadJoin(self.handle);
            self.handle = nullptr;
        }
    }
}

public using VoidThreadHandle = ThreadJoinHandle[void];

public struct Thread {
    template[T: type] where (T == void || (isMovable(T) && !typeInfo(T).isComptimeOnly))
    public static func trySpawn(f: func() -> T) -> Result[ThreadJoinHandle[T], IoError] {
        var shared = Arc[ThreadStartCtx[T]].make(move(f));
        const holder = new Arc[ThreadStartCtx[T]](shared.clone());
        var err: i32 = 0;
        const h = rtThreadSpawn(threadTrampoline[T], ptrCast[*u8](holder), addrOf(err));
        if (h == nullptr) {
            delete holder;
            return Result[ThreadJoinHandle[T], IoError].err(IoError.fromOsError(err));
        }
        return Result[ThreadJoinHandle[T], IoError].ok(ThreadJoinHandle[T](h, move(shared)));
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
    private var shared: Arc[ChannelShared[T]];
    private var active: bool;

    private func __construct__(&self, shared: Arc[ChannelShared[T]]) -> void {
        self.shared = move(shared);
        self.active = true;
    }

    private func releaseSender(&self) -> void {
        if (!self.active) {
            return;
        }
        self.active = false;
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

    public func send(&const self, value: T) -> bool {
        if (!self.active) {
            return false;
        }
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
        if (!self.active) {
            return false;
        }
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
        if (!self.active) {
            return;
        }
        const s: &const ChannelShared[T] = self.shared.get();
        var g = s.mtx.lock();
        _ = &g;
        s.closed = true;
        s.notEmpty.notifyAll();
        s.notFull.notifyAll();
    }

    public func isClosed(&const self) -> bool {
        if (!self.active) {
            return true;
        }
        const s: &const ChannelShared[T] = self.shared.get();
        var g = s.mtx.lock();
        _ = &g;
        return s.closed;
    }

    public func clone(&const self) -> Self {
        if (!self.active) {
            var dead = Self(self.shared.clone());
            dead.active = false;
            return dead;
        }
        const s: &const ChannelShared[T] = self.shared.get();
        {
            var g = s.mtx.lock();
            _ = &g;
            s.senderCount += 1;
        }
        return Self(self.shared.clone());
    }

    public func __copy__(&const self) -> Self {
        return self.clone();
    }

    public func __assign__(&self, other: &const Self) -> void {
        if (addrOf(self) == addrOf(other)) {
            return;
        }
        self.releaseSender();
        if (other.active) {
            const s: &const ChannelShared[T] = other.shared.get();
            {
                var g = s.mtx.lock();
                _ = &g;
                s.senderCount += 1;
            }
            self.shared = other.shared.clone();
            self.active = true;
        }
    }

    public func __move_assign__(&self, other: &Self) -> void {
        if (addrOf(self) == addrOf(other)) {
            return;
        }
        self.releaseSender();
        swap(self.shared, other.shared);
        self.active = other.active;
        other.active = false;
    }

    public func __deinit__(&self) -> void {
        self.releaseSender();
    }
}

template[T: type] where (isMovable(T))
public struct Receiver {
    private var shared: Arc[ChannelShared[T]];
    private var active: bool;

    private func __construct__(&self, shared: Arc[ChannelShared[T]]) -> void {
        self.shared = move(shared);
        self.active = true;
    }

    private func releaseReceiver(&self) -> void {
        if (!self.active) {
            return;
        }
        self.active = false;
        if (self.shared.strongCount() > 0) {
            const s: &const ChannelShared[T] = self.shared.get();
            var g = s.mtx.lock();
            _ = &g;
            if (s.receiverCount > 0) {
                s.receiverCount -= 1;
                if (s.receiverCount == 0) {
                    s.closed = true;
                    s.notFull.notifyAll();
                }
            }
        }
    }

    public func recv(&const self) -> optional[T] {
        if (!self.active) {
            return optional[T]();
        }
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
        if (!self.active) {
            return optional[T]();
        }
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
        if (!self.active) {
            return optional[T]();
        }
        const s: &const ChannelShared[T] = self.shared.get();
        const deadline = Instant.now().addDuration(timeout);
        var g = s.mtx.lock();
        while (s.queue.isEmpty() && !s.closed) {
            const now = Instant.now();
            if (now >= deadline) {
                break;
            }
            const rem = deadline.durationSince(now);
            if (!s.notEmpty.waitTimeout(g, rem)) {
                break;
            }
        }
        var item = s.queue.popFront();
        if (item.hasValue()) {
            s.notFull.notifyOne();
        }
        return item;
    }

    public func len(&const self) -> usize {
        if (!self.active) {
            return 0;
        }
        const s: &const ChannelShared[T] = self.shared.get();
        var g = s.mtx.lock();
        _ = &g;
        return s.queue.len();
    }

    public func isClosed(&const self) -> bool {
        if (!self.active) {
            return true;
        }
        const s: &const ChannelShared[T] = self.shared.get();
        var g = s.mtx.lock();
        _ = &g;
        return s.closed && s.queue.isEmpty();
    }

    public func clone(&const self) -> Self {
        if (!self.active) {
            var dead = Self(self.shared.clone());
            dead.active = false;
            return dead;
        }
        const s: &const ChannelShared[T] = self.shared.get();
        {
            var g = s.mtx.lock();
            _ = &g;
            s.receiverCount += 1;
        }
        return Self(self.shared.clone());
    }

    public func __copy__(&const self) -> Self {
        return self.clone();
    }

    public func __assign__(&self, other: &const Self) -> void {
        if (addrOf(self) == addrOf(other)) {
            return;
        }
        self.releaseReceiver();
        if (other.active) {
            const s: &const ChannelShared[T] = other.shared.get();
            {
                var g = s.mtx.lock();
                _ = &g;
                s.receiverCount += 1;
            }
            self.shared = other.shared.clone();
            self.active = true;
        }
    }

    public func __move_assign__(&self, other: &Self) -> void {
        if (addrOf(self) == addrOf(other)) {
            return;
        }
        self.releaseReceiver();
        swap(self.shared, other.shared);
        self.active = other.active;
        other.active = false;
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
            var g = s.mtx.lock();
            _ = &g;
            s.done = true;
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
