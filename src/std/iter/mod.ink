// std.iter — Synchronous/asynchronous generators, re-exported std.core.Iter[T], and collection-backed LINQ extensions.

from std.core import Cell, Iter as _Iter, IterCursor as _IterCursor, MaybeUninit, Ordering, iterFrom as _iterFrom, iterFromMut as _iterFromMut, iterFromRef as _iterFromRef, iterRange as _iterRange, iterRangeStep as _iterRangeStep, iterSlice as _iterSlice;
from std.collections import List, Map, Set;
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

    comptime if (hasEq(T)) ${
        public func collectSet(self) -> Set[T] {
            return move(self).collect[Set[T]]();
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
                    const val: T = item.take();
                    if (seen.asPtr()->insert(val)) {
                        return optional[T](val);
                    }
                }
            });
        }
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
            const bucket = groups.getMut(key);
            if (bucket != nullptr) {
                bucket->push(item.take());
            } else {
                var list = List[T]();
                list.push(item.take());
                _ = groups.insert(move(key), move(list));
            }
        }
    }
}
