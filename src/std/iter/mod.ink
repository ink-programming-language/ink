// std.iter — Synchronous/asynchronous generators, AsyncIter[T], re-exported std.core.Iter[T], and collection-backed LINQ extensions.

from std.core import Cell, Iter as _Iter, IterCursor as _IterCursor, MaybeUninit, Ordering, iterFrom as _iterFrom, iterFromMut as _iterFromMut, iterFromRef as _iterFromRef, iterRange as _iterRange, iterRangeStep as _iterRangeStep, iterSlice as _iterSlice, trapContractAssertion;
from std.collections import BTreeSet, Deque, List, Map, Set;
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
// Re-exports of std.core lazy Iter[T] pipeline and factories
// ============================================================================

template[T: type]
public using Iter = _Iter[T];

template[T: type]
public using IterCursor = _IterCursor[T];

template[It: type, T: type] where (isMovable(It) && isMovable(T) && !typeInfo(It).isComptimeOnly && !typeInfo(T).isComptimeOnly)
public func iterFrom(it: It) -> Iter[T] {
    return _iterFrom[It, T](move(it));
}

template[It: type, T: type] where (isMovable(It) && !typeInfo(It).isComptimeOnly && !typeInfo(T).isComptimeOnly)
public func iterFromRef(it: It) -> Iter[*const T] {
    return _iterFromRef[It, T](move(it));
}

template[It: type, T: type] where (isMovable(It) && !typeInfo(It).isComptimeOnly && !typeInfo(T).isComptimeOnly)
public func iterFromMut(it: It) -> Iter[*T] {
    return _iterFromMut[It, T](move(it));
}

template[T: type] where (isCopyConstructible(T) && isMovable(T) && !typeInfo(T).isComptimeOnly)
public func iterSlice(s: slice[T]) -> Iter[T] {
    return _iterSlice[T](s);
}

public func iterRange(start: i64, end: i64) -> Iter[i64] {
    return _iterRange(start, end);
}

public func iterRangeStep(start: i64, end: i64, step: i64) -> Iter[i64] {
    return _iterRangeStep(start, end, step);
}

template[T: type] where (isMovable(T) && !typeInfo(T).isComptimeOnly)
public func iterGenerator(gen: Generator[T]) -> Iter[T] {
    return Iter[T](lambda[cell = Cell[Generator[T]](move(gen))]() -> optional[T] {
        return cell.asPtr()->next();
    });
}

template[T: type] where (isMovable(T) && !typeInfo(T).isComptimeOnly)
extend Generator[T] {
    public func intoIter(self) -> Iter[T] {
        return iterGenerator[T](move(self));
    }
}

// ============================================================================
// Collection-backed LINQ extensions on Iter[T]
// ============================================================================

template[T: type] where (isMovable(T) && !typeInfo(T).isComptimeOnly)
extend _Iter[T] {
    public func collectList(self) -> List[T] {
        return move(self).collect[List[T]]();
    }

    public func collectDeque(self) -> Deque[T] {
        return move(self).collect[Deque[T]]();
    }

    comptime if (hasEq(T)) ${
        public func collectSet(self) -> Set[T] {
            return move(self).collect[Set[T]]();
        }
    }

    comptime if (hasLt(T)) ${
        public func collectBTreeSet(self) -> BTreeSet[T] {
            return move(self).collect[BTreeSet[T]]();
        }

        public func sorted(self) -> Iter[T] {
            var list = move(self).collectList();
            list.stableSort();
            return move(list).intoIter();
        }

        public func sortedDesc(self) -> Iter[T] {
            var list = move(self).collectList();
            list.stableSortBy(lambda(a: &const T, b: &const T) -> Ordering {
                if (b < a) { return Ordering.Less; }
                if (a < b) { return Ordering.Greater; }
                return Ordering.Equal;
            });
            return move(list).intoIter();
        }
    }

    public func chunked(self, size: usize) -> Iter[List[T]] {
        if (size == 0) {
            trapContractAssertion();
        }
        return Iter[List[T]](lambda[src = Cell[Iter[T]](move(self)), size]() -> optional[List[T]] {
            var batch = List[T].withCapacity(size);
            for (var i: usize = 0; i < size; i += 1) {
                var item = src.asPtr()->next();
                if (!item.hasValue()) {
                    break;
                }
                batch.push(item.take());
            }
            if (batch.isEmpty()) {
                return optional[List[T]]();
            }
            return optional[List[T]](move(batch));
        });
    }

    public func partitionList(self, pred: func(&const T) -> bool) -> tuple[List[T], List[T]] {
        var trues = List[T]();
        var falses = List[T]();
        var it = move(self);
        while (true) {
            var item = it.next();
            if (!item.hasValue()) {
                return (move(trues), move(falses));
            }
            if (pred(item.value())) {
                trues.push(item.take());
            } else {
                falses.push(item.take());
            }
        }
    }

    comptime if (isCopyConstructible(T) && hasEq(T)) ${
        public func distinct(self) -> Iter[T] {
            return Iter[T](lambda[src = Cell[Iter[T]](move(self)), seen = Cell[Set[T]](Set[T]())]() -> optional[T] {
                while (true) {
                    var item = src.asPtr()->next();
                    if (!item.hasValue()) {
                        return optional[T]();
                    }
                    var val: T = item.take();
                    const keyCopy: T = val;
                    if (seen.asPtr()->insert(move(keyCopy))) {
                        return optional[T](move(val));
                    }
                }
            });
        }
    }

    template[K: type] where (isMovable(K) && hasEq(K) && !typeInfo(K).isComptimeOnly)
    public func distinctBy(self, keySelector: func(&const T) -> K) -> Iter[T] {
        return Iter[T](lambda[src = Cell[Iter[T]](move(self)), keySelector = move(keySelector), seen = Cell[Set[K]](Set[K]())]() -> optional[T] {
            while (true) {
                var item = src.asPtr()->next();
                if (!item.hasValue()) {
                    return optional[T]();
                }
                var key = keySelector(item.value());
                if (seen.asPtr()->insert(move(key))) {
                    return item;
                }
            }
        });
    }

    template[K: type] where (isMovable(K) && hasLt(K) && !typeInfo(K).isComptimeOnly)
    public func orderBy(self, keySelector: func(&const T) -> K) -> Iter[T] {
        var pairs = List[tuple[K, T]]();
        var it = move(self);
        while (true) {
            var item = it.next();
            if (!item.hasValue()) {
                break;
            }
            var key = keySelector(item.value());
            pairs.push((move(key), item.take()));
        }
        pairs.stableSortBy(lambda(a: &const tuple[K, T], b: &const tuple[K, T]) -> Ordering {
            if (a[0] < b[0]) {
                return Ordering.Less;
            }
            if (b[0] < a[0]) {
                return Ordering.Greater;
            }
            return Ordering.Equal;
        });
        return move(pairs).intoIter().map[T](lambda(p: tuple[K, T]) -> T {
            var (_, v) = move(p);
            return v;
        });
    }

    template[K: type] where (isMovable(K) && hasLt(K) && !typeInfo(K).isComptimeOnly)
    public func orderByDesc(self, keySelector: func(&const T) -> K) -> Iter[T] {
        var pairs = List[tuple[K, T]]();
        var it = move(self);
        while (true) {
            var item = it.next();
            if (!item.hasValue()) {
                break;
            }
            var key = keySelector(item.value());
            pairs.push((move(key), item.take()));
        }
        pairs.stableSortBy(lambda(a: &const tuple[K, T], b: &const tuple[K, T]) -> Ordering {
            if (b[0] < a[0]) {
                return Ordering.Less;
            }
            if (a[0] < b[0]) {
                return Ordering.Greater;
            }
            return Ordering.Equal;
        });
        return move(pairs).intoIter().map[T](lambda(p: tuple[K, T]) -> T {
            var (_, v) = move(p);
            return v;
        });
    }

    template[K: type] where (isMovable(K) && hasEq(K) && !typeInfo(K).isComptimeOnly)
    public func groupBy(self, keySelector: func(&const T) -> K) -> Map[K, List[T]] {
        var groups = Map[K, List[T]]();
        var it = move(self);
        while (true) {
            var item = it.next();
            if (!item.hasValue()) {
                return groups;
            }
            var key = keySelector(item.value());
            groups.getOrInsertWith(move(key), lambda() -> List[T] => List[T]()).push(item.take());
        }
    }
}

// ============================================================================
// AsyncIter[T] — Composable async iterator pipeline over AsyncGenerator[T] or async step closures
// ============================================================================

template[T: type] where (isMovable(T) && !typeInfo(T).isComptimeOnly)
private async func asyncIterNextGen(cell: *const Cell[AsyncGenerator[T]]) -> Task[optional[T]] {
    return await cell->asPtr()->next();
}

template[T: type, Acc: type] where (isMovable(T) && !typeInfo(T).isComptimeOnly && isMovable(Acc) && !typeInfo(Acc).isComptimeOnly)
private async func asyncIterFoldImpl(iter: AsyncIter[T], init: Acc, f: func(Acc, T) -> Acc) -> Task[Acc] {
    var owned = move(iter);
    var acc = move(init);
    while (true) {
        var item = await owned.next();
        if (!item.hasValue()) {
            return acc;
        }
        acc = f(move(acc), item.take());
    }
}

template[T: type] where (isMovable(T) && !typeInfo(T).isComptimeOnly)
#[noncopyable]
public struct AsyncIter {
    private var stepFn: func() -> Task[optional[T]];

    public func __construct__(&self, stepFn: func() -> Task[optional[T]]) -> void {
        self.stepFn = move(stepFn);
    }

    public static func fromFn(stepFn: func() -> Task[optional[T]]) -> Self {
        return Self(move(stepFn));
    }

    public static func fromGenerator(gen: AsyncGenerator[T]) -> Self {
        return Self(lambda[cell = Cell[AsyncGenerator[T]](move(gen))]() -> Task[optional[T]] {
            return asyncIterNextGen[T](&cell);
        });
    }

    public func next(&self) -> Task[optional[T]] {
        return (self.stepFn)();
    }

    public async func collectList(self) -> Task[List[T]] {
        var owned = move(self);
        var out = List[T]();
        while (true) {
            var item = await owned.next();
            if (!item.hasValue()) {
                return out;
            }
            out.push(item.take());
        }
    }

    public async func forEach(self, f: func(T) -> void) -> Task[void] {
        var owned = move(self);
        while (true) {
            var item = await owned.next();
            if (!item.hasValue()) {
                return;
            }
            f(item.take());
        }
    }

    public async func count(self) -> Task[usize] {
        var owned = move(self);
        var n: usize = 0;
        while (true) {
            var item = await owned.next();
            if (!item.hasValue()) {
                return n;
            }
            n += 1;
        }
    }
}

template[T: type] where (isMovable(T) && !typeInfo(T).isComptimeOnly)
extend AsyncIter[T] {
    template[Acc: type] where (isMovable(Acc) && !typeInfo(Acc).isComptimeOnly)
    public func fold(self, init: Acc, f: func(Acc, T) -> Acc) -> Task[Acc] {
        return asyncIterFoldImpl[T, Acc](move(self), move(init), move(f));
    }
}

template[T: type] where (isMovable(T) && !typeInfo(T).isComptimeOnly)
extend AsyncGenerator[T] {
    public func intoAsyncIter(self) -> AsyncIter[T] {
        return AsyncIter[T].fromGenerator(move(self));
    }
}
