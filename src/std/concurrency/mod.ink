// std.concurrency — Mutex, MutexGuard, MemoryOrder, atomicThreadFence, and Atomic[T] (docs/std/memory.md).

public enum MemoryOrder {
    case Relaxed, Consume, Acquire, Release, AcqRel, SeqCst;
}

// Kept in sync with the compiler intrinsic ABI by the standard library contract test.
private comptime const MutexInit: u16 = 0;
private comptime const MutexDestroy: u16 = 1;
private comptime const MutexLock: u16 = 2;
private comptime const MutexTryLock: u16 = 3;
private comptime const MutexUnlock: u16 = 4;
private comptime const AtomicLoad: u16 = 0;
private comptime const AtomicStore: u16 = 1;
private comptime const AtomicSwap: u16 = 2;
private comptime const AtomicCompareExchange: u16 = 3;
private comptime const AtomicFetchAdd: u16 = 4;
private comptime const AtomicFetchSub: u16 = 5;
private comptime const AtomicFetchAnd: u16 = 6;
private comptime const AtomicFetchOr: u16 = 7;
private comptime const AtomicFetchXor: u16 = 8;
private comptime const AtomicFence: u16 = 9;

template[Op: u16]
private func __ink_mutex_native(raw: *u8) -> bool {}

template[T: type, Op: u16]
private func __ink_atomic_op(ptr: *u8, a: T, b: T, o1: MemoryOrder, o2: MemoryOrder) -> tuple[bool, T] {}

#[noncopyable, nonmovable]
public struct Mutex {
    // 160 bytes, 8-byte aligned inline storage matching INK_MUTEX_STORAGE_BYTES / INK_MUTEX_STORAGE_ALIGN.
    #[mutable]
    private var storage: array[u64, 20];

    public func __construct__(&self) -> void {
        self.storage = [0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0];
        _ = __ink_mutex_native[MutexInit](ptrCast[*u8](addrOf(self.storage)));
    }

    public func lock(&const self) -> MutexGuard {
        const raw = ptrCast[*u8](addrOf(self.storage));
        _ = __ink_mutex_native[MutexLock](raw);
        return MutexGuard(raw);
    }

    public func tryLock(&const self) -> optional[MutexGuard] {
        const raw = ptrCast[*u8](addrOf(self.storage));
        if (__ink_mutex_native[MutexTryLock](raw)) {
            return optional[MutexGuard](MutexGuard(raw));
        }
        return optional[MutexGuard]();
    }

    public func __deinit__(&self) -> void {
        _ = __ink_mutex_native[MutexDestroy](ptrCast[*u8](addrOf(self.storage)));
    }
}

#[noncopyable]
public struct MutexGuard {
    private var raw: *u8;

    public func __construct__(&self) -> void {
        self.raw = nullptr;
    }

    private func __construct__(&self, raw: *u8) -> void {
        self.raw = raw;
    }

    public func __move_assign__(&self, other: &Self) -> void {
        if (addrOf(self) == addrOf(other)) {
            return;
        }
        if (self.raw != nullptr) {
            _ = __ink_mutex_native[MutexUnlock](self.raw);
        }
        self.raw = other.raw;
        other.raw = nullptr;
    }

    public func __deinit__(&self) -> void {
        if (self.raw != nullptr) {
            _ = __ink_mutex_native[MutexUnlock](self.raw);
            self.raw = nullptr;
        }
    }
}

public func atomicThreadFence(order: MemoryOrder) -> void {
    _ = __ink_atomic_op[u8, AtomicFence](nullptr, 0, 0, order, MemoryOrder.Relaxed);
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

    private static func zeroValue() -> T {
        comptime if (T == bool) ${
            return false;
        } else ${
            return cast[T](0);
        }
    }

    public func load(&const self, order: MemoryOrder = MemoryOrder.SeqCst) -> T {
        const z = Self.zeroValue();
        const (_, v) = __ink_atomic_op[T, AtomicLoad](ptrCast[*u8](addrOf(self.value)), z, z, order, MemoryOrder.Relaxed);
        return v;
    }

    public func store(&const self, value: T, order: MemoryOrder = MemoryOrder.SeqCst) -> void {
        _ = __ink_atomic_op[T, AtomicStore](ptrCast[*u8](addrOf(self.value)), value, value, order, MemoryOrder.Relaxed);
    }

    public func exchange(&const self, value: T, order: MemoryOrder = MemoryOrder.SeqCst) -> T {
        const (_, old) = __ink_atomic_op[T, AtomicSwap](ptrCast[*u8](addrOf(self.value)), value, value, order, MemoryOrder.Relaxed);
        return old;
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
        return __ink_atomic_op[T, AtomicCompareExchange](ptrCast[*u8](addrOf(self.value)), expected, desired, success, failure);
    }
}
