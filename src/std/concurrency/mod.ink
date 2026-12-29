// std.concurrency — Mutex, MutexGuard, MemoryOrder, atomicThreadFence, and Atomic[T] (docs/std/memory.md).

public enum MemoryOrder {
    case Relaxed, Consume, Acquire, Release, AcqRel, SeqCst;
}

private func __ink_mutex_native(op: u16, raw: *u8) -> bool {}

template[T: type]
private func __ink_atomic_op(op: u16, ptr: *u8, a: T, b: T, o1: MemoryOrder, o2: MemoryOrder) -> tuple[bool, T] {}

#[noncopyable, nonmovable]
public struct Mutex {
    // 96 bytes, 8-byte aligned inline storage matching INK_MUTEX_STORAGE_BYTES / INK_MUTEX_STORAGE_ALIGN.
    #[mutable]
    private var storage: array[u64, 12];

    public func __construct__(&self) -> void {
        self.storage = [0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0];
        _ = __ink_mutex_native(0, ptrCast[*u8](addrOf(self.storage)));
    }

    public func lock(&const self) -> MutexGuard {
        const raw = ptrCast[*u8](addrOf(self.storage));
        _ = __ink_mutex_native(2, raw);
        return MutexGuard(raw);
    }

    public func tryLock(&const self) -> optional[MutexGuard] {
        const raw = ptrCast[*u8](addrOf(self.storage));
        if (__ink_mutex_native(3, raw)) {
            return optional[MutexGuard](MutexGuard(raw));
        }
        return optional[MutexGuard]();
    }

    public func __deinit__(&self) -> void {
        _ = __ink_mutex_native(1, ptrCast[*u8](addrOf(self.storage)));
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
            _ = __ink_mutex_native(4, self.raw);
        }
        self.raw = other.raw;
        other.raw = nullptr;
    }

    public func __deinit__(&self) -> void {
        if (self.raw != nullptr) {
            _ = __ink_mutex_native(4, self.raw);
            self.raw = nullptr;
        }
    }
}

public func atomicThreadFence(order: MemoryOrder) -> void {
    _ = __ink_atomic_op[u8](9, nullptr, 0, 0, order, MemoryOrder.Relaxed);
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
        const (_, v) = __ink_atomic_op[T](0, ptrCast[*u8](addrOf(self.value)), z, z, order, MemoryOrder.Relaxed);
        return v;
    }

    public func store(&const self, value: T, order: MemoryOrder = MemoryOrder.SeqCst) -> void {
        _ = __ink_atomic_op[T](1, ptrCast[*u8](addrOf(self.value)), value, value, order, MemoryOrder.Relaxed);
    }

    public func exchange(&const self, value: T, order: MemoryOrder = MemoryOrder.SeqCst) -> T {
        const (_, old) = __ink_atomic_op[T](2, ptrCast[*u8](addrOf(self.value)), value, value, order, MemoryOrder.Relaxed);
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
        return __ink_atomic_op[T](3, ptrCast[*u8](addrOf(self.value)), expected, desired, success, failure);
    }
}
