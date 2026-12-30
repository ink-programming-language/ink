// std.concurrency — Mutex, MutexGuard, MemoryOrder, atomicThreadFence, and Atomic[T] (docs/std/memory.md).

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

template[T: type]
private func __ink_atomic_load(ptr: *u8, order: MemoryOrder) -> T {}

template[T: type]
private func __ink_atomic_store(ptr: *u8, value: T, order: MemoryOrder) -> void {}

template[T: type]
private func __ink_atomic_exchange(ptr: *u8, value: T, order: MemoryOrder) -> T {}

template[T: type]
private func __ink_atomic_compare_exchange(ptr: *u8, expected: T, desired: T, success: MemoryOrder, failure: MemoryOrder) -> tuple[bool, T] {}

private func __ink_atomic_fence(order: MemoryOrder) -> void {}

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
}
