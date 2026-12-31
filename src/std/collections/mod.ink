// std.collections — List[T], Map[K, V], Set[T], iterators, and literal builders (docs/std/collections.md).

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

private func mixHash64(v: u64) -> u64 {
    var x: u64 = v + 0x9E3779B97F4A7C15;
    x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9;
    x = (x ^ (x >> 27)) * 0x94D049BB133111EB;
    return x ^ (x >> 31);
}

private func hashBytes(bytes: slice[u8]) -> u64 {
    var h: u64 = 0xCBF29CE484222325;
    const n = bytes.len();
    for (var i: usize = 0; i < n; i += 1) {
        h = (h ^ cast[u64](bytes[i])) * 0x100000001B3;
    }
    return mixHash64(h);
}

template[K: type]
private comptime func isBuiltinHashable() -> bool {
    comptime const kind = typeInfo(K).kind;
    return kind == TypeKind.Int || kind == TypeKind.UInt || kind == TypeKind.Float || kind == TypeKind.Bool || kind == TypeKind.Char || kind == TypeKind.String;
}

template[K: type]
private func hashKey(key: &const K) -> u64 {
    comptime const kind = typeInfo(K).kind;
    comptime if (K == f32) ${
        if (key != key) {
            return mixHash64(0x7FC00000);
        }
        if (key == 0.0) {
            return mixHash64(0);
        }
        return mixHash64(cast[u64](key.toBits()));
    } elif (K == f64) ${
        if (key != key) {
            return mixHash64(0x7FF8000000000000);
        }
        if (key == 0.0) {
            return mixHash64(0);
        }
        return mixHash64(key.toBits());
    } elif (kind == TypeKind.String) ${
        return hashBytes(key.bytes());
    } elif (kind == TypeKind.Bool) ${
        var b: u64 = 0;
        if (key) {
            b = 1;
        }
        return mixHash64(b);
    } elif (kind == TypeKind.Char) ${
        return mixHash64(cast[u64](cast[u32](key)));
    } elif (kind == TypeKind.Int) ${
        return mixHash64(cast[u64](cast[i64](key)));
    } else ${
        return mixHash64(cast[u64](key));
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

    // Compaction primitives used by Map and Set to eliminate empty holes in place.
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

    public func clear(&self) -> void {
        self.storage.clear();
    }

    public func asSlice(&const self) -> slice[T] {
        return self.storage.asSlice();
    }

    public func asMutSlice(&self) -> mut_slice[T] {
        return self.storage.asMutSlice();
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

    comptime if (hasEq(T)) ${
        public func __contains__(&const self, item: &const T) -> bool {
            return item in self.asSlice();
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

// ============================================================================
// Map[K, V] & MapIterator[K, V]
// ============================================================================

// Field declaration order guarantees reverse-field drop destroys `val` before `key`.
template[K: type, V: type]
private struct MapEntry {
    public var key: K;
    public var val: optional[V];

    comptime if (isMovable(K) && isMovable(V)) ${
        public func __construct__(&self, key: K, value: V) -> void {
            self.key = move(key);
            self.val = optional[V](move(value));
        }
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

template[K: type, V: type] where (isMovable(K) && isMovable(V) && hasEq(K))
#[noncopyable]
public struct Map {
    private var entries: BufferPrefix[optional[MapEntry[K, V]]];
    comptime if (isBuiltinHashable[K]()) ${
        private var index: HashIndex;
    }
    private var liveCount: usize;

    public func __construct__(&self) -> void {
        self.entries = BufferPrefix[optional[MapEntry[K, V]]]();
        comptime if (isBuiltinHashable[K]()) ${
            self.index = HashIndex();
        }
        self.liveCount = 0;
    }

    public func __move_assign__(&self, other: &Self) -> void {
        if (addrOf(self) == addrOf(other)) {
            return;
        }
        self.entries.takeFrom(other.entries);
        comptime if (isBuiltinHashable[K]()) ${
            self.index.takeFrom(other.index);
        }
        self.liveCount = other.liveCount;
        other.liveCount = 0;
    }

    public static func withCapacity(capacity: usize) -> Self {
        var m = Self();
        if (capacity > 0) {
            m.entries = BufferPrefix[optional[MapEntry[K, V]]].withCapacity(capacity);
            comptime if (isBuiltinHashable[K]()) ${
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

    comptime if (isBuiltinHashable[K]()) ${
        private func rebuildIndex(&self, bucketCount: usize) -> void {
            self.index.resetWithBucketCount(bucketCount);
            const n = self.entries.len();
            for (var i: usize = 0; i < n; i += 1) {
                const entryPtr = self.entries.get(i).asPtr();
                if (entryPtr != nullptr) {
                    self.index.insertUnchecked(hashKey[K](entryPtr->key), i);
                }
            }
        }

        private func findBucketAndSlot(&const self, key: &const K) -> optional[tuple[usize, usize]] {
            const bucketCount = self.index.bucketCount();
            if (self.liveCount == 0 || bucketCount == 0) {
                return optional[tuple[usize, usize]]();
            }
            const mask = bucketCount - 1;
            var pos = cast[usize](hashKey[K](key)) & mask;
            while (true) {
                const raw = self.index.get(pos);
                if (raw == BucketEmpty) {
                    return optional[tuple[usize, usize]]();
                }
                if (raw != BucketTombstone) {
                    const slotIdx = raw - 1;
                    const entryPtr = self.entries.get(slotIdx).asPtr();
                    if (keysEqual[K](entryPtr->key, key)) {
                        return optional[tuple[usize, usize]]((pos, slotIdx));
                    }
                }
                pos = (pos + 1) & mask;
            }
        }
    }

    private func findSlot(&const self, key: &const K) -> optional[usize] {
        comptime if (isBuiltinHashable[K]()) ${
            const hit = self.findBucketAndSlot(key);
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
            comptime if (isBuiltinHashable[K]()) ${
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
        comptime if (isBuiltinHashable[K]()) ${
            const needed = bucketCountForEntries(self.entries.capacity());
            if (needed > self.index.bucketCount()) {
                self.rebuildIndex(needed);
            }
        }
    }

    public func clear(&self) -> void {
        self.entries.clear();
        self.liveCount = 0;
        comptime if (isBuiltinHashable[K]()) ${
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
                comptime if (isBuiltinHashable[K]()) ${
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
        comptime if (isBuiltinHashable[K]()) ${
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
        const idx = self.findSlot(key);
        if (idx.hasValue()) {
            const valSlot = addrOf(self.entries.getMut(idx.value()).asMutPtr()->val);
            var old = valSlot->take();
            valSlot->__deinit__();
            _ = new[valSlot] optional[V](move(value));
            return optional[V](move(old));
        }
        self.prepareInsert();
        comptime if (isBuiltinHashable[K]()) ${
            const slotIdx = self.entries.len();
            const h = hashKey[K](key);
            self.entries.push(optional[MapEntry[K, V]](MapEntry[K, V](move(key), move(value))));
            self.index.insertUnchecked(h, slotIdx);
        } else ${
            self.entries.push(optional[MapEntry[K, V]](MapEntry[K, V](move(key), move(value))));
        }
        self.liveCount += 1;
        return optional[V]();
    }

    public func remove(&self, key: &const K) -> optional[V] {
        comptime if (isBuiltinHashable[K]()) ${
            const hit = self.findBucketAndSlot(key);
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
    }

    comptime if (isCopyConstructible(K) && isCopyConstructible(V)) ${
        public func __iter__(&const self) -> MapIterator[K, V] {
            return MapIterator[K, V](self.entries.asSlice());
        }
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
        comptime if (isBuiltinHashable[K]()) ${
            out.index.takeFrom(self.index);
        }
        out.liveCount = self.liveCount;
        self.liveCount = 0;
        return out;
    }
}

// ============================================================================
// Set[T] & SetIterator[T]
// ============================================================================

template[T: type] where (isCopyConstructible(T))
public struct SetIterator {
    private var entries: slice[optional[T]];
    private var index: usize;

    func __construct__(&self, entries: slice[optional[T]]) -> void {
        self.entries = entries;
        self.index = 0;
    }

    public func __next__(&self) -> optional[T] {
        while (self.index < self.entries.len()) {
            const i = self.index;
            self.index += 1;
            const itemPtr = self.entries.getUnchecked(i).asPtr();
            if (itemPtr != nullptr) {
                return optional[T](*itemPtr);
            }
        }
        return optional[T]();
    }
}

template[T: type] where (isMovable(T) && hasEq(T))
#[noncopyable]
public struct Set {
    private var entries: BufferPrefix[optional[T]];
    comptime if (isBuiltinHashable[T]()) ${
        private var index: HashIndex;
    }
    private var liveCount: usize;

    public func __construct__(&self) -> void {
        self.entries = BufferPrefix[optional[T]]();
        comptime if (isBuiltinHashable[T]()) ${
            self.index = HashIndex();
        }
        self.liveCount = 0;
    }

    public func __move_assign__(&self, other: &Self) -> void {
        if (addrOf(self) == addrOf(other)) {
            return;
        }
        self.entries.takeFrom(other.entries);
        comptime if (isBuiltinHashable[T]()) ${
            self.index.takeFrom(other.index);
        }
        self.liveCount = other.liveCount;
        other.liveCount = 0;
    }

    public static func withCapacity(capacity: usize) -> Self {
        var out = Self();
        if (capacity > 0) {
            out.entries = BufferPrefix[optional[T]].withCapacity(capacity);
            comptime if (isBuiltinHashable[T]()) ${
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

    comptime if (isBuiltinHashable[T]()) ${
        private func rebuildIndex(&self, bucketCount: usize) -> void {
            self.index.resetWithBucketCount(bucketCount);
            const n = self.entries.len();
            for (var i: usize = 0; i < n; i += 1) {
                const itemPtr = self.entries.get(i).asPtr();
                if (itemPtr != nullptr) {
                    self.index.insertUnchecked(hashKey[T](*itemPtr), i);
                }
            }
        }

        private func findBucketAndSlot(&const self, item: &const T) -> optional[tuple[usize, usize]] {
            const bucketCount = self.index.bucketCount();
            if (self.liveCount == 0 || bucketCount == 0) {
                return optional[tuple[usize, usize]]();
            }
            const mask = bucketCount - 1;
            var pos = cast[usize](hashKey[T](item)) & mask;
            while (true) {
                const raw = self.index.get(pos);
                if (raw == BucketEmpty) {
                    return optional[tuple[usize, usize]]();
                }
                if (raw != BucketTombstone) {
                    const slotIdx = raw - 1;
                    const itemPtr = self.entries.get(slotIdx).asPtr();
                    if (keysEqual[T](*itemPtr, item)) {
                        return optional[tuple[usize, usize]]((pos, slotIdx));
                    }
                }
                pos = (pos + 1) & mask;
            }
        }
    }

    private func findSlot(&const self, item: &const T) -> optional[usize] {
        comptime if (isBuiltinHashable[T]()) ${
            const hit = self.findBucketAndSlot(item);
            if (!hit.hasValue()) {
                return optional[usize]();
            }
            const (_, slotIdx) = hit.value();
            return optional[usize](slotIdx);
        } else ${
            const n = self.entries.len();
            for (var i: usize = 0; i < n; i += 1) {
                const itemPtr = self.entries.get(i).asPtr();
                if (itemPtr != nullptr && keysEqual[T](*itemPtr, item)) {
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
            comptime if (isBuiltinHashable[T]()) ${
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
        comptime if (isBuiltinHashable[T]()) ${
            const needed = bucketCountForEntries(self.entries.capacity());
            if (needed > self.index.bucketCount()) {
                self.rebuildIndex(needed);
            }
        }
    }

    public func clear(&self) -> void {
        self.entries.clear();
        self.liveCount = 0;
        comptime if (isBuiltinHashable[T]()) ${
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
                comptime if (isBuiltinHashable[T]()) ${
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
        comptime if (isBuiltinHashable[T]()) ${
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
        if (self.findSlot(item).hasValue()) {
            return false;
        }
        self.prepareInsert();
        comptime if (isBuiltinHashable[T]()) ${
            const slotIdx = self.entries.len();
            const h = hashKey[T](item);
            self.entries.push(optional[T](move(item)));
            self.index.insertUnchecked(h, slotIdx);
        } else ${
            self.entries.push(optional[T](move(item)));
        }
        self.liveCount += 1;
        return true;
    }

    public func remove(&self, item: &const T) -> bool {
        comptime if (isBuiltinHashable[T]()) ${
            const hit = self.findBucketAndSlot(item);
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

    comptime if (isCopyConstructible(T)) ${
        public func __iter__(&const self) -> SetIterator[T] {
            return SetIterator[T](self.entries.asSlice());
        }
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
        comptime if (isBuiltinHashable[T]()) ${
            out.index.takeFrom(self.index);
        }
        out.liveCount = self.liveCount;
        self.liveCount = 0;
        return out;
    }
}
