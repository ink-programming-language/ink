// std.collections — List[T], Map[K, V], Set[T], iterators, and literal builders (docs/std/collections.md).

template[T: type]
private func __ink_take_buffer_element(buf: mut_slice[T], index: usize) -> T {}

template[U: type]
private func isNanBits(bits: U, expMask: U, mantMask: U) -> bool {
    return ((bits & expMask) == expMask) && ((bits & mantMask) != 0);
}

template[K: type]
private func keysEqual(stored: &const K, query: &const K) -> bool {
    comptime if (K == f32) ${
        const expMask: u32 = 0x7F800000;
        const mantMask: u32 = 0x007FFFFF;
        if (isNanBits[u32](stored.toBits(), expMask, mantMask) && isNanBits[u32](query.toBits(), expMask, mantMask)) {
            return true;
        }
        return stored == query;
    } elif (K == f64) ${
        const expMask: u64 = 0x7FF0000000000000;
        const mantMask: u64 = 0x000FFFFFFFFFFFFF;
        if (isNanBits[u64](stored.toBits(), expMask, mantMask) && isNanBits[u64](query.toBits(), expMask, mantMask)) {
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

// One owner for the initialized prefix. Only [0, count) contains live values.
template[T: type] where (isMovable(T))
#[noncopyable]
private struct BufferPrefix {
    private var buf: mut_slice[T];
    public var count: usize;

    public func __construct__(&self) -> void {
        self.buf = allocBuffer[T](0);
        self.count = 0;
    }

    public static func withCapacity(capacity: usize) -> Self {
        var out = Self();
        if (capacity > 0) {
            out.buf = allocBuffer[T](capacity);
        }
        return out;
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

    public func replaceAt(&self, i: usize, value: T) -> T {
        var old = __ink_take_buffer_element[T](self.buf, i);
        const slot = self.buf.asMutPtr().add(cast[isize](i));
        _ = new[slot] T(move(value));
        return old;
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
        var i = self.count;
        while (i > 0) {
            i -= 1;
            var dropped = __ink_take_buffer_element[T](self.buf, i);
            _ = move(dropped);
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

    public func remove(&self, i: usize) -> T {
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

    public static func withCapacity(capacity: usize) -> Self {
        var out = Self();
        if (capacity > 0) {
            out.storage.buf = allocBuffer[T](capacity);
        }
        return out;
    }

    public func len(&const self) -> usize {
        return self.storage.count;
    }

    public func isEmpty(&const self) -> bool {
        return self.storage.count == 0;
    }

    public func capacity(&const self) -> usize {
        return self.storage.buf.len();
    }

    public func reserve(&self, capacity: usize) -> void {
        self.storage.reserve(capacity);
    }

    public func clear(&self) -> void {
        self.storage.clear();
    }

    public func asSlice(&const self) -> slice[T] {
        if (self.storage.count == 0) {
            return slice[T].fromRawParts(nullptr, 0);
        }
        return slice[T].fromRawParts(self.storage.buf.asPtr(), self.storage.count);
    }

    public func asMutSlice(&self) -> mut_slice[T] {
        if (self.storage.count == 0) {
            return mut_slice[T].fromRawParts(nullptr, 0);
        }
        return mut_slice[T].fromRawParts(self.storage.buf.asMutPtr(), self.storage.count);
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
        if (i > self.storage.count) {
            const s = self.asSlice();
            _ = s[i];
        }
        if (self.storage.count == self.storage.buf.len()) {
            self.reserve(self.storage.count + 1);
        }
        const base = self.storage.buf.asMutPtr();
        var k = self.storage.count;
        while (k > i) {
            var moved = __ink_take_buffer_element[T](self.storage.buf, k - 1);
            _ = new[base.add(cast[isize](k))] T(move(moved));
            k -= 1;
        }
        _ = new[base.add(cast[isize](i))] T(move(value));
        self.storage.count += 1;
    }

    public func pop(&self) -> optional[T] {
        if (self.storage.count == 0) {
            return optional[T]();
        }
        self.storage.count -= 1;
        var out = __ink_take_buffer_element[T](self.storage.buf, self.storage.count);
        return optional[T](move(out));
    }

    public func remove(&self, i: usize) -> T {
        if (i >= self.storage.count) {
            const s = self.asSlice();
            _ = s[i];
        }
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

template[K: type, V: type] where (isCopyConstructible(K) && isCopyConstructible(V))
public struct MapIterator {
    private const keys: slice[K];
    private const values: slice[V];
    private var index: usize;

    public func __next__(&self) -> optional[tuple[K, V]] {
        if (self.index >= self.keys.len()) {
            return optional[tuple[K, V]]();
        }
        const i = self.index;
        self.index += 1;
        const k: K = self.keys[i];
        const v: V = self.values[i];
        return optional[tuple[K, V]]((move(k), move(v)));
    }
}

template[K: type, V: type] where (isMovable(K) && isMovable(V) && hasEq(K))
#[noncopyable]
public struct Map {
    private var keys: BufferPrefix[K];
    private var vals: BufferPrefix[V];

    public func __construct__(&self) -> void {
        self.keys = BufferPrefix[K]();
        self.vals = BufferPrefix[V]();
    }

    public func __move_assign__(&self, other: &Self) -> void {
        if (addrOf(self) == addrOf(other)) {
            return;
        }
        self.vals.takeFrom(other.vals);
        self.keys.takeFrom(other.keys);
    }

    public static func withCapacity(capacity: usize) -> Self {
        var m = Self();
        if (capacity > 0) {
            m.keys = BufferPrefix[K].withCapacity(capacity);
            m.vals = BufferPrefix[V].withCapacity(capacity);
        }
        return m;
    }

    public func len(&const self) -> usize {
        return self.keys.count;
    }

    public func isEmpty(&const self) -> bool {
        return self.keys.count == 0;
    }

    public func capacity(&const self) -> usize {
        return self.keys.capacity();
    }

    public func reserve(&self, capacity: usize) -> void {
        self.keys.reserve(capacity);
        self.vals.reserve(capacity);
    }

    public func clear(&self) -> void {
        self.vals.clear();
        self.keys.clear();
    }

    private func findIndex(&const self, key: &const K) -> optional[usize] {
        const ks = self.keys.asSlice();
        for (var i: usize = 0; i < ks.len(); i += 1) {
            if (keysEqual[K](ks[i], key)) {
                return optional[usize](i);
            }
        }
        return optional[usize]();
    }

    public func get(&const self, key: &const K) -> *const V {
        const idx = self.findIndex(key);
        if (!idx.hasValue()) {
            return nullptr;
        }
        return self.vals.asSlice().asPtr().add(cast[isize](idx.value()));
    }

    public func getMut(&self, key: &const K) -> *V {
        const idx = self.findIndex(key);
        if (!idx.hasValue()) {
            return nullptr;
        }
        return self.vals.asMutSlice().asMutPtr().add(cast[isize](idx.value()));
    }

    public func insert(&self, key: K, value: V) -> optional[V] {
        const idx = self.findIndex(key);
        if (idx.hasValue()) {
            var old = self.vals.replaceAt(idx.value(), move(value));
            return optional[V](move(old));
        }
        self.keys.push(move(key));
        self.vals.push(move(value));
        return optional[V]();
    }

    public func remove(&self, key: &const K) -> optional[V] {
        const idx = self.findIndex(key);
        if (!idx.hasValue()) {
            return optional[V]();
        }
        const pos = idx.value();
        var oldVal = self.vals.remove(pos);
        var oldKey = self.keys.remove(pos);
        _ = move(oldKey);
        return optional[V](move(oldVal));
    }

    public func __contains__(&const self, key: &const K) -> bool {
        return self.findIndex(key).hasValue();
    }

    comptime if (hasEq(V)) ${
        public func containsValue(&const self, value: &const V) -> bool {
            return value in self.vals.asSlice();
        }
    }

    comptime if (isCopyConstructible(K) && isCopyConstructible(V)) ${
        public func __iter__(&const self) -> MapIterator[K, V] {
            return MapIterator[K, V](keys = self.keys.asSlice(), values = self.vals.asSlice(), index = 0);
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
        out.keys.takeFrom(self.keys);
        out.vals.takeFrom(self.vals);
        return out;
    }
}

// ============================================================================
// Set[T] & SetIterator[T]
// ============================================================================

template[T: type] where (isCopyConstructible(T))
public struct SetIterator {
    private var inner: std.core.SliceIterator[T];

    func __construct__(&self, items: slice[T]) -> void {
        self.inner = items.__iter__();
    }

    public func __next__(&self) -> optional[T] {
        return self.inner.__next__();
    }
}

template[T: type] where (isMovable(T) && hasEq(T))
#[noncopyable]
public struct Set {
    private var storage: BufferPrefix[T];

    public func __construct__(&self) -> void {
        self.storage = BufferPrefix[T]();
    }

    public func __move_assign__(&self, other: &Self) -> void {
        self.storage.takeFrom(other.storage);
    }

    public static func withCapacity(capacity: usize) -> Self {
        var out = Self();
        if (capacity > 0) {
            out.storage.buf = allocBuffer[T](capacity);
        }
        return out;
    }

    public func len(&const self) -> usize {
        return self.storage.count;
    }

    public func isEmpty(&const self) -> bool {
        return self.storage.count == 0;
    }

    public func capacity(&const self) -> usize {
        return self.storage.buf.len();
    }

    public func reserve(&self, capacity: usize) -> void {
        self.storage.reserve(capacity);
    }

    public func clear(&self) -> void {
        self.storage.clear();
    }

    private func findIndex(&const self, item: &const T) -> optional[usize] {
        if (self.storage.count == 0) {
            return optional[usize]();
        }
        const s = slice[T].fromRawParts(self.storage.buf.asPtr(), self.storage.count);
        for (var i: usize = 0; i < self.storage.count; i += 1) {
            if (keysEqual[T](s[i], item)) {
                return optional[usize](i);
            }
        }
        return optional[usize]();
    }

    public func insert(&self, item: T) -> bool {
        if (self.findIndex(item).hasValue()) {
            return false;
        }
        self.storage.push(move(item));
        return true;
    }

    public func remove(&self, item: &const T) -> bool {
        const idx = self.findIndex(item);
        if (!idx.hasValue()) {
            return false;
        }
        _ = self.storage.remove(idx.value());
        return true;
    }

    public func __contains__(&const self, item: &const T) -> bool {
        return self.findIndex(item).hasValue();
    }

    comptime if (isCopyConstructible(T)) ${
        public func __iter__(&const self) -> SetIterator[T] {
            return SetIterator[T](self.storage.asSlice());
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
        out.storage.takeFrom(self.storage);
        return out;
    }
}
