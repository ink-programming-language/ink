// std.iter — Synchronous/asynchronous generators and leak-free composable lazy Iter[T] pipelines.

from std.core import Cell, MaybeUninit, coreAssert;
from std.collections import List, Set;
from std.memory import Rc;
from std.task import Task;

#[abi("C"), linkImport("__ink_generator_sync_next")]
private func rtGeneratorSyncNext(frame: *u8, dispatch: *const u8, out: *u8) -> u8;

#[abi("C"), linkImport("__ink_generator_destroy")]
private func rtGeneratorDestroy(frame: *u8, dispatch: *const u8) -> void;

private comptime const GenYielded: u8 = 1;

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
        var slot = MaybeUninit[T].uninit();
        const status = rtGeneratorSyncNext(self.frame, self.dispatch, ptrCast[*u8](slot.asMutPtr()));
        if (status == GenYielded) {
            return optional[T](move(slot).assumeInit());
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
// Iter[T] — Composable lazy functional iterator pipeline (noncopyable, RC-backed)
// ============================================================================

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

template[U: type] where (isMovable(U) && !typeInfo(U).isComptimeOnly)
#[noncopyable, nonmovable]
private struct FlatMapState {
    #[mutable]
    public var current: optional[Iter[U]];

    public func __construct__(&self) -> void {
        self.current = optional[Iter[U]]();
    }
}

template[T: type] where (isMovable(T) && !typeInfo(T).isComptimeOnly)
#[noncopyable]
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
        return Self(lambda[cell = Cell[optional[T]](optional[T](move(value)))]() -> optional[T] {
            return cell.replace(optional[T]());
        });
    }

    comptime if (isCopyConstructible(T)) ${
        public static func fromSlice(s: slice[T]) -> Self {
            return Self(lambda[s, idx = Cell[usize](cast[usize](0))]() -> optional[T] {
                const cur = idx.get();
                if (cur >= s.len()) {
                    return optional[T]();
                }
                idx.set(cur + 1);
                return optional[T](s.getUnchecked(cur));
            });
        }

        public static func repeat(value: T, count: usize) -> Self {
            return Self(lambda[value = move(value), rem = Cell[usize](count)]() -> optional[T] {
                const cur = rem.get();
                if (cur == 0) {
                    return optional[T]();
                }
                rem.set(cur - 1);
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
        return Iter[U](lambda[owned = move(self), f = move(f)]() -> optional[U] {
            var item = owned.step.get().call();
            if (!item.hasValue()) {
                return optional[U]();
            }
            return optional[U](f(item.take()));
        });
    }

    public func filter(self, pred: func(&const T) -> bool) -> Iter[T] {
        return Iter[T](lambda[owned = move(self), pred = move(pred)]() -> optional[T] {
            while (true) {
                var item = owned.step.get().call();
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
        return Iter[U](lambda[owned = move(self), f = move(f)]() -> optional[U] {
            while (true) {
                var item = owned.step.get().call();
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
        return Iter[T](lambda[owned = move(self), rem = Cell[usize](n)]() -> optional[T] {
            const cur = rem.get();
            if (cur == 0) {
                return optional[T]();
            }
            rem.set(cur - 1);
            return owned.step.get().call();
        });
    }

    public func skip(self, n: usize) -> Iter[T] {
        return Iter[T](lambda[owned = move(self), toSkip = Cell[usize](n)]() -> optional[T] {
            var rem = toSkip.get();
            while (rem > 0) {
                rem -= 1;
                toSkip.set(rem);
                if (!owned.step.get().call().hasValue()) {
                    return optional[T]();
                }
            }
            return owned.step.get().call();
        });
    }

    public func takeWhile(self, pred: func(&const T) -> bool) -> Iter[T] {
        return Iter[T](lambda[owned = move(self), pred = move(pred), done = Cell[bool](false)]() -> optional[T] {
            if (done.get()) {
                return optional[T]();
            }
            var item = owned.step.get().call();
            if (!item.hasValue() || !pred(item.value())) {
                done.set(true);
                return optional[T]();
            }
            return item;
        });
    }

    public func skipWhile(self, pred: func(&const T) -> bool) -> Iter[T] {
        return Iter[T](lambda[owned = move(self), pred = move(pred), skipping = Cell[bool](true)]() -> optional[T] {
            while (true) {
                var item = owned.step.get().call();
                if (!item.hasValue()) {
                    return optional[T]();
                }
                if (!skipping.get() || !pred(item.value())) {
                    skipping.set(false);
                    return item;
                }
            }
        });
    }

    public func stepBy(self, step: usize) -> Iter[T] {
        coreAssert(step != 0);
        return Iter[T](lambda[owned = move(self), step, first = Cell[bool](true)]() -> optional[T] {
            if (first.get()) {
                first.set(false);
                return owned.step.get().call();
            }
            for (var i: usize = 1; i < step; i += 1) {
                if (!owned.step.get().call().hasValue()) {
                    return optional[T]();
                }
            }
            return owned.step.get().call();
        });
    }

    template[Idx: type = usize]
    public func enumerate(self) -> Iter[tuple[Idx, T]] {
        return Iter[tuple[Idx, T]](lambda[owned = move(self), idx = Cell[usize](cast[usize](0))]() -> optional[tuple[Idx, T]] {
            var item = owned.step.get().call();
            if (!item.hasValue()) {
                return optional[tuple[Idx, T]]();
            }
            const cur = idx.get();
            idx.set(cur + 1);
            return optional[tuple[Idx, T]]((cast[Idx](cur), item.take()));
        });
    }

    template[U: type] where (isMovable(U) && !typeInfo(U).isComptimeOnly)
    public func zip(self, other: Iter[U]) -> Iter[tuple[T, U]] {
        return Iter[tuple[T, U]](lambda[a = move(self), b = move(other)]() -> optional[tuple[T, U]] {
            var lhs = a.step.get().call();
            if (!lhs.hasValue()) {
                return optional[tuple[T, U]]();
            }
            var rhs = b.step.get().call();
            if (!rhs.hasValue()) {
                return optional[tuple[T, U]]();
            }
            return optional[tuple[T, U]]((lhs.take(), rhs.take()));
        });
    }

    public func chain(self, other: Iter[T]) -> Iter[T] {
        return Iter[T](lambda[a = move(self), b = move(other), onSecond = Cell[bool](false)]() -> optional[T] {
            if (!onSecond.get()) {
                var item = a.step.get().call();
                if (item.hasValue()) {
                    return item;
                }
                onSecond.set(true);
            }
            return b.step.get().call();
        });
    }

    public func inspect(self, f: func(&const T) -> void) -> Iter[T] {
        return Iter[T](lambda[owned = move(self), f = move(f)]() -> optional[T] {
            var item = owned.step.get().call();
            if (item.hasValue()) {
                f(item.value());
            }
            return item;
        });
    }

    template[U: type] where (isMovable(U) && !typeInfo(U).isComptimeOnly)
    public func flatMap(self, f: func(T) -> Iter[U]) -> Iter[U] {
        const inner = Rc[FlatMapState[U]].make();
        return Iter[U](lambda[owned = move(self), f = move(f), inner = move(inner)]() -> optional[U] {
            while (true) {
                if (inner.get().current.hasValue()) {
                    var nextVal = inner.get().current.asMutPtr()->next();
                    if (nextVal.hasValue()) {
                        return nextVal;
                    }
                    inner.get().current = optional[Iter[U]]();
                }
                var outerItem = owned.step.get().call();
                if (!outerItem.hasValue()) {
                    return optional[U]();
                }
                inner.get().current = optional[Iter[U]](f(outerItem.take()));
            }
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
            _ = result.insert(item.take());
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
                    _ = best.insert(item.take());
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
                    _ = best.insert(item.take());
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
    return Iter[i64](lambda[cur = Cell[i64](start), end]() -> optional[i64] {
        const v = cur.get();
        if (v >= end) {
            return optional[i64]();
        }
        cur.set(v + 1);
        return optional[i64](v);
    });
}

public func iterRangeStep(start: i64, end: i64, step: i64) -> Iter[i64] {
    coreAssert(step != 0);
    const initialDone = (step > 0 && start >= end) || (step < 0 && start <= end);
    return Iter[i64](lambda[state = Cell[tuple[i64, bool]]((start, initialDone)), end, step]() -> optional[i64] {
        const (cur, done) = state.get();
        if (done) {
            return optional[i64]();
        }
        const nextOpt = cur.checkedAdd(step);
        if (!nextOpt.hasValue()) {
            state.set((cur, true));
        } else {
            const next = nextOpt.value();
            const nextDone = (step > 0 && next >= end) || (step < 0 && next <= end);
            state.set((next, nextDone));
        }
        return optional[i64](cur);
    });
}

template[T: type] where (isMovable(T) && !typeInfo(T).isComptimeOnly)
public func iterGenerator(gen: Generator[T]) -> Iter[T] {
    return Iter[T](lambda[cell = Cell[Generator[T]](move(gen))]() -> optional[T] {
        return cell.asPtr()->next();
    });
}
