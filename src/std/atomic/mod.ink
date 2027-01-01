// std.atomic — Compiler-backed lock-free atomic primitives, MemoryOrder, Atomic[T], AtomicPtr[T], and memory fences.

public enum MemoryOrder {
    case Relaxed, Consume, Acquire, Release, AcqRel, SeqCst;
}

template[T: type]
private func __ink_atomic_load(ptr: *u8, order: MemoryOrder) -> T {}

template[T: type]
private func __ink_atomic_store(ptr: *u8, value: T, order: MemoryOrder) -> void {}

template[T: type]
private func __ink_atomic_exchange(ptr: *u8, value: T, order: MemoryOrder) -> T {}

template[T: type]
private func __ink_atomic_compare_exchange(ptr: *u8, expected: T, desired: T, success: MemoryOrder, failure: MemoryOrder) -> tuple[bool, T] {}

template[T: type]
private func __ink_atomic_fetch_add(ptr: *u8, delta: T, order: MemoryOrder) -> T {}

template[T: type]
private func __ink_atomic_fetch_sub(ptr: *u8, delta: T, order: MemoryOrder) -> T {}

template[T: type]
private func __ink_atomic_fetch_and(ptr: *u8, mask: T, order: MemoryOrder) -> T {}

template[T: type]
private func __ink_atomic_fetch_or(ptr: *u8, mask: T, order: MemoryOrder) -> T {}

template[T: type]
private func __ink_atomic_fetch_xor(ptr: *u8, mask: T, order: MemoryOrder) -> T {}

private func __ink_atomic_fence(order: MemoryOrder) -> void {}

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

    public func fetchUpdate(&const self, setOrder: MemoryOrder, fetchOrder: MemoryOrder, f: func(T) -> optional[T]) -> optional[T] {
        var cur = self.load(fetchOrder);
        while (true) {
            const nextOpt = f(cur);
            if (!nextOpt.hasValue()) {
                return optional[T]();
            }
            const (ok, observed) = self.compareExchangeObserved(cur, nextOpt.value(), setOrder, fetchOrder);
            if (ok) {
                return optional[T](cur);
            }
            cur = observed;
        }
    }

    comptime if (typeInfo(T).kind == TypeKind.Int || typeInfo(T).kind == TypeKind.UInt) ${
        public func fetchAdd(&const self, delta: T, order: MemoryOrder = MemoryOrder.SeqCst) -> T {
            return __ink_atomic_fetch_add[T](ptrCast[*u8](addrOf(self.value)), delta, order);
        }

        public func fetchSub(&const self, delta: T, order: MemoryOrder = MemoryOrder.SeqCst) -> T {
            return __ink_atomic_fetch_sub[T](ptrCast[*u8](addrOf(self.value)), delta, order);
        }

        public func fetchAnd(&const self, mask: T, order: MemoryOrder = MemoryOrder.SeqCst) -> T {
            return __ink_atomic_fetch_and[T](ptrCast[*u8](addrOf(self.value)), mask, order);
        }

        public func fetchOr(&const self, mask: T, order: MemoryOrder = MemoryOrder.SeqCst) -> T {
            return __ink_atomic_fetch_or[T](ptrCast[*u8](addrOf(self.value)), mask, order);
        }

        public func fetchXor(&const self, mask: T, order: MemoryOrder = MemoryOrder.SeqCst) -> T {
            return __ink_atomic_fetch_xor[T](ptrCast[*u8](addrOf(self.value)), mask, order);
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

    public func compareExchange(&const self, expected: *T, desired: *T, success: MemoryOrder, failure: MemoryOrder) -> bool {
        return self.bits.compareExchange(ptrAddr(expected), ptrAddr(desired), success, failure);
    }

    public func compareExchangeObserved(&const self, expected: *T, desired: *T, order: MemoryOrder = MemoryOrder.SeqCst) -> tuple[bool, *T] {
        const (ok, observed) = self.bits.compareExchangeObserved(ptrAddr(expected), ptrAddr(desired), order);
        return (ok, (*T).fromAddr(observed));
    }

    public func compareExchangeObserved(&const self, expected: *T, desired: *T, success: MemoryOrder, failure: MemoryOrder) -> tuple[bool, *T] {
        const (ok, observed) = self.bits.compareExchangeObserved(ptrAddr(expected), ptrAddr(desired), success, failure);
        return (ok, (*T).fromAddr(observed));
    }
}
