// std.iter — Synchronous/asynchronous generators and leak-free composable lazy Iter[T] pipelines.

from std.collections import List, Set;
from std.memory import Rc;
from std.task import Task;

#[abi("C"), linkImport("__ink_generator_sync_next")]
private func rtGeneratorSyncNext(frame: *u8, dispatch: *const u8, out: *u8) -> u8;

#[abi("C"), linkImport("__ink_generator_destroy")]
private func rtGeneratorDestroy(frame: *u8, dispatch: *const u8) -> void;

private comptime const GenYielded: u8 = 1;

template[T: type]
private union GeneratorSlot {
    var empty: u8 = 0;
    var item: T;
}

template[T: type]
#[noncopyable]
public struct Generator {
    private var frame: *u8;
    private var dispatch: *const u8;

    private func __construct__(&self, frame: *u8, dispatch: *const u8) -> void {
        self.frame = frame;
        self.dispatch = dispatch;
    }

    public func __move_assign__(&self, other: &Self) -> void {
        swap(self.frame, other.frame);
        swap(self.dispatch, other.dispatch);
    }

    public func next(&self) -> optional[T] {
        if (self.frame == nullptr || self.dispatch == nullptr) {
            return optional[T]();
        }
        var slot = GeneratorSlot[T]();
        const status = rtGeneratorSyncNext(self.frame, self.dispatch, ptrCast[*u8](addrOf(slot.item)));
        if (status == GenYielded) {
            return optional[T](move(slot).item);
        }
        return optional[T]();
    }

    public func items(&self) -> GeneratorItems[T] {
        return GeneratorItems[T](self);
    }

    public func __deinit__(&self) -> void {
        if (self.frame != nullptr && self.dispatch != nullptr) {
            rtGeneratorDestroy(self.frame, self.dispatch);
            self.frame = nullptr;
            self.dispatch = nullptr;
        }
    }
}

template[T: type]
public func consume(source: Generator[T]) -> OwnedItems[T] {
    return OwnedItems[T](move(source));
}

template[T: type]
#[noncopyable]
public struct OwnedItems {
    #[mutable]
    private var source: Generator[T];

    public func __iter__(&const self) -> GeneratorIterator[T] {
        return GeneratorIterator[T](self.source);
    }
}

template[T: type]
public struct GeneratorItems {
    private const source: &Generator[T];

    public func __iter__(&const self) -> GeneratorIterator[T] {
        return GeneratorIterator[T](self.source);
    }
}

template[T: type]
public struct GeneratorIterator {
    private const source: &Generator[T];

    public func __next__(&self) -> optional[T] {
        return self.source.next();
    }
}

template[T: type]
#[noncopyable]
public struct AsyncGenerator {
    private var frame: *u8;
    private var dispatch: *const u8;

    private func __construct__(&self, frame: *u8, dispatch: *const u8) -> void {
        self.frame = frame;
        self.dispatch = dispatch;
    }

    public func __move_assign__(&self, other: &Self) -> void {
        swap(self.frame, other.frame);
        swap(self.dispatch, other.dispatch);
    }

    public func next(&self) -> Task[optional[T]] {}

    public func __deinit__(&self) -> void {
        if (self.frame != nullptr && self.dispatch != nullptr) {
            rtGeneratorDestroy(self.frame, self.dispatch);
            self.frame = nullptr;
            self.dispatch = nullptr;
        }
    }
}

// ============================================================================
// Iter[T] — Composable lazy functional iterator pipeline (RC-backed, zero leaks)
// ============================================================================

template[T: type] where (isMovable(T))
#[noncopyable]
private struct IterCell {
    #[mutable]
    public var value: T;

    public func __construct__(&self, value: T) -> void {
        self.value = move(value);
    }
}

template[T: type] where (isMovable(T) && !typeInfo(T).isComptimeOnly)
#[noncopyable]
private struct IterStep {
    public var stepFn: func() -> optional[T];

    public func __construct__(&self, stepFn: func() -> optional[T]) -> void {
        self.stepFn = move(stepFn);
    }

    public func call(&const self) -> optional[T] {
        return (self.stepFn)();
    }
}

template[T: type] where (isMovable(T) && !typeInfo(T).isComptimeOnly)
public struct Iter {
    private var step: Rc[IterStep[T]];

    public func __construct__(&self, stepFn: func() -> optional[T]) -> void {
        self.step = Rc[IterStep[T]].make(move(stepFn));
    }

    private func __construct__(&self, step: Rc[IterStep[T]], _tag: u8) -> void {
        self.step = move(step);
    }

    public static func fromFn(stepFn: func() -> optional[T]) -> Self {
        return Self(move(stepFn));
    }

    public static func empty() -> Self {
        return Self(lambda() -> optional[T] {
            return optional[T]();
        });
    }

    public static func once(value: T) -> Self {
        const cell = Rc[IterCell[optional[T]]].make(optional[T](move(value)));
        return Self(lambda[cell = move(cell)]() -> optional[T] {
            const c: &const IterCell[optional[T]] = cell.get();
            if (c.value.hasValue()) {
                return optional[T](c.value.take());
            }
            return optional[T]();
        });
    }

    comptime if (isCopyConstructible(T)) ${
        public static func fromSlice(s: slice[T]) -> Self {
            const idx = Rc[IterCell[usize]].make(cast[usize](0));
            return Self(lambda[s, idx = move(idx)]() -> optional[T] {
                const c: &const IterCell[usize] = idx.get();
                if (c.value >= s.len()) {
                    return optional[T]();
                }
                const cur = c.value;
                c.value = cur + 1;
                return optional[T](s.getUnchecked(cur));
            });
        }

        public static func repeat(value: T, count: usize) -> Self {
            const rem = Rc[IterCell[usize]].make(count);
            return Self(lambda[value = move(value), rem = move(rem)]() -> optional[T] {
                const c: &const IterCell[usize] = rem.get();
                if (c.value == 0) {
                    return optional[T]();
                }
                c.value = c.value - 1;
                return optional[T](value);
            });
        }
    }

    public func next(&self) -> optional[T] {
        return self.step.get().call();
    }

    public func __next__(&self) -> optional[T] {
        return self.step.get().call();
    }

    public func __iter__(&const self) -> Self {
        return Self(self.step.clone(), 0);
    }

    // ---- Lazy adapters ----

    template[U: type] where (isMovable(U) && !typeInfo(U).isComptimeOnly)
    public func map(self, f: func(T) -> U) -> Iter[U] {
        const src = self.step.clone();
        return Iter[U](lambda[src = move(src), f = move(f)]() -> optional[U] {
            var item = src.get().call();
            if (!item.hasValue()) {
                return optional[U]();
            }
            return optional[U](f(item.take()));
        });
    }

    public func filter(self, pred: func(&const T) -> bool) -> Iter[T] {
        const src = self.step.clone();
        return Iter[T](lambda[src = move(src), pred = move(pred)]() -> optional[T] {
            while (true) {
                var item = src.get().call();
                if (!item.hasValue()) {
                    return optional[T]();
                }
                if (pred(item.value())) {
                    return item;
                }
            }
        });
    }

    template[U: type] where (isMovable(U) && !typeInfo(U).isComptimeOnly)
    public func filterMap(self, f: func(T) -> optional[U]) -> Iter[U] {
        const src = self.step.clone();
        return Iter[U](lambda[src = move(src), f = move(f)]() -> optional[U] {
            while (true) {
                var item = src.get().call();
                if (!item.hasValue()) {
                    return optional[U]();
                }
                var mapped = f(item.take());
                if (mapped.hasValue()) {
                    return mapped;
                }
            }
        });
    }

    public func take(self, n: usize) -> Iter[T] {
        const src = self.step.clone();
        const rem = Rc[IterCell[usize]].make(n);
        return Iter[T](lambda[src = move(src), rem = move(rem)]() -> optional[T] {
            const c: &const IterCell[usize] = rem.get();
            if (c.value == 0) {
                return optional[T]();
            }
            c.value = c.value - 1;
            return src.get().call();
        });
    }

    public func skip(self, n: usize) -> Iter[T] {
        const src = self.step.clone();
        const toSkip = Rc[IterCell[usize]].make(n);
        return Iter[T](lambda[src = move(src), toSkip = move(toSkip)]() -> optional[T] {
            const c: &const IterCell[usize] = toSkip.get();
            while (c.value > 0) {
                c.value = c.value - 1;
                if (!src.get().call().hasValue()) {
                    return optional[T]();
                }
            }
            return src.get().call();
        });
    }

    public func takeWhile(self, pred: func(&const T) -> bool) -> Iter[T] {
        const src = self.step.clone();
        const done = Rc[IterCell[bool]].make(false);
        return Iter[T](lambda[src = move(src), pred = move(pred), done = move(done)]() -> optional[T] {
            const c: &const IterCell[bool] = done.get();
            if (c.value) {
                return optional[T]();
            }
            var item = src.get().call();
            if (!item.hasValue() || !pred(item.value())) {
                c.value = true;
                return optional[T]();
            }
            return item;
        });
    }

    public func skipWhile(self, pred: func(&const T) -> bool) -> Iter[T] {
        const src = self.step.clone();
        const skipping = Rc[IterCell[bool]].make(true);
        return Iter[T](lambda[src = move(src), pred = move(pred), skipping = move(skipping)]() -> optional[T] {
            const c: &const IterCell[bool] = skipping.get();
            while (true) {
                var item = src.get().call();
                if (!item.hasValue()) {
                    return optional[T]();
                }
                if (!c.value || !pred(item.value())) {
                    c.value = false;
                    return item;
                }
            }
        });
    }

    public func stepBy(self, step: usize) -> Iter[T] {
        const stride = if (step == 0) cast[usize](1) else step;
        const src = self.step.clone();
        const first = Rc[IterCell[bool]].make(true);
        return Iter[T](lambda[src = move(src), stride, first = move(first)]() -> optional[T] {
            const c: &const IterCell[bool] = first.get();
            if (c.value) {
                c.value = false;
                return src.get().call();
            }
            for (var i: usize = 1; i < stride; i += 1) {
                if (!src.get().call().hasValue()) {
                    return optional[T]();
                }
            }
            return src.get().call();
        });
    }

    template[Idx: type = usize]
    public func enumerate(self) -> Iter[tuple[Idx, T]] {
        const src = self.step.clone();
        const idx = Rc[IterCell[usize]].make(cast[usize](0));
        return Iter[tuple[Idx, T]](lambda[src = move(src), idx = move(idx)]() -> optional[tuple[Idx, T]] {
            var item = src.get().call();
            if (!item.hasValue()) {
                return optional[tuple[Idx, T]]();
            }
            const c: &const IterCell[usize] = idx.get();
            const cur = c.value;
            c.value = cur + 1;
            return optional[tuple[Idx, T]]((cast[Idx](cur), item.take()));
        });
    }

    template[U: type] where (isMovable(U) && !typeInfo(U).isComptimeOnly)
    public func zip(self, other: Iter[U]) -> Iter[tuple[T, U]] {
        const a = self.step.clone();
        const b = other.step.clone();
        return Iter[tuple[T, U]](lambda[a = move(a), b = move(b)]() -> optional[tuple[T, U]] {
            var lhs = a.get().call();
            if (!lhs.hasValue()) {
                return optional[tuple[T, U]]();
            }
            var rhs = b.get().call();
            if (!rhs.hasValue()) {
                return optional[tuple[T, U]]();
            }
            return optional[tuple[T, U]]((lhs.take(), rhs.take()));
        });
    }

    public func chain(self, other: Iter[T]) -> Iter[T] {
        const a = self.step.clone();
        const b = other.step.clone();
        const onSecond = Rc[IterCell[bool]].make(false);
        return Iter[T](lambda[a = move(a), b = move(b), onSecond = move(onSecond)]() -> optional[T] {
            const c: &const IterCell[bool] = onSecond.get();
            if (!c.value) {
                var item = a.get().call();
                if (item.hasValue()) {
                    return item;
                }
                c.value = true;
            }
            return b.get().call();
        });
    }

    public func inspect(self, f: func(&const T) -> void) -> Iter[T] {
        const src = self.step.clone();
        return Iter[T](lambda[src = move(src), f = move(f)]() -> optional[T] {
            var item = src.get().call();
            if (item.hasValue()) {
                f(item.value());
            }
            return item;
        });
    }

    // ---- Consumers ----

    public func forEach(self, f: func(T) -> void) -> void {
        while (true) {
            var item = self.step.get().call();
            if (!item.hasValue()) {
                break;
            }
            f(item.take());
        }
    }

    template[Acc: type] where (isMovable(Acc) && !typeInfo(Acc).isComptimeOnly)
    public func fold(self, init: Acc, f: func(Acc, T) -> Acc) -> Acc {
        var acc = move(init);
        while (true) {
            var item = self.step.get().call();
            if (!item.hasValue()) {
                break;
            }
            acc = f(move(acc), item.take());
        }
        return acc;
    }

    public func reduce(self, f: func(T, T) -> T) -> optional[T] {
        var first = self.step.get().call();
        if (!first.hasValue()) {
            return optional[T]();
        }
        var acc = first.take();
        while (true) {
            var item = self.step.get().call();
            if (!item.hasValue()) {
                break;
            }
            acc = f(move(acc), item.take());
        }
        return optional[T](move(acc));
    }

    public func count(self) -> usize {
        var n: usize = 0;
        while (self.step.get().call().hasValue()) {
            n += 1;
        }
        return n;
    }

    public func any(self, pred: func(&const T) -> bool) -> bool {
        while (true) {
            var item = self.step.get().call();
            if (!item.hasValue()) {
                return false;
            }
            if (pred(item.value())) {
                return true;
            }
        }
    }

    public func all(self, pred: func(&const T) -> bool) -> bool {
        while (true) {
            var item = self.step.get().call();
            if (!item.hasValue()) {
                return true;
            }
            if (!pred(item.value())) {
                return false;
            }
        }
    }

    public func find(self, pred: func(&const T) -> bool) -> optional[T] {
        while (true) {
            var item = self.step.get().call();
            if (!item.hasValue()) {
                return optional[T]();
            }
            if (pred(item.value())) {
                return item;
            }
        }
    }

    public func position(self, pred: func(&const T) -> bool) -> optional[usize] {
        var idx: usize = 0;
        while (true) {
            var item = self.step.get().call();
            if (!item.hasValue()) {
                return optional[usize]();
            }
            if (pred(item.value())) {
                return optional[usize](idx);
            }
            idx += 1;
        }
    }

    public func nth(self, n: usize) -> optional[T] {
        var i: usize = 0;
        while (true) {
            var item = self.step.get().call();
            if (!item.hasValue()) {
                return optional[T]();
            }
            if (i == n) {
                return item;
            }
            i += 1;
        }
    }

    public func last(self) -> optional[T] {
        var result = optional[T]();
        while (true) {
            var item = self.step.get().call();
            if (!item.hasValue()) {
                return result;
            }
            result = move(item);
        }
    }

    comptime if (hasLt(T)) ${
        public func min(self) -> optional[T] {
            var best = self.step.get().call();
            if (!best.hasValue()) {
                return best;
            }
            while (true) {
                var item = self.step.get().call();
                if (!item.hasValue()) {
                    return best;
                }
                if (item.value() < best.value()) {
                    best = move(item);
                }
            }
        }

        public func max(self) -> optional[T] {
            var best = self.step.get().call();
            if (!best.hasValue()) {
                return best;
            }
            while (true) {
                var item = self.step.get().call();
                if (!item.hasValue()) {
                    return best;
                }
                if (best.value() < item.value()) {
                    best = move(item);
                }
            }
        }
    }

    comptime if (typeInfo(T).kind == TypeKind.Int || typeInfo(T).kind == TypeKind.UInt || typeInfo(T).kind == TypeKind.Float) ${
        public func sum(self) -> T {
            var total: T = cast[T](0);
            while (true) {
                var item = self.step.get().call();
                if (!item.hasValue()) {
                    return total;
                }
                total = total + item.take();
            }
        }

        public func product(self) -> T {
            var total: T = cast[T](1);
            while (true) {
                var item = self.step.get().call();
                if (!item.hasValue()) {
                    return total;
                }
                total = total * item.take();
            }
        }
    }

    public func collectList(self) -> List[T] {
        var out = List[T]();
        while (true) {
            var item = self.step.get().call();
            if (!item.hasValue()) {
                return out;
            }
            out.push(item.take());
        }
    }

    comptime if (hasEq(T)) ${
        public func collectSet(self) -> Set[T] {
            var out = Set[T]();
            while (true) {
                var item = self.step.get().call();
                if (!item.hasValue()) {
                    return out;
                }
                _ = out.insert(item.take());
            }
        }
    }
}

// ============================================================================
// Top-level Iter factories
// ============================================================================

template[T: type] where (isCopyConstructible(T) && !typeInfo(T).isComptimeOnly)
public func iterSlice(s: slice[T]) -> Iter[T] {
    return Iter[T].fromSlice(s);
}

public func iterRange(start: i64, end: i64) -> Iter[i64] {
    const cur = Rc[IterCell[i64]].make(start);
    return Iter[i64](lambda[cur = move(cur), end]() -> optional[i64] {
        const c: &const IterCell[i64] = cur.get();
        if (c.value >= end) {
            return optional[i64]();
        }
        const v = c.value;
        c.value = v + 1;
        return optional[i64](v);
    });
}

public func iterRangeStep(start: i64, end: i64, step: i64) -> Iter[i64] {
    const cur = Rc[IterCell[i64]].make(start);
    return Iter[i64](lambda[cur = move(cur), end, step]() -> optional[i64] {
        const c: &const IterCell[i64] = cur.get();
        if (step == 0 || (step > 0 && c.value >= end) || (step < 0 && c.value <= end)) {
            return optional[i64]();
        }
        const v = c.value;
        c.value = v + step;
        return optional[i64](v);
    });
}

template[T: type] where (isMovable(T) && !typeInfo(T).isComptimeOnly)
public func iterGenerator(gen: &Generator[T]) -> Iter[T] {
    const ptr = &gen;
    return Iter[T](lambda[ptr]() -> optional[T] {
        return ptr->next();
    });
}
