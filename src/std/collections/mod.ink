// std.collections — List[T], Map[K, V], Set[T], Deque[T], BinaryHeap[T], BTreeMap[K, V], BTreeSet[T], BitSet.

from std.core import Ordering;
from std.hash import hashValue, isHashable;

template[T: type]
private func __ink_take_buffer_element(buf: mut_slice[T], index: usize) -> T {}

private func trapBoundsCheck() -> void {
    const empty = slice[u8].fromRawParts(nullptr, 0);
    _ = empty[0];
}

template[K: type]
private func keysEqual(stored: &const K, query: &const K) -> bool {
    comptime if (K == f32 || K == f64) ${
        if (stored != stored && query != query) {
            return true;
        }
        return stored == query;
    } else ${
        return stored == query;
    }
}

private func nextGrowCapacity(current: usize, required: usize) -> usize {
    var cap: usize = current;
    if (cap == 0) {
        cap = 4;
    }
    while (cap < required) {
        if (cap > (usize.MAX >> 1)) {
            return required;
        }
        cap = cap * 2;
    }
    return cap;
}

private comptime const BucketEmpty: usize = 0;
private comptime const BucketTombstone: usize = usize.MAX;

private func bucketCountForEntries(entryCap: usize) -> usize {
    if (entryCap == 0) {
        return 0;
    }
    var cap: usize = 8;
    while (cap - (cap >> 2) < entryCap) {
        if (cap > (usize.MAX >> 1)) {
            break;
        }
        cap = cap << 1;
    }
    return cap;
}

// Open-addressing bucket table mapping hashes to (entrySlotIndex + 1).
// Invariant: whenever buckets.len() > 0, at least one bucket is BucketEmpty.
#[noncopyable]
private struct HashIndex {
    private var buckets: mut_slice[usize];
    private var used: usize;

    public func __construct__(&self) -> void {
        self.buckets = allocBuffer[usize](0);
        self.used = 0;
    }

    public func __move_assign__(&self, other: &Self) -> void {
        self.takeFrom(other);
    }

    public func __deinit__(&self) -> void {
        if (self.buckets.len() > 0) {
            freeBuffer[usize](self.buckets);
            self.buckets = allocBuffer[usize](0);
        }
        self.used = 0;
    }

    public func bucketCount(&const self) -> usize {
        return self.buckets.len();
    }

    public func needsRehash(&const self) -> bool {
        const n = self.buckets.len();
        if (n == 0) {
            return true;
        }
        return self.used >= n - (n >> 2);
    }

    public func get(&const self, pos: usize) -> usize {
        return self.buckets[pos];
    }

    public func markTombstone(&self, pos: usize) -> void {
        self.buckets[pos] = BucketTombstone;
    }

    public func clear(&self) -> void {
        const n = self.buckets.len();
        for (var i: usize = 0; i < n; i += 1) {
            self.buckets[i] = BucketEmpty;
        }
        self.used = 0;
    }

    public func resetWithBucketCount(&self, bucketCount: usize) -> void {
        if (self.buckets.len() != bucketCount) {
            if (self.buckets.len() > 0) {
                freeBuffer[usize](self.buckets);
            }
            self.buckets = allocBuffer[usize](bucketCount);
        }
        const base = self.buckets.asMutPtr();
        for (var i: usize = 0; i < bucketCount; i += 1) {
            _ = new[base.add(cast[isize](i))] usize(BucketEmpty);
        }
        self.used = 0;
    }

    public func insertUnchecked(&self, hash: u64, slotIdx: usize) -> void {
        const mask = self.buckets.len() - 1;
        var pos = cast[usize](hash) & mask;
        var target: usize = pos;
        var foundTombstone = false;
        while (true) {
            const raw = self.buckets[pos];
            if (raw == BucketEmpty) {
                if (!foundTombstone) {
                    target = pos;
                    self.used += 1;
                }
                self.buckets[target] = slotIdx + 1;
                return;
            }
            if (raw == BucketTombstone && !foundTombstone) {
                target = pos;
                foundTombstone = true;
            }
            pos = (pos + 1) & mask;
        }
    }

    public func takeFrom(&self, other: &Self) -> void {
        if (addrOf(self) == addrOf(other)) {
            return;
        }
        if (self.buckets.len() > 0) {
            freeBuffer[usize](self.buckets);
        }
        self.buckets = other.buckets;
        self.used = other.used;
        other.buckets = allocBuffer[usize](0);
        other.used = 0;
    }
}

// One owner for the initialized prefix. Only [0, count) contains live values.
template[T: type] where (isMovable(T))
#[noncopyable]
private struct BufferPrefix {
    private var buf: mut_slice[T];
    private var count: usize;

    public func __construct__(&self) -> void {
        self.buf = allocBuffer[T](0);
        self.count = 0;
    }

    public func __move_assign__(&self, other: &Self) -> void {
        self.takeFrom(other);
    }

    public static func withCapacity(capacity: usize) -> Self {
        var out = Self();
        if (capacity > 0) {
            out.buf = allocBuffer[T](capacity);
        }
        return out;
    }

    public func len(&const self) -> usize {
        return self.count;
    }

    public func isEmpty(&const self) -> bool {
        return self.count == 0;
    }

    public func capacity(&const self) -> usize {
        return self.buf.len();
    }

    public func asSlice(&const self) -> slice[T] {
        if (self.count == 0) {
            return slice[T].fromRawParts(nullptr, 0);
        }
        return slice[T].fromRawParts(self.buf.asPtr(), self.count);
    }

    public func asMutSlice(&self) -> mut_slice[T] {
        if (self.count == 0) {
            return mut_slice[T].fromRawParts(nullptr, 0);
        }
        return mut_slice[T].fromRawParts(self.buf.asMutPtr(), self.count);
    }

    public func get(&const self, i: usize) -> &const T {
        const view: slice[T] = self.buf;
        return view.getUnchecked(i);
    }

    public func getMut(&self, i: usize) -> &T {
        return self.buf.getUnchecked(i);
    }

    public func takeFrom(&self, other: &Self) -> void {
        if (addrOf(self) == addrOf(other)) {
            return;
        }
        self.clear();
        freeBuffer[T](self.buf);
        self.buf = other.buf;
        self.count = other.count;
        other.buf = allocBuffer[T](0);
        other.count = 0;
    }

    public func reserve(&self, capacity: usize) -> void {
        if (capacity <= self.buf.len()) {
            return;
        }
        const newCap = nextGrowCapacity(self.buf.len(), capacity);
        const newBuf = allocBuffer[T](newCap);
        const dstBase = newBuf.asMutPtr();
        for (var i: usize = 0; i < self.count; i += 1) {
            var moved = __ink_take_buffer_element[T](self.buf, i);
            _ = new[dstBase.add(cast[isize](i))] T(move(moved));
        }
        freeBuffer[T](self.buf);
        self.buf = newBuf;
    }

    public func shrinkToFit(&self) -> void {
        if (self.buf.len() == self.count) {
            return;
        }
        if (self.count == 0) {
            freeBuffer[T](self.buf);
            self.buf = allocBuffer[T](0);
            return;
        }
        const newBuf = allocBuffer[T](self.count);
        const dstBase = newBuf.asMutPtr();
        for (var i: usize = 0; i < self.count; i += 1) {
            var moved = __ink_take_buffer_element[T](self.buf, i);
            _ = new[dstBase.add(cast[isize](i))] T(move(moved));
        }
        freeBuffer[T](self.buf);
        self.buf = newBuf;
    }

    public func clear(&self) -> void {
        comptime if (!isUnmanaged(T)) ${
            var i = self.count;
            while (i > 0) {
                i -= 1;
                var dropped = __ink_take_buffer_element[T](self.buf, i);
                _ = move(dropped);
            }
        }
        self.count = 0;
    }

    public func truncate(&self, newLen: usize) -> void {
        if (newLen >= self.count) {
            return;
        }
        comptime if (!isUnmanaged(T)) ${
            var i = self.count;
            while (i > newLen) {
                i -= 1;
                var dropped = __ink_take_buffer_element[T](self.buf, i);
                _ = move(dropped);
            }
        }
        self.count = newLen;
    }

    public func __deinit__(&self) -> void {
        self.clear();
        freeBuffer[T](self.buf);
        self.buf = allocBuffer[T](0);
    }

    public func push(&self, value: T) -> void {
        if (self.count == self.buf.len()) {
            self.reserve(self.count + 1);
        }
        const slot = self.buf.asMutPtr().add(cast[isize](self.count));
        _ = new[slot] T(move(value));
        self.count += 1;
    }

    public func insert(&self, i: usize, value: T) -> void {
        if (i > self.count) {
            trapBoundsCheck();
        }
        if (self.count == self.buf.len()) {
            self.reserve(self.count + 1);
        }
        const base = self.buf.asMutPtr();
        var k = self.count;
        while (k > i) {
            var moved = __ink_take_buffer_element[T](self.buf, k - 1);
            _ = new[base.add(cast[isize](k))] T(move(moved));
            k -= 1;
        }
        _ = new[base.add(cast[isize](i))] T(move(value));
        self.count += 1;
    }

    public func pop(&self) -> optional[T] {
        if (self.count == 0) {
            return optional[T]();
        }
        self.count -= 1;
        var out = __ink_take_buffer_element[T](self.buf, self.count);
        return optional[T](move(out));
    }

    public func remove(&self, i: usize) -> T {
        if (i >= self.count) {
            trapBoundsCheck();
        }
        var out = __ink_take_buffer_element[T](self.buf, i);
        const base = self.buf.asMutPtr();
        var k = i;
        while (k + 1 < self.count) {
            var moved = __ink_take_buffer_element[T](self.buf, k + 1);
            _ = new[base.add(cast[isize](k))] T(move(moved));
            k += 1;
        }
        self.count -= 1;
        return out;
    }

    public func swapRemove(&self, i: usize) -> T {
        if (i >= self.count) {
            trapBoundsCheck();
        }
        const last = self.count - 1;
        if (i == last) {
            self.count -= 1;
            return __ink_take_buffer_element[T](self.buf, last);
        }
        var out = __ink_take_buffer_element[T](self.buf, i);
        var tail = __ink_take_buffer_element[T](self.buf, last);
        const slot = self.buf.asMutPtr().add(cast[isize](i));
        _ = new[slot] T(move(tail));
        self.count -= 1;
        return out;
    }

    public func dropHole(&self, index: usize) -> void {
        var dropped = __ink_take_buffer_element[T](self.buf, index);
        _ = move(dropped);
    }

    public func moveIntoHole(&self, src: usize, dst: usize) -> void {
        var moved = __ink_take_buffer_element[T](self.buf, src);
        const slot = self.buf.asMutPtr().add(cast[isize](dst));
        _ = new[slot] T(move(moved));
    }

    public func setCount(&self, newCount: usize) -> void {
        self.count = newCount;
    }
}

// ============================================================================
// Internal quicksort / insertion sort helpers for List.sort & List.sortBy
// ============================================================================

template[T: type] where (isMovable(T) && hasLt(T))
private func listInsertionSort(s: mut_slice[T], lo: usize, hi: usize) -> void {
    var i = lo + 1;
    while (i < hi) {
        var j = i;
        while (j > lo && s.getUnchecked(j) < s.getUnchecked(j - 1)) {
            swap(s.getUnchecked(j), s.getUnchecked(j - 1));
            j -= 1;
        }
        i += 1;
    }
}

template[T: type] where (isMovable(T) && hasLt(T))
private func listSortRange(s: mut_slice[T], lo: usize, hi: usize) -> void {
    if (hi <= lo + 1) {
        return;
    }
    if (hi - lo <= 16) {
        listInsertionSort[T](s, lo, hi);
        return;
    }
    const mid = lo + (hi - lo) / 2;
    const last = hi - 1;
    if (s.getUnchecked(mid) < s.getUnchecked(lo)) { swap(s.getUnchecked(mid), s.getUnchecked(lo)); }
    if (s.getUnchecked(last) < s.getUnchecked(lo)) { swap(s.getUnchecked(last), s.getUnchecked(lo)); }
    if (s.getUnchecked(last) < s.getUnchecked(mid)) { swap(s.getUnchecked(last), s.getUnchecked(mid)); }
    swap(s.getUnchecked(mid), s.getUnchecked(last));
    var store = lo;
    for (var i = lo; i < last; i += 1) {
        if (s.getUnchecked(i) < s.getUnchecked(last)) {
            swap(s.getUnchecked(i), s.getUnchecked(store));
            store += 1;
        }
    }
    swap(s.getUnchecked(store), s.getUnchecked(last));
    listSortRange[T](s, lo, store);
    listSortRange[T](s, store + 1, hi);
}

template[T: type] where (isMovable(T) && !typeInfo(T).isComptimeOnly)
private func listSortByRange(s: mut_slice[T], lo: usize, hi: usize, cmp: func(&const T, &const T) -> Ordering) -> void {
    if (hi <= lo + 1) {
        return;
    }
    if (hi - lo <= 16) {
        var i = lo + 1;
        while (i < hi) {
            var j = i;
            while (j > lo && cmp(s.getUnchecked(j), s.getUnchecked(j - 1)) == Ordering.Less) {
                swap(s.getUnchecked(j), s.getUnchecked(j - 1));
                j -= 1;
            }
            i += 1;
        }
        return;
    }
    const mid = lo + (hi - lo) / 2;
    const last = hi - 1;
    swap(s.getUnchecked(mid), s.getUnchecked(last));
    var store = lo;
    for (var i = lo; i < last; i += 1) {
        if (cmp(s.getUnchecked(i), s.getUnchecked(last)) == Ordering.Less) {
            swap(s.getUnchecked(i), s.getUnchecked(store));
            store += 1;
        }
    }
    swap(s.getUnchecked(store), s.getUnchecked(last));
    listSortByRange[T](s, lo, store, cmp);
    listSortByRange[T](s, store + 1, hi, cmp);
}

// ============================================================================
// List[T]
// ============================================================================

template[T: type] where (isMovable(T))
#[noncopyable]
public struct List {
    private var storage: BufferPrefix[T];

    public func __construct__(&self) -> void {
        self.storage = BufferPrefix[T]();
    }

    public func __move_assign__(&self, other: &Self) -> void {
        self.storage.takeFrom(other.storage);
    }

    public func __deinit__(&self) -> void {
        self.clear();
    }

    public static func withCapacity(capacity: usize) -> Self {
        var out = Self();
        out.storage = BufferPrefix[T].withCapacity(capacity);
        return out;
    }

    comptime if (isCopyConstructible(T)) ${
        public static func fromSlice(src: slice[T]) -> Self {
            var out = Self.withCapacity(src.len());
            const n = src.len();
            for (var i: usize = 0; i < n; i += 1) {
                out.push(src.getUnchecked(i));
            }
            return out;
        }

        public static func repeat(value: &const T, count: usize) -> Self {
            var out = Self.withCapacity(count);
            for (var i: usize = 0; i < count; i += 1) {
                out.push(value);
            }
            return out;
        }

        public func extendFromSlice(&self, src: slice[T]) -> void {
            const n = src.len();
            if (n == 0) {
                return;
            }
            self.reserve(self.len() + n);
            for (var i: usize = 0; i < n; i += 1) {
                self.push(src.getUnchecked(i));
            }
        }

        public func resize(&self, newLen: usize, fill: &const T) -> void {
            if (newLen < self.len()) {
                self.truncate(newLen);
                return;
            }
            self.reserve(newLen);
            while (self.len() < newLen) {
                self.push(fill);
            }
        }

        public func clone(&const self) -> Self {
            return Self.fromSlice(self.asSlice());
        }
    }

    public func len(&const self) -> usize {
        return self.storage.len();
    }

    public func isEmpty(&const self) -> bool {
        return self.storage.isEmpty();
    }

    public func capacity(&const self) -> usize {
        return self.storage.capacity();
    }

    public func reserve(&self, capacity: usize) -> void {
        self.storage.reserve(capacity);
    }

    public func shrinkToFit(&self) -> void {
        self.storage.shrinkToFit();
    }

    public func clear(&self) -> void {
        self.storage.clear();
    }

    public func truncate(&self, newLen: usize) -> void {
        self.storage.truncate(newLen);
    }

    public func asSlice(&const self) -> slice[T] {
        return self.storage.asSlice();
    }

    public func asMutSlice(&self) -> mut_slice[T] {
        return self.storage.asMutSlice();
    }

    public func get(&const self, i: usize) -> *const T {
        if (i >= self.len()) {
            return nullptr;
        }
        return &self.storage.get(i);
    }

    public func getMut(&self, i: usize) -> *T {
        if (i >= self.len()) {
            return nullptr;
        }
        return &self.storage.getMut(i);
    }

    public func first(&const self) -> *const T {
        return self.get(0);
    }

    public func firstMut(&self) -> *T {
        return self.getMut(0);
    }

    public func last(&const self) -> *const T {
        if (self.isEmpty()) {
            return nullptr;
        }
        return self.get(self.len() - 1);
    }

    public func lastMut(&self) -> *T {
        if (self.isEmpty()) {
            return nullptr;
        }
        return self.getMut(self.len() - 1);
    }

    public func __getitem__(&const self, i: usize) -> &const T {
        const s = self.asSlice();
        return s[i];
    }

    public func __getitem__(&self, i: usize) -> &T {
        const s = self.asMutSlice();
        return s[i];
    }

    public func push(&self, value: T) -> void {
        self.storage.push(move(value));
    }

    public func insert(&self, i: usize, value: T) -> void {
        self.storage.insert(i, move(value));
    }

    public func pop(&self) -> optional[T] {
        return self.storage.pop();
    }

    public func remove(&self, i: usize) -> T {
        return self.storage.remove(i);
    }

    public func swapRemove(&self, i: usize) -> T {
        return self.storage.swapRemove(i);
    }

    public func append(&self, other: &Self) -> void {
        if (addrOf(self) == addrOf(other)) {
            return;
        }
        const n = other.len();
        if (n == 0) {
            return;
        }
        self.reserve(self.len() + n);
        for (var i: usize = 0; i < n; i += 1) {
            var item = other.storage.remove(0);
            self.push(move(item));
        }
    }

    public func swapAt(&self, a: usize, b: usize) -> void {
        if (a != b) {
            swap(self.storage.getMut(a), self.storage.getMut(b));
        }
    }

    public func reverse(&self) -> void {
        const n = self.len();
        if (n <= 1) {
            return;
        }
        var lo: usize = 0;
        var hi: usize = n - 1;
        while (lo < hi) {
            swap(self.storage.getMut(lo), self.storage.getMut(hi));
            lo += 1;
            hi -= 1;
        }
    }

    comptime if (hasLt(T)) ${
        public func sort(&self) -> void {
            const n = self.len();
            if (n > 1) {
                listSortRange[T](self.asMutSlice(), 0, n);
            }
        }
    }

    comptime if (hasEq(T)) ${
        public func dedup(&self) -> void {
            const n = self.len();
            if (n <= 1) {
                return;
            }
            var w: usize = 1;
            for (var r: usize = 1; r < n; r += 1) {
                if (self.storage.get(r) == self.storage.get(w - 1)) {
                    self.storage.dropHole(r);
                } else {
                    if (w != r) {
                        self.storage.moveIntoHole(r, w);
                    }
                    w += 1;
                }
            }
            self.storage.setCount(w);
        }

        public func __contains__(&const self, item: &const T) -> bool {
            return item in self.asSlice();
        }

        public func __eq__(&const self, other: &const Self) -> bool {
            return self.asSlice().equals(other.asSlice());
        }
    }

    comptime if (isCopyConstructible(T)) ${
        public func __iter__(&const self) -> std.core.SliceIterator[T] {
            return self.asSlice().__iter__();
        }
    }

    public func __iter_ref__(&const self) -> std.core.SliceRefIterator[T] {
        return self.asSlice().__iter_ref__();
    }

    public func __iter_mut__(&self) -> std.core.SliceMutIterator[T] {
        return self.asMutSlice().__iter_mut__();
    }

    public static func __list_builder__(capacity: usize) -> Self {
        return Self.withCapacity(capacity);
    }

    public func __list_push__(&self, value: T) -> void {
        self.push(move(value));
    }

    public func __list_finish__(&self) -> Self {
        var out = Self();
        out.storage.takeFrom(self.storage);
        return out;
    }
}

template[T: type] where (isMovable(T) && !typeInfo(T).isComptimeOnly)
extend List[T] {
    public func retain(&self, pred: func(&const T) -> bool) -> void {
        var kept = List[T].withCapacity(self.len());
        while (!self.isEmpty()) {
            var item = self.remove(0);
            if (pred(item)) {
                kept.push(move(item));
            }
        }
        swap(self, kept);
    }

    public func sortBy(&self, cmp: func(&const T, &const T) -> Ordering) -> void {
        const n = self.len();
        if (n > 1) {
            listSortByRange[T](self.asMutSlice(), 0, n, cmp);
        }
    }
}

// ============================================================================
// Map[K, V] & Iterators (keyed SipHash + cached hash + Hashable support)
// ============================================================================

// Field declaration order guarantees reverse-field drop destroys `val` before `key`.
template[K: type, V: type]
public struct MapEntry {
    public var key: K;
    var val: optional[V];
    var hash: u64;

    comptime if (isMovable(K) && isMovable(V)) ${
        public func __construct__(&self, key: K, value: V, hash: u64 = 0) -> void {
            self.key = move(key);
            self.val = optional[V](move(value));
            self.hash = hash;
        }
    }

    public func value(&const self) -> &const V {
        return self.val.value();
    }

    public func valueMut(&self) -> &V {
        return self.val.valueMut();
    }
}

template[K: type, V: type] where (isCopyConstructible(K) && isCopyConstructible(V))
public struct MapIterator {
    private var entries: slice[optional[MapEntry[K, V]]];
    private var index: usize;

    func __construct__(&self, entries: slice[optional[MapEntry[K, V]]]) -> void {
        self.entries = entries;
        self.index = 0;
    }

    public func __next__(&self) -> optional[tuple[K, V]] {
        while (self.index < self.entries.len()) {
            const i = self.index;
            self.index += 1;
            const entryPtr = self.entries.getUnchecked(i).asPtr();
            if (entryPtr != nullptr) {
                const keyPtr = &entryPtr->key;
                const valPtr = entryPtr->val.asPtr();
                return optional[tuple[K, V]]((*keyPtr, *valPtr));
            }
        }
        return optional[tuple[K, V]]();
    }
}

template[K: type, V: type]
public struct MapRefIterator {
    private var entries: slice[optional[MapEntry[K, V]]];
    private var index: usize;

    func __construct__(&self, entries: slice[optional[MapEntry[K, V]]]) -> void {
        self.entries = entries;
        self.index = 0;
    }

    public func __next__(&self) -> *const MapEntry[K, V] {
        while (self.index < self.entries.len()) {
            const i = self.index;
            self.index += 1;
            const entryPtr = self.entries.getUnchecked(i).asPtr();
            if (entryPtr != nullptr) {
                return entryPtr;
            }
        }
        return nullptr;
    }
}

template[K: type, V: type]
public struct MapMutIterator {
    private var entries: mut_slice[optional[MapEntry[K, V]]];
    private var index: usize;

    func __construct__(&self, entries: mut_slice[optional[MapEntry[K, V]]]) -> void {
        self.entries = entries;
        self.index = 0;
    }

    public func __next__(&self) -> *MapEntry[K, V] {
        while (self.index < self.entries.len()) {
            const i = self.index;
            self.index += 1;
            const entryPtr = self.entries.getUnchecked(i).asMutPtr();
            if (entryPtr != nullptr) {
                return entryPtr;
            }
        }
        return nullptr;
    }
}

template[K: type, V: type] where (isMovable(K) && isMovable(V) && hasEq(K))
#[noncopyable]
public struct Map {
    private var entries: BufferPrefix[optional[MapEntry[K, V]]];
    comptime if (isHashable[K]()) ${
        private var index: HashIndex;
    }
    private var liveCount: usize;

    public func __construct__(&self) -> void {
        self.entries = BufferPrefix[optional[MapEntry[K, V]]]();
        comptime if (isHashable[K]()) ${
            self.index = HashIndex();
        }
        self.liveCount = 0;
    }

    public func __move_assign__(&self, other: &Self) -> void {
        if (addrOf(self) == addrOf(other)) {
            return;
        }
        self.entries.takeFrom(other.entries);
        comptime if (isHashable[K]()) ${
            self.index.takeFrom(other.index);
        }
        self.liveCount = other.liveCount;
        other.liveCount = 0;
    }

    public static func withCapacity(capacity: usize) -> Self {
        var m = Self();
        if (capacity > 0) {
            m.entries = BufferPrefix[optional[MapEntry[K, V]]].withCapacity(capacity);
            comptime if (isHashable[K]()) ${
                m.index.resetWithBucketCount(bucketCountForEntries(capacity));
            }
        }
        return m;
    }

    public func len(&const self) -> usize {
        return self.liveCount;
    }

    public func isEmpty(&const self) -> bool {
        return self.liveCount == 0;
    }

    public func capacity(&const self) -> usize {
        return self.entries.capacity();
    }

    private func compactEntries(&self) -> void {
        const n = self.entries.len();
        var w: usize = 0;
        for (var r: usize = 0; r < n; r += 1) {
            if (self.entries.get(r).hasValue()) {
                if (w != r) {
                    self.entries.moveIntoHole(r, w);
                }
                w += 1;
            } else {
                self.entries.dropHole(r);
            }
        }
        self.entries.setCount(w);
    }

    comptime if (isHashable[K]()) ${
        private func rebuildIndex(&self, bucketCount: usize) -> void {
            self.index.resetWithBucketCount(bucketCount);
            const n = self.entries.len();
            for (var i: usize = 0; i < n; i += 1) {
                const entryPtr = self.entries.get(i).asPtr();
                if (entryPtr != nullptr) {
                    self.index.insertUnchecked(entryPtr->hash, i);
                }
            }
        }

        private func findBucketAndSlot(&const self, key: &const K, h: u64) -> optional[tuple[usize, usize]] {
            const bucketCount = self.index.bucketCount();
            if (self.liveCount == 0 || bucketCount == 0) {
                return optional[tuple[usize, usize]]();
            }
            const mask = bucketCount - 1;
            var pos = cast[usize](h) & mask;
            while (true) {
                const raw = self.index.get(pos);
                if (raw == BucketEmpty) {
                    return optional[tuple[usize, usize]]();
                }
                if (raw != BucketTombstone) {
                    const slotIdx = raw - 1;
                    const entryPtr = self.entries.get(slotIdx).asPtr();
                    if (entryPtr->hash == h && keysEqual[K](entryPtr->key, key)) {
                        return optional[tuple[usize, usize]]((pos, slotIdx));
                    }
                }
                pos = (pos + 1) & mask;
            }
        }
    }

    private func findSlot(&const self, key: &const K) -> optional[usize] {
        comptime if (isHashable[K]()) ${
            const h = hashValue[K](key);
            const hit = self.findBucketAndSlot(key, h);
            if (!hit.hasValue()) {
                return optional[usize]();
            }
            const (_, slotIdx) = hit.value();
            return optional[usize](slotIdx);
        } else ${
            const n = self.entries.len();
            for (var i: usize = 0; i < n; i += 1) {
                const entryPtr = self.entries.get(i).asPtr();
                if (entryPtr != nullptr && keysEqual[K](entryPtr->key, key)) {
                    return optional[usize](i);
                }
            }
            return optional[usize]();
        }
    }

    public func reserve(&self, capacity: usize) -> void {
        if (capacity <= self.entries.capacity()) {
            return;
        }
        if (self.liveCount < self.entries.len()) {
            self.compactEntries();
            self.entries.reserve(capacity);
            comptime if (isHashable[K]()) ${
                const needed = bucketCountForEntries(self.entries.capacity());
                var target = self.index.bucketCount();
                if (needed > target) {
                    target = needed;
                }
                self.rebuildIndex(target);
            }
            return;
        }
        self.entries.reserve(capacity);
        comptime if (isHashable[K]()) ${
            const needed = bucketCountForEntries(self.entries.capacity());
            if (needed > self.index.bucketCount()) {
                self.rebuildIndex(needed);
            }
        }
    }

    public func shrinkToFit(&self) -> void {
        self.compactEntries();
        self.entries.shrinkToFit();
        comptime if (isHashable[K]()) ${
            self.rebuildIndex(bucketCountForEntries(self.entries.capacity()));
        }
    }

    public func clear(&self) -> void {
        self.entries.clear();
        self.liveCount = 0;
        comptime if (isHashable[K]()) ${
            self.index.clear();
        }
    }

    public func __deinit__(&self) -> void {
        self.clear();
    }

    public func get(&const self, key: &const K) -> *const V {
        const idx = self.findSlot(key);
        if (!idx.hasValue()) {
            return nullptr;
        }
        return self.entries.get(idx.value()).asPtr()->val.asPtr();
    }

    public func getMut(&self, key: &const K) -> *V {
        const idx = self.findSlot(key);
        if (!idx.hasValue()) {
            return nullptr;
        }
        return self.entries.getMut(idx.value()).asMutPtr()->val.asMutPtr();
    }

    private func prepareInsert(&self) -> void {
        if (self.entries.len() == self.entries.capacity()) {
            if (self.liveCount < self.entries.len()) {
                self.compactEntries();
                comptime if (isHashable[K]()) ${
                    const needed = bucketCountForEntries(self.entries.capacity());
                    var target = self.index.bucketCount();
                    if (needed > target) {
                        target = needed;
                    }
                    self.rebuildIndex(target);
                }
                return;
            }
            self.entries.reserve(self.entries.len() + 1);
        }
        comptime if (isHashable[K]()) ${
            const needed = bucketCountForEntries(self.entries.capacity());
            if (self.index.needsRehash() || needed > self.index.bucketCount()) {
                var target = self.index.bucketCount();
                if (needed > target) {
                    target = needed;
                }
                self.rebuildIndex(target);
            }
        }
    }

    public func insert(&self, key: K, value: V) -> optional[V] {
        comptime if (isHashable[K]()) ${
            const h = hashValue[K](key);
            const hit = self.findBucketAndSlot(key, h);
            if (hit.hasValue()) {
                const (_, slotIdx) = hit.value();
                const valSlot = addrOf(self.entries.getMut(slotIdx).asMutPtr()->val);
                var old = valSlot->take();
                valSlot->__deinit__();
                _ = new[valSlot] optional[V](move(value));
                return optional[V](move(old));
            }
            self.prepareInsert();
            const slotIdx = self.entries.len();
            self.entries.push(optional[MapEntry[K, V]](MapEntry[K, V](move(key), move(value), h)));
            self.index.insertUnchecked(h, slotIdx);
            self.liveCount += 1;
            return optional[V]();
        } else ${
            const idx = self.findSlot(key);
            if (idx.hasValue()) {
                const valSlot = addrOf(self.entries.getMut(idx.value()).asMutPtr()->val);
                var old = valSlot->take();
                valSlot->__deinit__();
                _ = new[valSlot] optional[V](move(value));
                return optional[V](move(old));
            }
            self.prepareInsert();
            self.entries.push(optional[MapEntry[K, V]](MapEntry[K, V](move(key), move(value), 0)));
            self.liveCount += 1;
            return optional[V]();
        }
    }

    public func getOrInsert(&self, key: K, defaultValue: V) -> &V {
        const existing = self.findSlot(key);
        if (existing.hasValue()) {
            return self.entries.getMut(existing.value()).asMutPtr()->val.valueMut();
        }
        self.prepareInsert();
        const slotIdx = self.entries.len();
        comptime if (isHashable[K]()) ${
            const h = hashValue[K](key);
            self.entries.push(optional[MapEntry[K, V]](MapEntry[K, V](move(key), move(defaultValue), h)));
            self.index.insertUnchecked(h, slotIdx);
        } else ${
            self.entries.push(optional[MapEntry[K, V]](MapEntry[K, V](move(key), move(defaultValue), 0)));
        }
        self.liveCount += 1;
        return self.entries.getMut(slotIdx).asMutPtr()->val.valueMut();
    }

    public func remove(&self, key: &const K) -> optional[V] {
        comptime if (isHashable[K]()) ${
            const h = hashValue[K](key);
            const hit = self.findBucketAndSlot(key, h);
            if (!hit.hasValue()) {
                return optional[V]();
            }
            const (bucketPos, slotIdx) = hit.value();
            self.index.markTombstone(bucketPos);
            var entry = self.entries.getMut(slotIdx).take();
            var oldVal = entry.val.take();
            self.liveCount -= 1;
            if (self.liveCount == 0) {
                self.entries.clear();
                self.index.clear();
            }
            return optional[V](move(oldVal));
        } else ${
            const idx = self.findSlot(key);
            if (!idx.hasValue()) {
                return optional[V]();
            }
            var entry = self.entries.getMut(idx.value()).take();
            var oldVal = entry.val.take();
            self.liveCount -= 1;
            if (self.liveCount == 0) {
                self.entries.clear();
            }
            return optional[V](move(oldVal));
        }
    }

    public func __contains__(&const self, key: &const K) -> bool {
        return self.findSlot(key).hasValue();
    }

    comptime if (hasEq(V)) ${
        public func containsValue(&const self, value: &const V) -> bool {
            const n = self.entries.len();
            for (var i: usize = 0; i < n; i += 1) {
                const entryPtr = self.entries.get(i).asPtr();
                if (entryPtr != nullptr && entryPtr->val.value() == value) {
                    return true;
                }
            }
            return false;
        }

        public func __eq__(&const self, other: &const Self) -> bool {
            if (self.liveCount != other.liveCount) {
                return false;
            }
            const n = self.entries.len();
            for (var i: usize = 0; i < n; i += 1) {
                const entryPtr = self.entries.get(i).asPtr();
                if (entryPtr != nullptr) {
                    const otherVal = other.get(entryPtr->key);
                    if (otherVal == nullptr || !(*otherVal == entryPtr->val.value())) {
                        return false;
                    }
                }
            }
            return true;
        }
    }

    comptime if (isCopyConstructible(K)) ${
        public func keys(&const self) -> List[K] {
            var out = List[K].withCapacity(self.liveCount);
            const n = self.entries.len();
            for (var i: usize = 0; i < n; i += 1) {
                const entryPtr = self.entries.get(i).asPtr();
                if (entryPtr != nullptr) {
                    out.push(entryPtr->key);
                }
            }
            return out;
        }
    }

    comptime if (isCopyConstructible(V)) ${
        public func values(&const self) -> List[V] {
            var out = List[V].withCapacity(self.liveCount);
            const n = self.entries.len();
            for (var i: usize = 0; i < n; i += 1) {
                const entryPtr = self.entries.get(i).asPtr();
                if (entryPtr != nullptr) {
                    out.push(entryPtr->val.value());
                }
            }
            return out;
        }
    }

    comptime if (isCopyConstructible(K) && isCopyConstructible(V)) ${
        public func clone(&const self) -> Self {
            var out = Self.withCapacity(self.liveCount);
            const n = self.entries.len();
            for (var i: usize = 0; i < n; i += 1) {
                const entryPtr = self.entries.get(i).asPtr();
                if (entryPtr != nullptr) {
                    _ = out.insert(entryPtr->key, entryPtr->val.value());
                }
            }
            return out;
        }

        public func __iter__(&const self) -> MapIterator[K, V] {
            return MapIterator[K, V](self.entries.asSlice());
        }
    }

    public func __iter_ref__(&const self) -> MapRefIterator[K, V] {
        return MapRefIterator[K, V](self.entries.asSlice());
    }

    public func __iter_mut__(&self) -> MapMutIterator[K, V] {
        return MapMutIterator[K, V](self.entries.asMutSlice());
    }

    public static func __map_builder__(capacity: usize) -> Self {
        return Self.withCapacity(capacity);
    }

    public func __map_insert__(&self, key: K, value: V) -> void {
        _ = self.insert(move(key), move(value));
    }

    public func __map_finish__(&self) -> Self {
        var out = Self();
        out.entries.takeFrom(self.entries);
        comptime if (isHashable[K]()) ${
            out.index.takeFrom(self.index);
        }
        out.liveCount = self.liveCount;
        self.liveCount = 0;
        return out;
    }
}

template[K: type, V: type] where (isMovable(K) && isMovable(V) && hasEq(K) && !typeInfo(K).isComptimeOnly && !typeInfo(V).isComptimeOnly)
extend Map[K, V] {
    public func getOrInsertWith(&self, key: K, makeDefault: func() -> V) -> &V {
        const ptr = self.getMut(key);
        if (ptr != nullptr) {
            return *ptr;
        }
        return self.getOrInsert(move(key), makeDefault());
    }

    comptime if (isCopyConstructible(K)) ${
        public func retain(&self, pred: func(&const K, &const V) -> bool) -> void {
            var toDrop = List[K]();
            for (&const entry in self) {
                if (!pred(entry.key, entry.value())) {
                    toDrop.push(entry.key);
                }
            }
            for (var i: usize = 0; i < toDrop.len(); i += 1) {
                _ = self.remove(toDrop[i]);
            }
        }
    }
}

// ============================================================================
// Set[T] & Iterators (keyed SipHash + cached hash + set algebra)
// ============================================================================

template[T: type]
private struct SetEntry {
    public var item: T;
    public var hash: u64;

    comptime if (isMovable(T)) ${
        public func __construct__(&self, item: T, hash: u64 = 0) -> void {
            self.item = move(item);
            self.hash = hash;
        }
    }
}

template[T: type] where (isCopyConstructible(T))
public struct SetIterator {
    private var entries: slice[optional[SetEntry[T]]];
    private var index: usize;

    func __construct__(&self, entries: slice[optional[SetEntry[T]]]) -> void {
        self.entries = entries;
        self.index = 0;
    }

    public func __next__(&self) -> optional[T] {
        while (self.index < self.entries.len()) {
            const i = self.index;
            self.index += 1;
            const entryPtr = self.entries.getUnchecked(i).asPtr();
            if (entryPtr != nullptr) {
                return optional[T](entryPtr->item);
            }
        }
        return optional[T]();
    }
}

template[T: type]
public struct SetRefIterator {
    private var entries: slice[optional[SetEntry[T]]];
    private var index: usize;

    func __construct__(&self, entries: slice[optional[SetEntry[T]]]) -> void {
        self.entries = entries;
        self.index = 0;
    }

    public func __next__(&self) -> *const T {
        while (self.index < self.entries.len()) {
            const i = self.index;
            self.index += 1;
            const entryPtr = self.entries.getUnchecked(i).asPtr();
            if (entryPtr != nullptr) {
                return &entryPtr->item;
            }
        }
        return nullptr;
    }
}

template[T: type] where (isMovable(T) && hasEq(T))
#[noncopyable]
public struct Set {
    private var entries: BufferPrefix[optional[SetEntry[T]]];
    comptime if (isHashable[T]()) ${
        private var index: HashIndex;
    }
    private var liveCount: usize;

    public func __construct__(&self) -> void {
        self.entries = BufferPrefix[optional[SetEntry[T]]]();
        comptime if (isHashable[T]()) ${
            self.index = HashIndex();
        }
        self.liveCount = 0;
    }

    public func __move_assign__(&self, other: &Self) -> void {
        if (addrOf(self) == addrOf(other)) {
            return;
        }
        self.entries.takeFrom(other.entries);
        comptime if (isHashable[T]()) ${
            self.index.takeFrom(other.index);
        }
        self.liveCount = other.liveCount;
        other.liveCount = 0;
    }

    public static func withCapacity(capacity: usize) -> Self {
        var out = Self();
        if (capacity > 0) {
            out.entries = BufferPrefix[optional[SetEntry[T]]].withCapacity(capacity);
            comptime if (isHashable[T]()) ${
                out.index.resetWithBucketCount(bucketCountForEntries(capacity));
            }
        }
        return out;
    }

    public func len(&const self) -> usize {
        return self.liveCount;
    }

    public func isEmpty(&const self) -> bool {
        return self.liveCount == 0;
    }

    public func capacity(&const self) -> usize {
        return self.entries.capacity();
    }

    private func compactEntries(&self) -> void {
        const n = self.entries.len();
        var w: usize = 0;
        for (var r: usize = 0; r < n; r += 1) {
            if (self.entries.get(r).hasValue()) {
                if (w != r) {
                    self.entries.moveIntoHole(r, w);
                }
                w += 1;
            } else {
                self.entries.dropHole(r);
            }
        }
        self.entries.setCount(w);
    }

    comptime if (isHashable[T]()) ${
        private func rebuildIndex(&self, bucketCount: usize) -> void {
            self.index.resetWithBucketCount(bucketCount);
            const n = self.entries.len();
            for (var i: usize = 0; i < n; i += 1) {
                const entryPtr = self.entries.get(i).asPtr();
                if (entryPtr != nullptr) {
                    self.index.insertUnchecked(entryPtr->hash, i);
                }
            }
        }

        private func findBucketAndSlot(&const self, item: &const T, h: u64) -> optional[tuple[usize, usize]] {
            const bucketCount = self.index.bucketCount();
            if (self.liveCount == 0 || bucketCount == 0) {
                return optional[tuple[usize, usize]]();
            }
            const mask = bucketCount - 1;
            var pos = cast[usize](h) & mask;
            while (true) {
                const raw = self.index.get(pos);
                if (raw == BucketEmpty) {
                    return optional[tuple[usize, usize]]();
                }
                if (raw != BucketTombstone) {
                    const slotIdx = raw - 1;
                    const entryPtr = self.entries.get(slotIdx).asPtr();
                    if (entryPtr->hash == h && keysEqual[T](entryPtr->item, item)) {
                        return optional[tuple[usize, usize]]((pos, slotIdx));
                    }
                }
                pos = (pos + 1) & mask;
            }
        }
    }

    private func findSlot(&const self, item: &const T) -> optional[usize] {
        comptime if (isHashable[T]()) ${
            const h = hashValue[T](item);
            const hit = self.findBucketAndSlot(item, h);
            if (!hit.hasValue()) {
                return optional[usize]();
            }
            const (_, slotIdx) = hit.value();
            return optional[usize](slotIdx);
        } else ${
            const n = self.entries.len();
            for (var i: usize = 0; i < n; i += 1) {
                const entryPtr = self.entries.get(i).asPtr();
                if (entryPtr != nullptr && keysEqual[T](entryPtr->item, item)) {
                    return optional[usize](i);
                }
            }
            return optional[usize]();
        }
    }

    public func reserve(&self, capacity: usize) -> void {
        if (capacity <= self.entries.capacity()) {
            return;
        }
        if (self.liveCount < self.entries.len()) {
            self.compactEntries();
            self.entries.reserve(capacity);
            comptime if (isHashable[T]()) ${
                const needed = bucketCountForEntries(self.entries.capacity());
                var target = self.index.bucketCount();
                if (needed > target) {
                    target = needed;
                }
                self.rebuildIndex(target);
            }
            return;
        }
        self.entries.reserve(capacity);
        comptime if (isHashable[T]()) ${
            const needed = bucketCountForEntries(self.entries.capacity());
            if (needed > self.index.bucketCount()) {
                self.rebuildIndex(needed);
            }
        }
    }

    public func shrinkToFit(&self) -> void {
        self.compactEntries();
        self.entries.shrinkToFit();
        comptime if (isHashable[T]()) ${
            self.rebuildIndex(bucketCountForEntries(self.entries.capacity()));
        }
    }

    public func clear(&self) -> void {
        self.entries.clear();
        self.liveCount = 0;
        comptime if (isHashable[T]()) ${
            self.index.clear();
        }
    }

    public func __deinit__(&self) -> void {
        self.clear();
    }

    private func prepareInsert(&self) -> void {
        if (self.entries.len() == self.entries.capacity()) {
            if (self.liveCount < self.entries.len()) {
                self.compactEntries();
                comptime if (isHashable[T]()) ${
                    const needed = bucketCountForEntries(self.entries.capacity());
                    var target = self.index.bucketCount();
                    if (needed > target) {
                        target = needed;
                    }
                    self.rebuildIndex(target);
                }
                return;
            }
            self.entries.reserve(self.entries.len() + 1);
        }
        comptime if (isHashable[T]()) ${
            const needed = bucketCountForEntries(self.entries.capacity());
            if (self.index.needsRehash() || needed > self.index.bucketCount()) {
                var target = self.index.bucketCount();
                if (needed > target) {
                    target = needed;
                }
                self.rebuildIndex(target);
            }
        }
    }

    public func insert(&self, item: T) -> bool {
        comptime if (isHashable[T]()) ${
            const h = hashValue[T](item);
            if (self.findBucketAndSlot(item, h).hasValue()) {
                return false;
            }
            self.prepareInsert();
            const slotIdx = self.entries.len();
            self.entries.push(optional[SetEntry[T]](SetEntry[T](move(item), h)));
            self.index.insertUnchecked(h, slotIdx);
            self.liveCount += 1;
            return true;
        } else ${
            if (self.findSlot(item).hasValue()) {
                return false;
            }
            self.prepareInsert();
            self.entries.push(optional[SetEntry[T]](SetEntry[T](move(item), 0)));
            self.liveCount += 1;
            return true;
        }
    }

    public func remove(&self, item: &const T) -> bool {
        comptime if (isHashable[T]()) ${
            const h = hashValue[T](item);
            const hit = self.findBucketAndSlot(item, h);
            if (!hit.hasValue()) {
                return false;
            }
            const (bucketPos, slotIdx) = hit.value();
            self.index.markTombstone(bucketPos);
            self.entries.getMut(slotIdx).reset();
            self.liveCount -= 1;
            if (self.liveCount == 0) {
                self.entries.clear();
                self.index.clear();
            }
            return true;
        } else ${
            const idx = self.findSlot(item);
            if (!idx.hasValue()) {
                return false;
            }
            self.entries.getMut(idx.value()).reset();
            self.liveCount -= 1;
            if (self.liveCount == 0) {
                self.entries.clear();
            }
            return true;
        }
    }

    public func __contains__(&const self, item: &const T) -> bool {
        return self.findSlot(item).hasValue();
    }

    public func contains(&const self, item: &const T) -> bool {
        return self.findSlot(item).hasValue();
    }

    public func isSubsetOf(&const self, other: &const Self) -> bool {
        if (self.liveCount > other.liveCount) {
            return false;
        }
        const n = self.entries.len();
        for (var i: usize = 0; i < n; i += 1) {
            const entryPtr = self.entries.get(i).asPtr();
            if (entryPtr != nullptr && !(entryPtr->item in other)) {
                return false;
            }
        }
        return true;
    }

    public func isSupersetOf(&const self, other: &const Self) -> bool {
        return other.isSubsetOf(self);
    }

    public func isDisjoint(&const self, other: &const Self) -> bool {
        const n = self.entries.len();
        for (var i: usize = 0; i < n; i += 1) {
            const entryPtr = self.entries.get(i).asPtr();
            if (entryPtr != nullptr && (entryPtr->item in other)) {
                return false;
            }
        }
        return true;
    }

    public func __eq__(&const self, other: &const Self) -> bool {
        return self.liveCount == other.liveCount && self.isSubsetOf(other);
    }

    comptime if (isCopyConstructible(T)) ${
        public func clone(&const self) -> Self {
            var out = Self.withCapacity(self.liveCount);
            const n = self.entries.len();
            for (var i: usize = 0; i < n; i += 1) {
                const entryPtr = self.entries.get(i).asPtr();
                if (entryPtr != nullptr) {
                    _ = out.insert(entryPtr->item);
                }
            }
            return out;
        }

        public func unionWith(&const self, other: &const Self) -> Self {
            var out = Self.withCapacity(self.liveCount + other.liveCount);
            for (var i: usize = 0; i < self.entries.len(); i += 1) {
                const p = self.entries.get(i).asPtr();
                if (p != nullptr) { _ = out.insert(p->item); }
            }
            for (var i: usize = 0; i < other.entries.len(); i += 1) {
                const p = other.entries.get(i).asPtr();
                if (p != nullptr) { _ = out.insert(p->item); }
            }
            return out;
        }

        public func intersectionWith(&const self, other: &const Self) -> Self {
            var out = Self();
            for (var i: usize = 0; i < self.entries.len(); i += 1) {
                const p = self.entries.get(i).asPtr();
                if (p != nullptr && (p->item in other)) {
                    _ = out.insert(p->item);
                }
            }
            return out;
        }

        public func differenceWith(&const self, other: &const Self) -> Self {
            var out = Self();
            for (var i: usize = 0; i < self.entries.len(); i += 1) {
                const p = self.entries.get(i).asPtr();
                if (p != nullptr && !(p->item in other)) {
                    _ = out.insert(p->item);
                }
            }
            return out;
        }

        public func symmetricDifferenceWith(&const self, other: &const Self) -> Self {
            var out = Self();
            for (var i: usize = 0; i < self.entries.len(); i += 1) {
                const p = self.entries.get(i).asPtr();
                if (p != nullptr && !(p->item in other)) {
                    _ = out.insert(p->item);
                }
            }
            for (var i: usize = 0; i < other.entries.len(); i += 1) {
                const p = other.entries.get(i).asPtr();
                if (p != nullptr && !(p->item in self)) {
                    _ = out.insert(p->item);
                }
            }
            return out;
        }

        public func __iter__(&const self) -> SetIterator[T] {
            return SetIterator[T](self.entries.asSlice());
        }
    }

    public func __iter_ref__(&const self) -> SetRefIterator[T] {
        return SetRefIterator[T](self.entries.asSlice());
    }

    public static func __list_builder__(capacity: usize) -> Self {
        return Self.withCapacity(capacity);
    }

    public func __list_push__(&self, value: T) -> void {
        _ = self.insert(move(value));
    }

    public func __list_finish__(&self) -> Self {
        var out = Self();
        out.entries.takeFrom(self.entries);
        comptime if (isHashable[T]()) ${
            out.index.takeFrom(self.index);
        }
        out.liveCount = self.liveCount;
        self.liveCount = 0;
        return out;
    }
}

template[T: type] where (isMovable(T) && hasEq(T) && isCopyConstructible(T) && !typeInfo(T).isComptimeOnly)
extend Set[T] {
    public func retain(&self, pred: func(&const T) -> bool) -> void {
        var toDrop = List[T]();
        for (&const item in self) {
            if (!pred(item)) {
                toDrop.push(item);
            }
        }
        for (var i: usize = 0; i < toDrop.len(); i += 1) {
            _ = self.remove(toDrop[i]);
        }
    }
}

// ============================================================================
// Deque[T] — Growable double-ended ring buffer queue
// ============================================================================

template[T: type] where (isMovable(T))
#[noncopyable]
public struct Deque {
    private var buf: mut_slice[T];
    private var head: usize;
    private var count: usize;

    public func __construct__(&self) -> void {
        self.buf = allocBuffer[T](0);
        self.head = 0;
        self.count = 0;
    }

    public static func withCapacity(capacity: usize) -> Self {
        var out = Self();
        if (capacity > 0) {
            out.buf = allocBuffer[T](capacity);
        }
        return out;
    }

    public func __move_assign__(&self, other: &Self) -> void {
        if (addrOf(self) == addrOf(other)) {
            return;
        }
        self.clear();
        freeBuffer[T](self.buf);
        self.buf = other.buf;
        self.head = other.head;
        self.count = other.count;
        other.buf = allocBuffer[T](0);
        other.head = 0;
        other.count = 0;
    }

    private func physIndex(&const self, logicalIdx: usize) -> usize {
        const cap = self.buf.len();
        const sum = self.head + logicalIdx;
        return if (sum >= cap) (sum - cap) else sum;
    }

    public func len(&const self) -> usize {
        return self.count;
    }

    public func isEmpty(&const self) -> bool {
        return self.count == 0;
    }

    public func capacity(&const self) -> usize {
        return self.buf.len();
    }

    public func reserve(&self, capacity: usize) -> void {
        if (capacity <= self.buf.len()) {
            return;
        }
        const newCap = nextGrowCapacity(self.buf.len(), capacity);
        const newBuf = allocBuffer[T](newCap);
        const dstBase = newBuf.asMutPtr();
        for (var i: usize = 0; i < self.count; i += 1) {
            const p = self.physIndex(i);
            var moved = __ink_take_buffer_element[T](self.buf, p);
            _ = new[dstBase.add(cast[isize](i))] T(move(moved));
        }
        freeBuffer[T](self.buf);
        self.buf = newBuf;
        self.head = 0;
    }

    public func clear(&self) -> void {
        comptime if (!isUnmanaged(T)) ${
            for (var i: usize = 0; i < self.count; i += 1) {
                const p = self.physIndex(i);
                var dropped = __ink_take_buffer_element[T](self.buf, p);
                _ = move(dropped);
            }
        }
        self.head = 0;
        self.count = 0;
    }

    public func __deinit__(&self) -> void {
        self.clear();
        freeBuffer[T](self.buf);
        self.buf = allocBuffer[T](0);
    }

    public func pushBack(&self, value: T) -> void {
        if (self.count == self.buf.len()) {
            self.reserve(self.count + 1);
        }
        const tail = self.physIndex(self.count);
        _ = new[self.buf.asMutPtr().add(cast[isize](tail))] T(move(value));
        self.count += 1;
    }

    public func pushFront(&self, value: T) -> void {
        if (self.count == self.buf.len()) {
            self.reserve(self.count + 1);
        }
        const cap = self.buf.len();
        self.head = if (self.head == 0) (cap - 1) else (self.head - 1);
        _ = new[self.buf.asMutPtr().add(cast[isize](self.head))] T(move(value));
        self.count += 1;
    }

    public func popFront(&self) -> optional[T] {
        if (self.count == 0) {
            return optional[T]();
        }
        var out = __ink_take_buffer_element[T](self.buf, self.head);
        self.head += 1;
        if (self.head >= self.buf.len()) {
            self.head = 0;
        }
        self.count -= 1;
        return optional[T](move(out));
    }

    public func popBack(&self) -> optional[T] {
        if (self.count == 0) {
            return optional[T]();
        }
        self.count -= 1;
        const tail = self.physIndex(self.count);
        var out = __ink_take_buffer_element[T](self.buf, tail);
        return optional[T](move(out));
    }

    public func get(&const self, index: usize) -> *const T {
        if (index >= self.count) {
            return nullptr;
        }
        const view: slice[T] = self.buf;
        return &view.getUnchecked(self.physIndex(index));
    }

    public func getMut(&self, index: usize) -> *T {
        if (index >= self.count) {
            return nullptr;
        }
        return &self.buf.getUnchecked(self.physIndex(index));
    }

    public func front(&const self) -> *const T {
        return self.get(0);
    }

    public func frontMut(&self) -> *T {
        return self.getMut(0);
    }

    public func back(&const self) -> *const T {
        if (self.count == 0) {
            return nullptr;
        }
        return self.get(self.count - 1);
    }

    public func backMut(&self) -> *T {
        if (self.count == 0) {
            return nullptr;
        }
        return self.getMut(self.count - 1);
    }

    public func __getitem__(&const self, index: usize) -> &const T {
        if (index >= self.count) {
            trapBoundsCheck();
        }
        const view: slice[T] = self.buf;
        return view.getUnchecked(self.physIndex(index));
    }

    public func __getitem__(&self, index: usize) -> &T {
        if (index >= self.count) {
            trapBoundsCheck();
        }
        return self.buf.getUnchecked(self.physIndex(index));
    }

    comptime if (isCopyConstructible(T)) ${
        public func clone(&const self) -> Self {
            var out = Self.withCapacity(self.count);
            for (var i: usize = 0; i < self.count; i += 1) {
                out.pushBack(self[i]);
            }
            return out;
        }
    }

    comptime if (hasEq(T)) ${
        public func __eq__(&const self, other: &const Self) -> bool {
            if (self.count != other.count) {
                return false;
            }
            for (var i: usize = 0; i < self.count; i += 1) {
                if (!(self[i] == other[i])) {
                    return false;
                }
            }
            return true;
        }
    }
}

// ============================================================================
// BinaryHeap[T] — Max-heap priority queue
// ============================================================================

template[T: type] where (isMovable(T) && hasLt(T))
#[noncopyable]
public struct BinaryHeap {
    private var data: List[T];

    public func __construct__(&self) -> void {
        self.data = List[T]();
    }

    public static func withCapacity(capacity: usize) -> Self {
        var h = Self();
        h.data = List[T].withCapacity(capacity);
        return h;
    }

    public static func fromList(items: List[T]) -> Self {
        var h = Self();
        h.data = move(items);
        const n = h.data.len();
        if (n > 1) {
            var i = n / 2;
            while (i > 0) {
                i -= 1;
                h.siftDown(i);
            }
        }
        return h;
    }

    public func __move_assign__(&self, other: &Self) -> void {
        if (addrOf(self) == addrOf(other)) {
            return;
        }
        self.data.clear();
        swap(self.data, other.data);
    }

    public func len(&const self) -> usize {
        return self.data.len();
    }

    public func isEmpty(&const self) -> bool {
        return self.data.isEmpty();
    }

    public func capacity(&const self) -> usize {
        return self.data.capacity();
    }

    public func reserve(&self, capacity: usize) -> void {
        self.data.reserve(capacity);
    }

    public func clear(&self) -> void {
        self.data.clear();
    }

    public func peek(&const self) -> *const T {
        return self.data.first();
    }

    private func siftUp(&self, startIdx: usize) -> void {
        var idx = startIdx;
        while (idx > 0) {
            const parent = (idx - 1) / 2;
            if (self.data[parent] < self.data[idx]) {
                self.data.swapAt(parent, idx);
                idx = parent;
            } else {
                break;
            }
        }
    }

    private func siftDown(&self, startIdx: usize) -> void {
        const n = self.data.len();
        var idx = startIdx;
        while (true) {
            const left = idx * 2 + 1;
            const right = left + 1;
            var largest = idx;
            if (left < n && self.data[largest] < self.data[left]) {
                largest = left;
            }
            if (right < n && self.data[largest] < self.data[right]) {
                largest = right;
            }
            if (largest == idx) {
                break;
            }
            self.data.swapAt(idx, largest);
            idx = largest;
        }
    }

    public func push(&self, value: T) -> void {
        self.data.push(move(value));
        self.siftUp(self.data.len() - 1);
    }

    public func pop(&self) -> optional[T] {
        const n = self.data.len();
        if (n == 0) {
            return optional[T]();
        }
        var top = self.data.swapRemove(0);
        if (!self.data.isEmpty()) {
            self.siftDown(0);
        }
        return optional[T](move(top));
    }

    public func intoSortedList(self) -> List[T] {
        var owned = move(self);
        var out = List[T].withCapacity(owned.len());
        while (true) {
            var top = owned.pop();
            if (!top.hasValue()) {
                break;
            }
            out.push(top.take());
        }
        out.reverse();
        return out;
    }

    comptime if (isCopyConstructible(T)) ${
        public func clone(&const self) -> Self {
            var h = Self();
            h.data = self.data.clone();
            return h;
        }
    }
}

// ============================================================================
// BTreeMap[K, V] & BTreeSet[T] — Balanced ordered B-Tree (branching factor B = 8)
// ============================================================================

private comptime const BTreeMinKeys: usize = 7;
private comptime const BTreeMaxKeys: usize = 15;

template[K: type, V: type] where (isMovable(K) && isMovable(V) && hasLt(K))
#[noncopyable]
private struct BTreeNode {
    public var keys: List[K];
    public var vals: List[V];
    public var children: List[*u8];
    public var isLeaf: bool;

    public func __construct__(&self, isLeaf: bool) -> void {
        self.keys = List[K]();
        self.vals = List[V]();
        self.children = List[*u8]();
        self.isLeaf = isLeaf;
    }

    public func childAt(&const self, idx: usize) -> *BTreeNode[K, V] {
        return ptrCast[*BTreeNode[K, V]](self.children[idx]);
    }

    public func __deinit__(&self) -> void {
        const n = self.children.len();
        for (var i: usize = 0; i < n; i += 1) {
            const child = self.childAt(i);
            if (child != nullptr) {
                delete child;
            }
        }
        self.children.clear();
        self.vals.clear();
        self.keys.clear();
    }

    public func searchKeyIdx(&const self, key: &const K) -> tuple[bool, usize] {
        var lo: usize = 0;
        var hi = self.keys.len();
        while (lo < hi) {
            const mid = lo + (hi - lo) / 2;
            if (self.keys[mid] < key) {
                lo = mid + 1;
            } elif (key < self.keys[mid]) {
                hi = mid;
            } else {
                return (true, mid);
            }
        }
        return (false, lo);
    }

    public func splitChild(&self, childIdx: usize) -> void {
        const full = self.childAt(childIdx);
        const right = new BTreeNode[K, V](full->isLeaf);
        // Move upper half keys/vals [BTreeMinKeys + 1 .. BTreeMaxKeys) to right.
        while (full->keys.len() > BTreeMinKeys + 1) {
            right->keys.push(full->keys.remove(BTreeMinKeys + 1));
            right->vals.push(full->vals.remove(BTreeMinKeys + 1));
        }
        var midKeyOpt = full->keys.pop();
        var midValOpt = full->vals.pop();
        var midKey = midKeyOpt.take();
        var midVal = midValOpt.take();
        if (!full->isLeaf) {
            while (full->children.len() > BTreeMinKeys + 1) {
                right->children.push(full->children.remove(BTreeMinKeys + 1));
            }
        }
        self.keys.insert(childIdx, move(midKey));
        self.vals.insert(childIdx, move(midVal));
        self.children.insert(childIdx + 1, ptrCast[*u8](right));
    }

    public func insertNonFull(&self, key: K, value: V) -> optional[V] {
        const (found, idx) = self.searchKeyIdx(key);
        if (found) {
            var old = move(value);
            swap(self.vals[idx], old);
            return optional[V](move(old));
        }
        if (self.isLeaf) {
            self.keys.insert(idx, move(key));
            self.vals.insert(idx, move(value));
            return optional[V]();
        }
        var targetIdx = idx;
        if (self.childAt(targetIdx)->keys.len() == BTreeMaxKeys) {
            self.splitChild(targetIdx);
            if (self.keys[targetIdx] < key) {
                targetIdx += 1;
            } elif (!(key < self.keys[targetIdx])) {
                var old = move(value);
                swap(self.vals[targetIdx], old);
                return optional[V](move(old));
            }
        }
        return self.childAt(targetIdx)->insertNonFull(move(key), move(value));
    }

    private func ensureChildHasExtra(&self, idx: usize) -> usize {
        if (self.childAt(idx)->keys.len() > BTreeMinKeys) {
            return idx;
        }
        // Borrow from left sibling if available.
        if (idx > 0 && self.childAt(idx - 1)->keys.len() > BTreeMinKeys) {
            const left = self.childAt(idx - 1);
            const child = self.childAt(idx);
            var pKey = self.keys.remove(idx - 1);
            var pVal = self.vals.remove(idx - 1);
            child->keys.insert(0, move(pKey));
            child->vals.insert(0, move(pVal));
            var lk = left->keys.pop();
            var lv = left->vals.pop();
            self.keys.insert(idx - 1, lk.take());
            self.vals.insert(idx - 1, lv.take());
            if (!left->isLeaf) {
                var lc = left->children.pop();
                child->children.insert(0, lc.take());
            }
            return idx;
        }
        // Borrow from right sibling if available.
        if (idx + 1 < self.children.len() && self.childAt(idx + 1)->keys.len() > BTreeMinKeys) {
            const right = self.childAt(idx + 1);
            const child = self.childAt(idx);
            var pKey = self.keys.remove(idx);
            var pVal = self.vals.remove(idx);
            child->keys.push(move(pKey));
            child->vals.push(move(pVal));
            self.keys.insert(idx, right->keys.remove(0));
            self.vals.insert(idx, right->vals.remove(0));
            if (!right->isLeaf) {
                child->children.push(right->children.remove(0));
            }
            return idx;
        }
        // Merge with sibling.
        if (idx + 1 < self.children.len()) {
            self.mergeChildren(idx);
            return idx;
        }
        self.mergeChildren(idx - 1);
        return idx - 1;
    }

    private func mergeChildren(&self, leftIdx: usize) -> void {
        const left = self.childAt(leftIdx);
        const right = ptrCast[*BTreeNode[K, V]](self.children.remove(leftIdx + 1));
        left->keys.push(self.keys.remove(leftIdx));
        left->vals.push(self.vals.remove(leftIdx));
        while (!right->keys.isEmpty()) {
            left->keys.push(right->keys.remove(0));
            left->vals.push(right->vals.remove(0));
        }
        while (!right->children.isEmpty()) {
            left->children.push(right->children.remove(0));
        }
        delete right;
    }

    private func removeMax(&self) -> tuple[K, V] {
        if (self.isLeaf) {
            var kOpt = self.keys.pop();
            var vOpt = self.vals.pop();
            var k = kOpt.take();
            var v = vOpt.take();
            return (move(k), move(v));
        }
        const lastIdx = self.children.len() - 1;
        const safeIdx = self.ensureChildHasExtra(lastIdx);
        return self.childAt(safeIdx)->removeMax();
    }

    public func removeKey(&self, key: &const K) -> optional[V] {
        const (found, idx) = self.searchKeyIdx(key);
        if (found) {
            if (self.isLeaf) {
                _ = self.keys.remove(idx);
                return optional[V](self.vals.remove(idx));
            }
            if (self.childAt(idx)->keys.len() > BTreeMinKeys) {
                var (pk, pv) = self.childAt(idx)->removeMax();
                var oldVal = move(pv);
                swap(self.vals[idx], oldVal);
                swap(self.keys[idx], pk);
                return optional[V](move(oldVal));
            }
            const nextChild = self.ensureChildHasExtra(idx);
            if (nextChild == idx && self.childAt(idx)->keys.len() > BTreeMinKeys) {
                // Re-search if merge moved our key down into child.
                return self.removeKey(key);
            }
            return self.childAt(nextChild)->removeKey(key);
        }
        if (self.isLeaf) {
            return optional[V]();
        }
        const safeIdx = self.ensureChildHasExtra(idx);
        return self.childAt(safeIdx)->removeKey(key);
    }
}

template[K: type, V: type] where (isMovable(K) && isMovable(V) && hasLt(K))
#[noncopyable]
public struct BTreeMap {
    private var root: *BTreeNode[K, V];
    private var count: usize;

    public func __construct__(&self) -> void {
        self.root = nullptr;
        self.count = 0;
    }

    public func __move_assign__(&self, other: &Self) -> void {
        if (addrOf(self) == addrOf(other)) {
            return;
        }
        self.clear();
        self.root = other.root;
        self.count = other.count;
        other.root = nullptr;
        other.count = 0;
    }

    public func len(&const self) -> usize {
        return self.count;
    }

    public func isEmpty(&const self) -> bool {
        return self.count == 0;
    }

    public func clear(&self) -> void {
        if (self.root != nullptr) {
            delete self.root;
            self.root = nullptr;
        }
        self.count = 0;
    }

    public func __deinit__(&self) -> void {
        self.clear();
    }

    public func get(&const self, key: &const K) -> *const V {
        var cur = self.root;
        while (cur != nullptr) {
            const (found, idx) = cur->searchKeyIdx(key);
            if (found) {
                return &cur->vals[idx];
            }
            if (cur->isLeaf) {
                return nullptr;
            }
            cur = cur->childAt(idx);
        }
        return nullptr;
    }

    public func getMut(&self, key: &const K) -> *V {
        var cur = self.root;
        while (cur != nullptr) {
            const (found, idx) = cur->searchKeyIdx(key);
            if (found) {
                return &cur->vals[idx];
            }
            if (cur->isLeaf) {
                return nullptr;
            }
            cur = cur->childAt(idx);
        }
        return nullptr;
    }

    public func __contains__(&const self, key: &const K) -> bool {
        return self.get(key) != nullptr;
    }

    public func contains(&const self, key: &const K) -> bool {
        return self.get(key) != nullptr;
    }

    public func insert(&self, key: K, value: V) -> optional[V] {
        if (self.root == nullptr) {
            self.root = new BTreeNode[K, V](true);
        }
        if (self.root->keys.len() == BTreeMaxKeys) {
            const newRoot = new BTreeNode[K, V](false);
            newRoot->children.push(ptrCast[*u8](self.root));
            newRoot->splitChild(0);
            self.root = newRoot;
        }
        var old = self.root->insertNonFull(move(key), move(value));
        if (!old.hasValue()) {
            self.count += 1;
        }
        return old;
    }

    public func remove(&self, key: &const K) -> optional[V] {
        if (self.root == nullptr) {
            return optional[V]();
        }
        var removed = self.root->removeKey(key);
        if (removed.hasValue()) {
            self.count -= 1;
            if (self.root->keys.isEmpty()) {
                const oldRoot = self.root;
                if (oldRoot->isLeaf) {
                    self.root = nullptr;
                } else {
                    self.root = ptrCast[*BTreeNode[K, V]](oldRoot->children.remove(0));
                }
                delete oldRoot;
            }
        }
        return removed;
    }

    public func firstKey(&const self) -> *const K {
        var cur = self.root;
        if (cur == nullptr) {
            return nullptr;
        }
        while (!cur->isLeaf) {
            cur = cur->childAt(0);
        }
        if (cur->keys.isEmpty()) {
            return nullptr;
        }
        return &cur->keys[0];
    }

    public func lastKey(&const self) -> *const K {
        var cur = self.root;
        if (cur == nullptr) {
            return nullptr;
        }
        while (!cur->isLeaf) {
            cur = cur->childAt(cur->children.len() - 1);
        }
        if (cur->keys.isEmpty()) {
            return nullptr;
        }
        return &cur->keys[cur->keys.len() - 1];
    }

    comptime if (isCopyConstructible(K)) ${
        private static func collectKeys(node: *const BTreeNode[K, V], out: &List[K]) -> void {
            if (node == nullptr) { return; }
            const n = node->keys.len();
            for (var i: usize = 0; i < n; i += 1) {
                if (!node->isLeaf) {
                    Self.collectKeys(node->childAt(i), out);
                }
                out.push(node->keys[i]);
            }
            if (!node->isLeaf) {
                Self.collectKeys(node->childAt(n), out);
            }
        }

        public func keys(&const self) -> List[K] {
            var out = List[K].withCapacity(self.count);
            Self.collectKeys(self.root, out);
            return out;
        }
    }

    comptime if (isCopyConstructible(V)) ${
        private static func collectValues(node: *const BTreeNode[K, V], out: &List[V]) -> void {
            if (node == nullptr) { return; }
            const n = node->keys.len();
            for (var i: usize = 0; i < n; i += 1) {
                if (!node->isLeaf) {
                    Self.collectValues(node->childAt(i), out);
                }
                out.push(node->vals[i]);
            }
            if (!node->isLeaf) {
                Self.collectValues(node->childAt(n), out);
            }
        }

        public func values(&const self) -> List[V] {
            var out = List[V].withCapacity(self.count);
            Self.collectValues(self.root, out);
            return out;
        }
    }
}

template[T: type] where (isMovable(T) && hasLt(T))
#[noncopyable]
public struct BTreeSet {
    private var inner: BTreeMap[T, u8];

    public func __construct__(&self) -> void {
        self.inner = BTreeMap[T, u8]();
    }

    public func __move_assign__(&self, other: &Self) -> void {
        if (addrOf(self) == addrOf(other)) {
            return;
        }
        self.inner.clear();
        swap(self.inner, other.inner);
    }

    public func len(&const self) -> usize {
        return self.inner.len();
    }

    public func isEmpty(&const self) -> bool {
        return self.inner.isEmpty();
    }

    public func clear(&self) -> void {
        self.inner.clear();
    }

    public func insert(&self, value: T) -> bool {
        return !self.inner.insert(move(value), 0).hasValue();
    }

    public func remove(&self, value: &const T) -> bool {
        return self.inner.remove(value).hasValue();
    }

    public func __contains__(&const self, value: &const T) -> bool {
        return value in self.inner;
    }

    public func contains(&const self, value: &const T) -> bool {
        return value in self.inner;
    }

    public func first(&const self) -> *const T {
        return self.inner.firstKey();
    }

    public func last(&const self) -> *const T {
        return self.inner.lastKey();
    }

    comptime if (isCopyConstructible(T)) ${
        public func toSortedList(&const self) -> List[T] {
            return self.inner.keys();
        }
    }
}

// ============================================================================
// BitSet — Compact dynamic bit vector
// ============================================================================

#[noncopyable]
public struct BitSet {
    private var words: List[u64];
    private var bitLen: usize;

    public func __construct__(&self) -> void {
        self.words = List[u64]();
        self.bitLen = 0;
    }

    public static func withBits(bitCount: usize) -> Self {
        var b = Self();
        const wordCount = (bitCount + 63) / 64;
        b.words = List[u64].withCapacity(wordCount);
        for (var i: usize = 0; i < wordCount; i += 1) {
            b.words.push(0);
        }
        b.bitLen = bitCount;
        return b;
    }

    public func __move_assign__(&self, other: &Self) -> void {
        if (addrOf(self) == addrOf(other)) {
            return;
        }
        self.words.clear();
        swap(self.words, other.words);
        self.bitLen = other.bitLen;
        other.bitLen = 0;
    }

    public func len(&const self) -> usize {
        return self.bitLen;
    }

    public func isEmpty(&const self) -> bool {
        return self.countOnes() == 0;
    }

    public func clear(&self) -> void {
        const n = self.words.len();
        for (var i: usize = 0; i < n; i += 1) {
            self.words[i] = 0;
        }
    }

    private func ensureBit(&self, bit: usize) -> void {
        if (bit >= self.bitLen) {
            self.bitLen = bit + 1;
        }
        const wordIdx = bit / 64;
        while (self.words.len() <= wordIdx) {
            self.words.push(0);
        }
    }

    public func set(&self, bit: usize) -> void {
        self.ensureBit(bit);
        const w = bit / 64;
        const shift = cast[u32](bit % 64);
        self.words[w] = self.words[w] | (cast[u64](1) << shift);
    }

    public func clearBit(&self, bit: usize) -> void {
        const w = bit / 64;
        if (w >= self.words.len()) {
            return;
        }
        const shift = cast[u32](bit % 64);
        self.words[w] = self.words[w] & ~(cast[u64](1) << shift);
    }

    public func toggle(&self, bit: usize) -> void {
        self.ensureBit(bit);
        const w = bit / 64;
        const shift = cast[u32](bit % 64);
        self.words[w] = self.words[w] ^ (cast[u64](1) << shift);
    }

    public func test(&const self, bit: usize) -> bool {
        const w = bit / 64;
        if (w >= self.words.len()) {
            return false;
        }
        const shift = cast[u32](bit % 64);
        return ((self.words[w] >> shift) & 1) != 0;
    }

    public func countOnes(&const self) -> usize {
        var total: usize = 0;
        const n = self.words.len();
        for (var i: usize = 0; i < n; i += 1) {
            total += cast[usize](self.words[i].countOnes());
        }
        return total;
    }

    public func firstSet(&const self) -> optional[usize] {
        return self.nextSet(0);
    }

    public func nextSet(&const self, startBit: usize) -> optional[usize] {
        var w = startBit / 64;
        if (w >= self.words.len()) {
            return optional[usize]();
        }
        var word = self.words[w] & (~cast[u64](0) << cast[u32](startBit % 64));
        while (true) {
            if (word != 0) {
                return optional[usize](w * 64 + cast[usize](word.trailingZeros()));
            }
            w += 1;
            if (w >= self.words.len()) {
                return optional[usize]();
            }
            word = self.words[w];
        }
    }

    public func unionAssign(&self, other: &const Self) -> void {
        if (other.bitLen > self.bitLen) {
            self.bitLen = other.bitLen;
        }
        while (self.words.len() < other.words.len()) {
            self.words.push(0);
        }
        for (var i: usize = 0; i < other.words.len(); i += 1) {
            self.words[i] = self.words[i] | other.words[i];
        }
    }

    public func intersectAssign(&self, other: &const Self) -> void {
        const common = if (self.words.len() < other.words.len()) self.words.len() else other.words.len();
        for (var i: usize = 0; i < common; i += 1) {
            self.words[i] = self.words[i] & other.words[i];
        }
        for (var i = common; i < self.words.len(); i += 1) {
            self.words[i] = 0;
        }
    }

    public func differenceAssign(&self, other: &const Self) -> void {
        const common = if (self.words.len() < other.words.len()) self.words.len() else other.words.len();
        for (var i: usize = 0; i < common; i += 1) {
            self.words[i] = self.words[i] & ~other.words[i];
        }
    }

    public func xorAssign(&self, other: &const Self) -> void {
        if (other.bitLen > self.bitLen) {
            self.bitLen = other.bitLen;
        }
        while (self.words.len() < other.words.len()) {
            self.words.push(0);
        }
        for (var i: usize = 0; i < other.words.len(); i += 1) {
            self.words[i] = self.words[i] ^ other.words[i];
        }
    }

    public func clone(&const self) -> Self {
        var out = Self();
        out.words = self.words.clone();
        out.bitLen = self.bitLen;
        return out;
    }

    public func __eq__(&const self, other: &const Self) -> bool {
        const n = if (self.words.len() > other.words.len()) self.words.len() else other.words.len();
        for (var i: usize = 0; i < n; i += 1) {
            const a: u64 = if (i < self.words.len()) self.words[i] else 0;
            const b: u64 = if (i < other.words.len()) other.words[i] else 0;
            if (a != b) {
                return false;
            }
        }
        return true;
    }
}
