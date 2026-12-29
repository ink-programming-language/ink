// std.collections — List[T], Map[K, V], Set[T], iterators, and literal builders (docs/std/collections.md).

template[T: type]
private func __ink_take_buffer_element(buf: mut_slice[T], index: usize) -> T {}

template[K: type]
private func keysEqual(stored: &const K, query: &const K) -> bool {
    comptime if (K == f32) ${
        const a = stored.toBits();
        const b = query.toBits();
        const aNan = ((a & 0x7F800000) == 0x7F800000) && ((a & 0x007FFFFF) != 0);
        const bNan = ((b & 0x7F800000) == 0x7F800000) && ((b & 0x007FFFFF) != 0);
        if (aNan && bNan) {
            return true;
        }
        return stored == query;
    } elif (K == f64) ${
        const a = stored.toBits();
        const b = query.toBits();
        const aNan = ((a & 0x7FF0000000000000) == 0x7FF0000000000000) && ((a & 0x000FFFFFFFFFFFFF) != 0);
        const bNan = ((b & 0x7FF0000000000000) == 0x7FF0000000000000) && ((b & 0x000FFFFFFFFFFFFF) != 0);
        if (aNan && bNan) {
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

// ============================================================================
// List[T]
// ============================================================================

template[T: type] where (isMovable(T))
#[noncopyable]
public struct List {
    private var buf: mut_slice[T];
    private var count: usize;

    public func __construct__(&self) -> void {
        self.buf = allocBuffer[T](0);
        self.count = 0;
    }

    public func __move_assign__(&self, other: &Self) -> void {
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

    public static func withCapacity(capacity: usize) -> Self {
        var list = Self();
        if (capacity > 0) {
            list.buf = allocBuffer[T](capacity);
        }
        return list;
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

    public func __getitem__(&const self, i: usize) -> &const T {
        const s = self.asSlice();
        return s[i];
    }

    public func __getitem__(&self, i: usize) -> &T {
        const s = self.asMutSlice();
        return s[i];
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
            const s = self.asSlice();
            _ = s[i];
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
            const s = self.asSlice();
            _ = s[i];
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
        out.buf = self.buf;
        out.count = self.count;
        self.buf = allocBuffer[T](0);
        self.count = 0;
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
    private var keyBuf: mut_slice[K];
    private var valBuf: mut_slice[V];
    private var count: usize;

    public func __construct__(&self) -> void {
        self.keyBuf = allocBuffer[K](0);
        self.valBuf = allocBuffer[V](0);
        self.count = 0;
    }

    public func __move_assign__(&self, other: &Self) -> void {
        if (addrOf(self) == addrOf(other)) {
            return;
        }
        self.clear();
        freeBuffer[V](self.valBuf);
        freeBuffer[K](self.keyBuf);
        self.keyBuf = other.keyBuf;
        self.valBuf = other.valBuf;
        self.count = other.count;
        other.keyBuf = allocBuffer[K](0);
        other.valBuf = allocBuffer[V](0);
        other.count = 0;
    }

    public static func withCapacity(capacity: usize) -> Self {
        var m = Self();
        if (capacity > 0) {
            m.keyBuf = allocBuffer[K](capacity);
            m.valBuf = allocBuffer[V](capacity);
        }
        return m;
    }

    public func len(&const self) -> usize {
        return self.count;
    }

    public func isEmpty(&const self) -> bool {
        return self.count == 0;
    }

    public func capacity(&const self) -> usize {
        return self.keyBuf.len();
    }

    public func reserve(&self, capacity: usize) -> void {
        if (capacity <= self.keyBuf.len()) {
            return;
        }
        const newCap = nextGrowCapacity(self.keyBuf.len(), capacity);
        const newKeys = allocBuffer[K](newCap);
        const newVals = allocBuffer[V](newCap);
        const kDst = newKeys.asMutPtr();
        const vDst = newVals.asMutPtr();
        for (var i: usize = 0; i < self.count; i += 1) {
            var mk = __ink_take_buffer_element[K](self.keyBuf, i);
            var mv = __ink_take_buffer_element[V](self.valBuf, i);
            _ = new[kDst.add(cast[isize](i))] K(move(mk));
            _ = new[vDst.add(cast[isize](i))] V(move(mv));
        }
        freeBuffer[V](self.valBuf);
        freeBuffer[K](self.keyBuf);
        self.keyBuf = newKeys;
        self.valBuf = newVals;
    }

    public func clear(&self) -> void {
        var i = self.count;
        while (i > 0) {
            i -= 1;
            var dv = __ink_take_buffer_element[V](self.valBuf, i);
            _ = move(dv);
            var dk = __ink_take_buffer_element[K](self.keyBuf, i);
            _ = move(dk);
        }
        self.count = 0;
    }

    public func __deinit__(&self) -> void {
        self.clear();
        freeBuffer[V](self.valBuf);
        freeBuffer[K](self.keyBuf);
        self.keyBuf = allocBuffer[K](0);
        self.valBuf = allocBuffer[V](0);
    }

    private func findIndex(&const self, key: &const K) -> optional[usize] {
        if (self.count == 0) {
            return optional[usize]();
        }
        const ks = slice[K].fromRawParts(self.keyBuf.asPtr(), self.count);
        for (var i: usize = 0; i < self.count; i += 1) {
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
        return self.valBuf.asPtr().add(cast[isize](idx.value()));
    }

    public func getMut(&self, key: &const K) -> *V {
        const idx = self.findIndex(key);
        if (!idx.hasValue()) {
            return nullptr;
        }
        return self.valBuf.asMutPtr().add(cast[isize](idx.value()));
    }

    public func insert(&self, key: K, value: V) -> optional[V] {
        const idx = self.findIndex(key);
        if (idx.hasValue()) {
            const pos = idx.value();
            var old = __ink_take_buffer_element[V](self.valBuf, pos);
            const vSlot = self.valBuf.asMutPtr().add(cast[isize](pos));
            _ = new[vSlot] V(move(value));
            return optional[V](move(old));
        }
        if (self.count == self.keyBuf.len()) {
            self.reserve(self.count + 1);
        }
        const pos = self.count;
        _ = new[self.keyBuf.asMutPtr().add(cast[isize](pos))] K(move(key));
        _ = new[self.valBuf.asMutPtr().add(cast[isize](pos))] V(move(value));
        self.count += 1;
        return optional[V]();
    }

    public func remove(&self, key: &const K) -> optional[V] {
        const idx = self.findIndex(key);
        if (!idx.hasValue()) {
            return optional[V]();
        }
        const pos = idx.value();
        var oldVal = __ink_take_buffer_element[V](self.valBuf, pos);
        var oldKey = __ink_take_buffer_element[K](self.keyBuf, pos);
        _ = move(oldKey);
        const kBase = self.keyBuf.asMutPtr();
        const vBase = self.valBuf.asMutPtr();
        var k = pos;
        while (k + 1 < self.count) {
            var mk = __ink_take_buffer_element[K](self.keyBuf, k + 1);
            var mv = __ink_take_buffer_element[V](self.valBuf, k + 1);
            _ = new[kBase.add(cast[isize](k))] K(move(mk));
            _ = new[vBase.add(cast[isize](k))] V(move(mv));
            k += 1;
        }
        self.count -= 1;
        return optional[V](move(oldVal));
    }

    public func __contains__(&const self, key: &const K) -> bool {
        return self.findIndex(key).hasValue();
    }

    comptime if (hasEq(V)) ${
        public func containsValue(&const self, value: &const V) -> bool {
            if (self.count == 0) {
                return false;
            }
            const vs = slice[V].fromRawParts(self.valBuf.asPtr(), self.count);
            for (var i: usize = 0; i < self.count; i += 1) {
                if (vs[i] == value) {
                    return true;
                }
            }
            return false;
        }
    }

    comptime if (isCopyConstructible(K) && isCopyConstructible(V)) ${
        public func __iter__(&const self) -> MapIterator[K, V] {
            if (self.count == 0) {
                return MapIterator[K, V](keys = slice[K].fromRawParts(nullptr, 0), values = slice[V].fromRawParts(nullptr, 0), index = 0);
            }
            return MapIterator[K, V](keys = slice[K].fromRawParts(self.keyBuf.asPtr(), self.count), values = slice[V].fromRawParts(self.valBuf.asPtr(), self.count), index = 0);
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
        out.keyBuf = self.keyBuf;
        out.valBuf = self.valBuf;
        out.count = self.count;
        self.keyBuf = allocBuffer[K](0);
        self.valBuf = allocBuffer[V](0);
        self.count = 0;
        return out;
    }
}

// ============================================================================
// Set[T] & SetIterator[T]
// ============================================================================

template[T: type] where (isCopyConstructible(T))
public struct SetIterator {
    private const items: slice[T];
    private var index: usize;

    public func __next__(&self) -> optional[T] {
        if (self.index >= self.items.len()) {
            return optional[T]();
        }
        const i = self.index;
        self.index += 1;
        const val: T = self.items[i];
        return optional[T](move(val));
    }
}

template[T: type] where (isMovable(T) && hasEq(T))
#[noncopyable]
public struct Set {
    private var buf: mut_slice[T];
    private var count: usize;

    public func __construct__(&self) -> void {
        self.buf = allocBuffer[T](0);
        self.count = 0;
    }

    public func __move_assign__(&self, other: &Self) -> void {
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

    public static func withCapacity(capacity: usize) -> Self {
        var s = Self();
        if (capacity > 0) {
            s.buf = allocBuffer[T](capacity);
        }
        return s;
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
        const dst = newBuf.asMutPtr();
        for (var i: usize = 0; i < self.count; i += 1) {
            var moved = __ink_take_buffer_element[T](self.buf, i);
            _ = new[dst.add(cast[isize](i))] T(move(moved));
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

    private func findIndex(&const self, item: &const T) -> optional[usize] {
        if (self.count == 0) {
            return optional[usize]();
        }
        const s = slice[T].fromRawParts(self.buf.asPtr(), self.count);
        for (var i: usize = 0; i < self.count; i += 1) {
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
        if (self.count == self.buf.len()) {
            self.reserve(self.count + 1);
        }
        _ = new[self.buf.asMutPtr().add(cast[isize](self.count))] T(move(item));
        self.count += 1;
        return true;
    }

    public func remove(&self, item: &const T) -> bool {
        const idx = self.findIndex(item);
        if (!idx.hasValue()) {
            return false;
        }
        const pos = idx.value();
        var dropped = __ink_take_buffer_element[T](self.buf, pos);
        _ = move(dropped);
        const base = self.buf.asMutPtr();
        var k = pos;
        while (k + 1 < self.count) {
            var moved = __ink_take_buffer_element[T](self.buf, k + 1);
            _ = new[base.add(cast[isize](k))] T(move(moved));
            k += 1;
        }
        self.count -= 1;
        return true;
    }

    public func __contains__(&const self, item: &const T) -> bool {
        return self.findIndex(item).hasValue();
    }

    comptime if (isCopyConstructible(T)) ${
        public func __iter__(&const self) -> SetIterator[T] {
            if (self.count == 0) {
                return SetIterator[T](items = slice[T].fromRawParts(nullptr, 0), index = 0);
            }
            return SetIterator[T](items = slice[T].fromRawParts(self.buf.asPtr(), self.count), index = 0);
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
        out.buf = self.buf;
        out.count = self.count;
        self.buf = allocBuffer[T](0);
        self.count = 0;
        return out;
    }
}
