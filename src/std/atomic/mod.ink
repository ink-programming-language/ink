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
private func __ink_atomic_compare_exchange_weak(ptr: *u8, expected: T, desired: T, success: MemoryOrder, failure: MemoryOrder) -> tuple[bool, T] {}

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

template[T: type]
private func __ink_atomic_fetch_max(ptr: *u8, val: T, order: MemoryOrder) -> T {}

template[T: type]
private func __ink_atomic_fetch_min(ptr: *u8, val: T, order: MemoryOrder) -> T {}

private func __ink_atomic_fence(order: MemoryOrder) -> void {}

#[abi("C"), linkImport("__ink_thread_yield")]
private func rtAtomicThreadYield() -> void;

#[inline("always")]
public func atomicThreadFence(order: MemoryOrder) -> void {
    __ink_atomic_fence(order);
}

// Signals to the runtime/CPU that the current thread is inside a spin-wait loop.
public func spinLoopHint() -> void {
    rtAtomicThreadYield();
}

#[inline("always")]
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

    #[inline("always")]
    public func load(&const self, order: MemoryOrder = MemoryOrder.SeqCst) -> T {
        return __ink_atomic_load[T](ptrCast[*u8](addrOf(self.value)), order);
    }

    #[inline("always")]
    public func store(&const self, value: T, order: MemoryOrder = MemoryOrder.SeqCst) -> void {
        __ink_atomic_store[T](ptrCast[*u8](addrOf(self.value)), value, order);
    }

    #[inline("always")]
    public func exchange(&const self, value: T, order: MemoryOrder = MemoryOrder.SeqCst) -> T {
        return __ink_atomic_exchange[T](ptrCast[*u8](addrOf(self.value)), value, order);
    }

    #[inline("always")]
    public func compareExchange(&const self, expected: T, desired: T, order: MemoryOrder = MemoryOrder.SeqCst) -> bool {
        const (ok, _) = self.compareExchangeObserved(expected, desired, order, defaultFailureOrder(order));
        return ok;
    }

    #[inline("always")]
    public func compareExchange(&const self, expected: T, desired: T, success: MemoryOrder, failure: MemoryOrder) -> bool {
        const (ok, _) = self.compareExchangeObserved(expected, desired, success, failure);
        return ok;
    }

    #[inline("always")]
    public func compareExchangeObserved(&const self, expected: T, desired: T, order: MemoryOrder = MemoryOrder.SeqCst) -> tuple[bool, T] {
        return self.compareExchangeObserved(expected, desired, order, defaultFailureOrder(order));
    }

    #[inline("always")]
    public func compareExchangeObserved(&const self, expected: T, desired: T, success: MemoryOrder, failure: MemoryOrder) -> tuple[bool, T] {
        return __ink_atomic_compare_exchange[T](ptrCast[*u8](addrOf(self.value)), expected, desired, success, failure);
    }

    #[inline("always")]
    public func compareExchangeWeak(&const self, expected: T, desired: T, order: MemoryOrder = MemoryOrder.SeqCst) -> bool {
        const (ok, _) = self.compareExchangeWeakObserved(expected, desired, order, defaultFailureOrder(order));
        return ok;
    }

    #[inline("always")]
    public func compareExchangeWeak(&const self, expected: T, desired: T, success: MemoryOrder, failure: MemoryOrder) -> bool {
        const (ok, _) = self.compareExchangeWeakObserved(expected, desired, success, failure);
        return ok;
    }

    #[inline("always")]
    public func compareExchangeWeakObserved(&const self, expected: T, desired: T, order: MemoryOrder = MemoryOrder.SeqCst) -> tuple[bool, T] {
        return self.compareExchangeWeakObserved(expected, desired, order, defaultFailureOrder(order));
    }

    #[inline("always")]
    public func compareExchangeWeakObserved(&const self, expected: T, desired: T, success: MemoryOrder, failure: MemoryOrder) -> tuple[bool, T] {
        return __ink_atomic_compare_exchange_weak[T](ptrCast[*u8](addrOf(self.value)), expected, desired, success, failure);
    }

    public func fetchUpdate(&const self, setOrder: MemoryOrder, fetchOrder: MemoryOrder, f: func(T) -> optional[T]) -> optional[T] {
        var cur = self.load(fetchOrder);
        while (true) {
            const nextOpt = f(cur);
            if (!nextOpt.hasValue()) {
                return optional[T]();
            }
            const (ok, observed) = self.compareExchangeWeakObserved(cur, nextOpt.value(), setOrder, fetchOrder);
            if (ok) {
                return optional[T](cur);
            }
            cur = observed;
        }
    }

    comptime if (T == bool) ${
        public func fetchAnd(&const self, val: bool, order: MemoryOrder = MemoryOrder.SeqCst) -> bool {
            const failOrder = defaultFailureOrder(order);
            var cur = self.load(failOrder);
            while (true) {
                const next = cur && val;
                const (ok, observed) = self.compareExchangeWeakObserved(cur, next, order, failOrder);
                if (ok) {
                    return cur;
                }
                cur = observed;
            }
        }

        public func fetchOr(&const self, val: bool, order: MemoryOrder = MemoryOrder.SeqCst) -> bool {
            const failOrder = defaultFailureOrder(order);
            var cur = self.load(failOrder);
            while (true) {
                const next = cur || val;
                const (ok, observed) = self.compareExchangeWeakObserved(cur, next, order, failOrder);
                if (ok) {
                    return cur;
                }
                cur = observed;
            }
        }

        public func fetchXor(&const self, val: bool, order: MemoryOrder = MemoryOrder.SeqCst) -> bool {
            const failOrder = defaultFailureOrder(order);
            var cur = self.load(failOrder);
            while (true) {
                const next = cur != val;
                const (ok, observed) = self.compareExchangeWeakObserved(cur, next, order, failOrder);
                if (ok) {
                    return cur;
                }
                cur = observed;
            }
        }

        public func fetchNand(&const self, val: bool, order: MemoryOrder = MemoryOrder.SeqCst) -> bool {
            const failOrder = defaultFailureOrder(order);
            var cur = self.load(failOrder);
            while (true) {
                const next = !(cur && val);
                const (ok, observed) = self.compareExchangeWeakObserved(cur, next, order, failOrder);
                if (ok) {
                    return cur;
                }
                cur = observed;
            }
        }
    }

    comptime if (typeInfo(T).kind == TypeKind.Int || typeInfo(T).kind == TypeKind.UInt) ${
        #[inline("always")]
        public func fetchAdd(&const self, delta: T, order: MemoryOrder = MemoryOrder.SeqCst) -> T {
            return __ink_atomic_fetch_add[T](ptrCast[*u8](addrOf(self.value)), delta, order);
        }

        #[inline("always")]
        public func fetchSub(&const self, delta: T, order: MemoryOrder = MemoryOrder.SeqCst) -> T {
            return __ink_atomic_fetch_sub[T](ptrCast[*u8](addrOf(self.value)), delta, order);
        }

        #[inline("always")]
        public func fetchAnd(&const self, mask: T, order: MemoryOrder = MemoryOrder.SeqCst) -> T {
            return __ink_atomic_fetch_and[T](ptrCast[*u8](addrOf(self.value)), mask, order);
        }

        #[inline("always")]
        public func fetchOr(&const self, mask: T, order: MemoryOrder = MemoryOrder.SeqCst) -> T {
            return __ink_atomic_fetch_or[T](ptrCast[*u8](addrOf(self.value)), mask, order);
        }

        #[inline("always")]
        public func fetchXor(&const self, mask: T, order: MemoryOrder = MemoryOrder.SeqCst) -> T {
            return __ink_atomic_fetch_xor[T](ptrCast[*u8](addrOf(self.value)), mask, order);
        }

        #[inline("always")]
        public func fetchMax(&const self, val: T, order: MemoryOrder = MemoryOrder.SeqCst) -> T {
            return __ink_atomic_fetch_max[T](ptrCast[*u8](addrOf(self.value)), val, order);
        }

        #[inline("always")]
        public func fetchMin(&const self, val: T, order: MemoryOrder = MemoryOrder.SeqCst) -> T {
            return __ink_atomic_fetch_min[T](ptrCast[*u8](addrOf(self.value)), val, order);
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

    #[inline("always")]
    public func load(&const self, order: MemoryOrder = MemoryOrder.SeqCst) -> *T {
        return (*T).fromAddr(self.bits.load(order));
    }

    #[inline("always")]
    public func store(&const self, ptr: *T, order: MemoryOrder = MemoryOrder.SeqCst) -> void {
        self.bits.store(ptrAddr(ptr), order);
    }

    #[inline("always")]
    public func exchange(&const self, ptr: *T, order: MemoryOrder = MemoryOrder.SeqCst) -> *T {
        return (*T).fromAddr(self.bits.exchange(ptrAddr(ptr), order));
    }

    #[inline("always")]
    public func compareExchange(&const self, expected: *T, desired: *T, order: MemoryOrder = MemoryOrder.SeqCst) -> bool {
        return self.bits.compareExchange(ptrAddr(expected), ptrAddr(desired), order);
    }

    #[inline("always")]
    public func compareExchange(&const self, expected: *T, desired: *T, success: MemoryOrder, failure: MemoryOrder) -> bool {
        return self.bits.compareExchange(ptrAddr(expected), ptrAddr(desired), success, failure);
    }

    #[inline("always")]
    public func compareExchangeObserved(&const self, expected: *T, desired: *T, order: MemoryOrder = MemoryOrder.SeqCst) -> tuple[bool, *T] {
        const (ok, observed) = self.bits.compareExchangeObserved(ptrAddr(expected), ptrAddr(desired), order);
        return (ok, (*T).fromAddr(observed));
    }

    #[inline("always")]
    public func compareExchangeObserved(&const self, expected: *T, desired: *T, success: MemoryOrder, failure: MemoryOrder) -> tuple[bool, *T] {
        const (ok, observed) = self.bits.compareExchangeObserved(ptrAddr(expected), ptrAddr(desired), success, failure);
        return (ok, (*T).fromAddr(observed));
    }

    #[inline("always")]
    public func compareExchangeWeak(&const self, expected: *T, desired: *T, order: MemoryOrder = MemoryOrder.SeqCst) -> bool {
        return self.bits.compareExchangeWeak(ptrAddr(expected), ptrAddr(desired), order);
    }

    #[inline("always")]
    public func compareExchangeWeak(&const self, expected: *T, desired: *T, success: MemoryOrder, failure: MemoryOrder) -> bool {
        return self.bits.compareExchangeWeak(ptrAddr(expected), ptrAddr(desired), success, failure);
    }

    #[inline("always")]
    public func compareExchangeWeakObserved(&const self, expected: *T, desired: *T, order: MemoryOrder = MemoryOrder.SeqCst) -> tuple[bool, *T] {
        const (ok, observed) = self.bits.compareExchangeWeakObserved(ptrAddr(expected), ptrAddr(desired), order);
        return (ok, (*T).fromAddr(observed));
    }

    #[inline("always")]
    public func compareExchangeWeakObserved(&const self, expected: *T, desired: *T, success: MemoryOrder, failure: MemoryOrder) -> tuple[bool, *T] {
        const (ok, observed) = self.bits.compareExchangeWeakObserved(ptrAddr(expected), ptrAddr(desired), success, failure);
        return (ok, (*T).fromAddr(observed));
    }

    public func fetchUpdate(&const self, setOrder: MemoryOrder, fetchOrder: MemoryOrder, f: func(*T) -> optional[*T]) -> optional[*T] {
        var cur = self.load(fetchOrder);
        while (true) {
            const nextOpt = f(cur);
            if (!nextOpt.hasValue()) {
                return optional[*T]();
            }
            const (ok, observed) = self.compareExchangeWeakObserved(cur, nextOpt.value(), setOrder, fetchOrder);
            if (ok) {
                return optional[*T](cur);
            }
            cur = observed;
        }
    }
}
