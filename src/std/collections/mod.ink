// std.collections — List[T], Map[K, V], Set[T], Deque[T], BinaryHeap[T], BTreeMap[K, V], BTreeSet[T], BitSet.
// Unified reserve(additional) semantics across all growable containers.

from std.core import Cell, Iter, ManuallyDrop, MaybeUninit, Ordering, Result, copyNonOverlapping, copyOverlapping, isComptime, iterFrom, iterFromMut, iterFromRef, trapBoundsCheck, trapCapacityOverflow, writeBytes;
from std.hash import hashValueFastWithKeys, isHashable, randomHashKeys;
from std.algo import sort as algoSort, sortBy as algoSortBy, stableSort as algoStableSort, stableSortBy as algoStableSortBy;

template[T: type]
private func __ink_take_buffer_element(buf: mut_slice[T], index: usize) -> T {}

private comptime func isCollStorableType(T: type) -> bool {
    const info = typeInfo(T);
    const kind = info.kind;
    if (info.isComptimeOnly || kind == TypeKind.Void || kind == TypeKind.Opaque || kind == TypeKind.Interface || kind == TypeKind.Ref || kind == TypeKind.ConstRef || kind == TypeKind.MetaType || kind == TypeKind.Code) {
        return false;
    }
    return true;
}

private comptime func isCollOptionalType(T: type) -> bool {
    const info = typeInfo(T);
    if (info.kind != TypeKind.Struct) { return false; }
    const n = info.methods.len();
    for (var i: usize = 0; i < n; i += 1) {
        const m = info.methods[i];
        if (m.name == "asPtr" && m.retType.hasValue()) {
            const retInfo = typeInfo(m.retType.value());
            if (retInfo.kind == TypeKind.ConstPtr && retInfo.elemType.hasValue() && isCollStorableType(retInfo.elemType.value())) {
                if (T == optional[retInfo.elemType.value()]) { return true; }
            }
        }
    }
    return false;
}

private comptime func collOptionalElemType(T: type) -> type {
    const info = typeInfo(T);
    const n = info.methods.len();
    for (var i: usize = 0; i < n; i += 1) {
        const m = info.methods[i];
        if (m.name == "asPtr" && m.retType.hasValue()) {
            const retInfo = typeInfo(m.retType.value());
            if (retInfo.kind == TypeKind.ConstPtr && retInfo.elemType.hasValue() && isCollStorableType(retInfo.elemType.value())) {
                if (T == optional[retInfo.elemType.value()]) { return retInfo.elemType.value(); }
            }
        }
    }
    return void;
}

private comptime func isCollResultType(T: type) -> bool {
    const info = typeInfo(T);
    if (info.kind != TypeKind.Struct) { return false; }
    var hasOk = false;
    var hasErr = false;
    var okT: type = void;
    var errT: type = void;
    const n = info.methods.len();
    for (var i: usize = 0; i < n; i += 1) {
        const m = info.methods[i];
        if (m.name == "asPtr" && m.retType.hasValue()) {
            const retInfo = typeInfo(m.retType.value());
            if (retInfo.kind == TypeKind.ConstPtr && retInfo.elemType.hasValue() && isCollStorableType(retInfo.elemType.value())) {
                okT = retInfo.elemType.value();
                hasOk = true;
            }
        } elif (m.name == "asErrPtr" && m.retType.hasValue()) {
            const retInfo = typeInfo(m.retType.value());
            if (retInfo.kind == TypeKind.ConstPtr && retInfo.elemType.hasValue() && isCollStorableType(retInfo.elemType.value())) {
                errT = retInfo.elemType.value();
                hasErr = true;
            }
        }
    }
    return hasOk && hasErr && T == Result[okT, errT];
}

private comptime func collResultOkType(T: type) -> type {
    const info = typeInfo(T);
    const n = info.methods.len();
    for (var i: usize = 0; i < n; i += 1) {
        const m = info.methods[i];
        if (m.name == "asPtr" && m.retType.hasValue()) {
            const retInfo = typeInfo(m.retType.value());
            if (retInfo.kind == TypeKind.ConstPtr && retInfo.elemType.hasValue()) { return retInfo.elemType.value(); }
        }
    }
    return void;
}

private comptime func collResultErrType(T: type) -> type {
    const info = typeInfo(T);
    const n = info.methods.len();
    for (var i: usize = 0; i < n; i += 1) {
        const m = info.methods[i];
        if (m.name == "asErrPtr" && m.retType.hasValue()) {
            const retInfo = typeInfo(m.retType.value());
            if (retInfo.kind == TypeKind.ConstPtr && retInfo.elemType.hasValue()) { return retInfo.elemType.value(); }
        }
    }
    return void;
}

template[K: type]
#[inline("always")]
private func keysEqual(stored: &const K, query: &const K) -> bool {
    comptime const info = typeInfo(K);
    comptime const kind = info.kind;
    comptime if (K == f32 || K == f64) ${
        if (stored != stored && query != query) {
            return true;
        }
        return stored == query;
    } elif (kind == TypeKind.Tuple) ${
        comptime for (var i: usize = 0; i < info.tupleElems.len(); i += 1) {
            if (!keysEqual[$(info.tupleElems[i])](stored[i], query[i])) {
                return false;
            }
        }
        return true;
    } elif (kind == TypeKind.Array || kind == TypeKind.Slice || kind == TypeKind.MutSlice) ${
        comptime const Elem = info.elemType.value();
        comptime if (Elem == f32 || Elem == f64 || typeInfo(Elem).kind == TypeKind.Tuple || typeInfo(Elem).kind == TypeKind.Array) ${
            const n = stored.len();
            if (n != query.len()) { return false; }
            for (var i: usize = 0; i < n; i += 1) {
                if (!keysEqual[Elem](stored.getUnchecked(i), query.getUnchecked(i))) { return false; }
            }
            return true;
        } else ${
            return stored == query;
        }
    } elif (isCollOptionalType(K)) ${
        if (stored.hasValue() != query.hasValue()) { return false; }
        if (!stored.hasValue()) { return true; }
        return keysEqual[$(collOptionalElemType(K))](stored.value(), query.value());
    } elif (isCollResultType(K)) ${
        if (stored.isOk() != query.isOk() || stored.isErr() != query.isErr()) { return false; }
        if (stored.isOk()) { return keysEqual[$(collResultOkType(K))](stored.value(), query.value()); }
        if (stored.isErr()) { return keysEqual[$(collResultErrType(K))](stored.error(), query.error()); }
        return true;
    } else ${
        return stored == query;
    }
}

// Total-order comparison for BTree keys (normalizes IEEE-754 NaN to sort greater than all finite/inf values).
template[K: type] where (hasLt(K))
#[inline("always")]
private func btreeKeyLess(a: &const K, b: &const K) -> bool {
    comptime if (K == f32 || K == f64) ${
        if (a != a) { return false; }
        if (b != b) { return true; }
        return a < b;
    } else ${
        return a < b;
    }
}

template[T: type]
private func maxElemsForType() -> usize {
    comptime const elemSize = typeInfo(T).size.value();
    return if (elemSize == 0) cast[usize](isize.MAX) else (cast[usize](isize.MAX) / elemSize);
}

template[T: type]
private func nextGrowCapacityFor(current: usize, required: usize) -> usize {
    const maxElems = maxElemsForType[T]();
    if (required > maxElems) {
        trapCapacityOverflow();
    }
    var cap: usize = current;
    if (cap == 0) {
        cap = 4;
    }
    while (cap < required) {
        if (cap > (maxElems >> 1)) {
            return required;
        }
        cap = cap * 2;
    }
    return cap;
}

template[T: type]
private func checkedRequiredCapFor(currentLen: usize, additional: usize) -> usize {
    const maxElems = maxElemsForType[T]();
    const reqOpt = currentLen.checkedAdd(additional);
    if (!reqOpt.hasValue() || reqOpt.value() > maxElems) {
        trapCapacityOverflow();
    }
    return reqOpt.value();
}

private comptime const CtrlEmpty: u8 = 0;
private comptime const CtrlTombstone: u8 = 0xFF;

#[inline("always")]
private func hashToH2(h: u64) -> u8 {
    const tag = cast[u8]((h >> 57) & 0x7F);
    return tag + 1; // Always in [1..128], distinct from CtrlEmpty (0) and CtrlTombstone (0xFF).
}

private func bucketCountForEntries(entryCap: usize) -> usize {
    if (entryCap == 0) {
        return 0;
    }
    comptime const usizeBytes = typeInfo(usize).size.value();
    const maxBuckets = cast[usize](isize.MAX) / usizeBytes;
    var cap: usize = 8;
    while (cap - (cap >> 2) < entryCap) {
        if (cap > (maxBuckets >> 1)) {
            trapCapacityOverflow();
        }
        cap = cap << 1;
    }
    return cap;
}

// H2-tagged open-addressing hash index mapping hashes to dense entry indices.
// Separate 1-byte `ctrl` array packs 64 probes per cache line and filters 99%+ of secondary cache misses.
#[noncopyable]
private struct HashIndex {
    private var ctrl: mut_slice[u8];
    private var slots: mut_slice[usize];
    private var used: usize;

    public func __construct__(&self) -> void {
        self.ctrl = allocBuffer[u8](0);
        self.slots = allocBuffer[usize](0);
        self.used = 0;
    }

    public func __move_assign__(&self, other: &Self) -> void {
        self.takeFrom(other);
    }

    public func __deinit__(&self) -> void {
        if (self.ctrl.len() > 0) {
            freeBuffer[u8](self.ctrl);
            self.ctrl = allocBuffer[u8](0);
        }
        if (self.slots.len() > 0) {
            freeBuffer[usize](self.slots);
            self.slots = allocBuffer[usize](0);
        }
        self.used = 0;
    }

    #[inline("always")]
    public func bucketCount(&const self) -> usize {
        return self.ctrl.len();
    }

    #[inline("always")]
    public func needsRehash(&const self) -> bool {
        const n = self.ctrl.len();
        if (n == 0) {
            return true;
        }
        return self.used >= n - (n >> 2);
    }

    #[inline("always")]
    public func ctrlAt(&const self, pos: usize) -> u8 {
        return self.ctrl[pos];
    }

    #[inline("always")]
    public func slotAt(&const self, pos: usize) -> usize {
        return self.slots[pos];
    }

    #[inline("always")]
    public func setBucket(&self, pos: usize, tag: u8, slotIdx: usize, wasEmpty: bool) -> void {
        self.ctrl[pos] = tag;
        self.slots[pos] = slotIdx;
        if (wasEmpty) {
            self.used += 1;
        }
    }

    #[inline("always")]
    public func markTombstone(&self, pos: usize) -> void {
        self.ctrl[pos] = CtrlTombstone;
    }

    public func clear(&self) -> void {
        const n = self.ctrl.len();
        if (n > 0) {
            writeBytes(self.ctrl.asMutPtr(), CtrlEmpty, n);
        }
        self.used = 0;
    }

    public func resetWithBucketCount(&self, bucketCount: usize) -> void {
        if (self.ctrl.len() != bucketCount) {
            if (self.ctrl.len() > 0) {
                freeBuffer[u8](self.ctrl);
            }
            if (self.slots.len() > 0) {
                freeBuffer[usize](self.slots);
            }
            self.ctrl = allocBuffer[u8](bucketCount);
            self.slots = allocBuffer[usize](bucketCount);
        }
        if (bucketCount > 0) {
            writeBytes(self.ctrl.asMutPtr(), CtrlEmpty, bucketCount);
        }
        self.used = 0;
    }

    // Fast insert when caller guarantees key is not already present (stops at first empty OR tombstone).
    public func insertUnchecked(&self, hash: u64, slotIdx: usize) -> void {
        const mask = self.ctrl.len() - 1;
        const tag = hashToH2(hash);
        var pos = cast[usize](hash) & mask;
        while (true) {
            const c = self.ctrl[pos];
            if (c == CtrlEmpty || c == CtrlTombstone) {
                self.ctrl[pos] = tag;
                self.slots[pos] = slotIdx;
                if (c == CtrlEmpty) {
                    self.used += 1;
                }
                return;
            }
            pos = (pos + 1) & mask;
        }
    }

    public func takeFrom(&self, other: &Self) -> void {
        if (addrOf(self) == addrOf(other)) {
            return;
        }
        if (self.ctrl.len() > 0) {
            freeBuffer[u8](self.ctrl);
        }
        if (self.slots.len() > 0) {
            freeBuffer[usize](self.slots);
        }
        self.ctrl = other.ctrl;
        self.slots = other.slots;
        self.used = other.used;
        other.ctrl = allocBuffer[u8](0);
        other.slots = allocBuffer[usize](0);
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

    private func __construct__(&self, capacity: usize) -> void {
        self.buf = allocBuffer[T](capacity);
        self.count = 0;
    }

    public func __move_assign__(&self, other: &Self) -> void {
        self.takeFrom(other);
    }

    public static func withCapacity(capacity: usize) -> Self {
        return Self(capacity);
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
        if (self.buf.len() > 0) {
            freeBuffer[T](self.buf);
        }
        self.buf = other.buf;
        self.count = other.count;
        other.buf = allocBuffer[T](0);
        other.count = 0;
    }

    private func reallocateTo(&self, newCap: usize) -> void {
        if (newCap == 0) {
            if (self.buf.len() > 0) {
                freeBuffer[T](self.buf);
            }
            self.buf = allocBuffer[T](0);
            return;
        }
        const newBuf = allocBuffer[T](newCap);
        const dstBase = newBuf.asMutPtr();
        if (self.count > 0) {
            comptime if (isUnmanaged(T)) ${
                copyNonOverlapping[T](dstBase, self.buf.asPtr(), self.count);
            } else ${
                for (var i: usize = 0; i < self.count; i += 1) {
                    var moved = __ink_take_buffer_element[T](self.buf, i);
                    _ = new[dstBase.add(cast[isize](i))] T(move(moved));
                }
            }
        }
        if (self.buf.len() > 0) {
            freeBuffer[T](self.buf);
        }
        self.buf = newBuf;
    }

    public func reserveAdditional(&self, additional: usize) -> void {
        const required = checkedRequiredCapFor[T](self.count, additional);
        if (required <= self.buf.len()) {
            return;
        }
        self.reallocateTo(nextGrowCapacityFor[T](self.buf.len(), required));
    }

    public func shrinkToFit(&self) -> void {
        if (self.buf.len() == self.count) {
            return;
        }
        self.reallocateTo(self.count);
    }

    public func clear(&self) -> void {
        comptime if (!isUnmanaged(T)) ${
            const base = self.buf.asMutPtr();
            var i = self.count;
            while (i > 0) {
                i -= 1;
                base.add(cast[isize](i))->__deinit__();
            }
        }
        self.count = 0;
    }

    public func truncate(&self, newLen: usize) -> void {
        if (newLen >= self.count) {
            return;
        }
        comptime if (!isUnmanaged(T)) ${
            const base = self.buf.asMutPtr();
            var i = self.count;
            while (i > newLen) {
                i -= 1;
                base.add(cast[isize](i))->__deinit__();
            }
        }
        self.count = newLen;
    }

    public func __deinit__(&self) -> void {
        self.clear();
        if (self.buf.len() > 0) {
            freeBuffer[T](self.buf);
            self.buf = allocBuffer[T](0);
        }
    }

    #[inline("always")]
    public func push(&self, value: T) -> void {
        if (self.count == self.buf.len()) {
            self.reserveAdditional(1);
        }
        const slot = self.buf.asMutPtr().add(cast[isize](self.count));
        _ = new[slot] T(move(value));
        self.count += 1;
    }

    public func rawMutPtr(&self) -> *T {
        return self.buf.asMutPtr();
    }

    public func drainFrom(&self, other: &Self) -> void {
        if (addrOf(self) == addrOf(other) || other.count == 0) {
            return;
        }
        const n = other.count;
        self.reserveAdditional(n);
        const dstBase = self.buf.asMutPtr().add(cast[isize](self.count));
        comptime if (isUnmanaged(T)) ${
            copyNonOverlapping[T](dstBase, other.buf.asPtr(), n);
        } else ${
            for (var i: usize = 0; i < n; i += 1) {
                var moved = __ink_take_buffer_element[T](other.buf, i);
                _ = new[dstBase.add(cast[isize](i))] T(move(moved));
            }
        }
        self.count += n;
        other.count = 0;
    }

    public func insert(&self, i: usize, value: T) -> void {
        if (i > self.count) {
            trapBoundsCheck();
        }
        if (self.count == self.buf.len()) {
            self.reserveAdditional(1);
        }
        const base = self.buf.asMutPtr();
        const tail = self.count - i;
        if (tail > 0) {
            comptime if (isUnmanaged(T)) ${
                copyOverlapping[T](base.add(cast[isize](i + 1)), ptrCast[*const T](base.add(cast[isize](i))), tail);
            } else ${
                var k = self.count;
                while (k > i) {
                    var moved = __ink_take_buffer_element[T](self.buf, k - 1);
                    _ = new[base.add(cast[isize](k))] T(move(moved));
                    k -= 1;
                }
            }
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
        const tail = self.count - i - 1;
        if (tail > 0) {
            comptime if (isUnmanaged(T)) ${
                copyOverlapping[T](base.add(cast[isize](i)), ptrCast[*const T](base.add(cast[isize](i + 1))), tail);
            } else ${
                var k = i;
                while (k + 1 < self.count) {
                    var moved = __ink_take_buffer_element[T](self.buf, k + 1);
                    _ = new[base.add(cast[isize](k))] T(move(moved));
                    k += 1;
                }
            }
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

    #[inline("always")]
    public func dropHole(&self, index: usize) -> void {
        comptime if (!isUnmanaged(T)) ${
            self.buf.asMutPtr().add(cast[isize](index))->__deinit__();
        } else ${
            _ = index;
        }
    }

    #[inline("always")]
    public func moveIntoHole(&self, src: usize, dst: usize) -> void {
        comptime if (isUnmanaged(T)) ${
            self.buf.getUnchecked(dst) = self.buf.getUnchecked(src);
        } else ${
            var moved = __ink_take_buffer_element[T](self.buf, src);
            const slot = self.buf.asMutPtr().add(cast[isize](dst));
            _ = new[slot] T(move(moved));
        }
    }

    public func setCount(&self, newCount: usize) -> void {
        self.count = newCount;
    }

    public func takeAt(&self, i: usize) -> T {
        return __ink_take_buffer_element[T](self.buf, i);
    }

    public func clearFrom(&self, start: usize) -> void {
        comptime if (!isUnmanaged(T)) ${
            const base = self.buf.asMutPtr();
            var i = self.count;
            while (i > start) {
                i -= 1;
                base.add(cast[isize](i))->__deinit__();
            }
        }
        self.count = 0;
    }
}

template[T: type] where (isMovable(T))
#[noncopyable]
private struct ListIntoIter {
    private var storage: BufferPrefix[T];
    private var pos: usize;

    public func __construct__(&self, storage: BufferPrefix[T]) -> void {
        self.storage = move(storage);
        self.pos = 0;
    }

    public func __next__(&self) -> optional[T] {
        if (self.pos >= self.storage.len()) {
            return optional[T]();
        }
        const cur = self.pos;
        self.pos += 1;
        return optional[T](self.storage.takeAt(cur));
    }

    public func __deinit__(&self) -> void {
        self.storage.clearFrom(self.pos);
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
        out.storage = BufferPrefix[T].withCapacity(capacity);
        return out;
    }

    comptime if (isCopyConstructible(T)) ${
        public static func fromSlice(src: slice[T]) -> Self {
            const n = src.len();
            var out = Self.withCapacity(n);
            if (n > 0) {
                comptime if (isUnmanaged(T)) ${
                    copyNonOverlapping[T](out.storage.rawMutPtr(), src.asPtr(), n);
                    out.storage.setCount(n);
                } else ${
                    for (var i: usize = 0; i < n; i += 1) {
                        out.push(src.getUnchecked(i));
                    }
                }
            }
            return out;
        }

        public static func repeat(value: &const T, count: usize) -> Self {
            var out = Self.withCapacity(count);
            if (count > 0) {
                comptime if (T == u8 || T == i8) ${
                    if (!isComptime()) {
                        writeBytes(ptrCast[*u8](out.storage.rawMutPtr()), cast[u8](value), count);
                        out.storage.setCount(count);
                        return out;
                    }
                }
                for (var i: usize = 0; i < count; i += 1) {
                    out.push(value);
                }
            }
            return out;
        }

        public func extendFromSlice(&self, src: slice[T]) -> void {
            const n = src.len();
            if (n == 0) {
                return;
            }
            const curLen = self.len();
            if (curLen > 0) {
                comptime const elemSize = typeInfo(T).size.value();
                const selfStart = ptrAddr(self.storage.asSlice().asPtr());
                const selfEnd = selfStart + curLen * elemSize;
                const srcStart = ptrAddr(src.asPtr());
                if (srcStart >= selfStart && srcStart < selfEnd) {
                    const offset = (srcStart - selfStart) / elemSize;
                    self.reserve(n);
                    comptime if (isUnmanaged(T)) ${
                        const base = self.storage.rawMutPtr();
                        copyNonOverlapping[T](base.add(cast[isize](curLen)), ptrCast[*const T](base.add(cast[isize](offset))), n);
                        self.storage.setCount(curLen + n);
                    } else ${
                        for (var i: usize = 0; i < n; i += 1) {
                            self.push(self.storage.get(offset + i));
                        }
                    }
                    return;
                }
            }
            self.reserve(n);
            comptime if (isUnmanaged(T)) ${
                copyNonOverlapping[T](self.storage.rawMutPtr().add(cast[isize](curLen)), src.asPtr(), n);
                self.storage.setCount(curLen + n);
            } else ${
                for (var i: usize = 0; i < n; i += 1) {
                    self.push(src.getUnchecked(i));
                }
            }
        }

        public func resize(&self, newLen: usize, fill: &const T) -> void {
            if (newLen < self.len()) {
                self.truncate(newLen);
                return;
            }
            const curLen = self.len();
            const extra = newLen - curLen;
            if (extra == 0) {
                return;
            }
            self.reserve(extra);
            comptime if (T == u8 || T == i8) ${
                if (!isComptime()) {
                    writeBytes(ptrCast[*u8](self.storage.rawMutPtr().add(cast[isize](curLen))), cast[u8](fill), extra);
                    self.storage.setCount(newLen);
                    return;
                }
            }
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

    public func reserve(&self, additional: usize) -> void {
        self.storage.reserveAdditional(additional);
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

    #[inline("always")]
    public func __getitem__(&const self, i: usize) -> &const T {
        if (i >= self.storage.len()) {
            trapBoundsCheck();
        }
        return self.storage.get(i);
    }

    #[inline("always")]
    public func __getitem__(&self, i: usize) -> &T {
        if (i >= self.storage.len()) {
            trapBoundsCheck();
        }
        return self.storage.getMut(i);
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
        self.storage.drainFrom(other.storage);
    }

    public func swapAt(&self, a: usize, b: usize) -> void {
        const n = self.len();
        if (a >= n || b >= n) {
            trapBoundsCheck();
        }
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
            if (self.len() > 1) {
                algoSort[T](self.asMutSlice());
            }
        }

        public func stableSort(&self) -> void {
            if (self.len() > 1) {
                algoStableSort[T](self.asMutSlice());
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

    comptime if (!typeInfo(T).isComptimeOnly) ${
        comptime if (isCopyConstructible(T)) ${
            public func iter(&const self) -> Iter[T] {
                return self.asSlice().iter();
            }
        }

        public func iterRef(&const self) -> Iter[*const T] {
            return self.asSlice().iterRef();
        }

        public func iterMut(&self) -> Iter[*T] {
            return self.asMutSlice().iterMut();
        }

        public func intoIter(self) -> Iter[T] {
            var owned = move(self);
            var moved = BufferPrefix[T]();
            moved.takeFrom(owned.storage);
            return iterFrom[ListIntoIter[T], T](ListIntoIter[T](move(moved)));
        }

        public func stableSortBy(&self, cmp: func(&const T, &const T) -> Ordering) -> void {
            if (self.len() > 1) {
                algoStableSortBy[T](self.asMutSlice(), move(cmp));
            }
        }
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
        const n = self.len();
        var w: usize = 0;
        for (var r: usize = 0; r < n; r += 1) {
            if (pred(self.storage.get(r))) {
                if (w != r) {
                    self.storage.moveIntoHole(r, w);
                }
                w += 1;
            } else {
                self.storage.dropHole(r);
            }
        }
        self.storage.setCount(w);
    }

    public func sortBy(&self, cmp: func(&const T, &const T) -> Ordering) -> void {
        if (self.len() > 1) {
            algoSortBy[T](self.asMutSlice(), move(cmp));
        }
    }
}

// ============================================================================
// Map[K, V] & Iterators — Open-addressing hash index over optional entry slots with SipHash-1-3
// ============================================================================

// Field declaration order guarantees reverse-field drop destroys `val` before `key`.
template[K: type, V: type]
public struct MapEntry {
    public var key: K;
    var val: V;
    var hash: u64;

    comptime if (isMovable(K) && isMovable(V)) ${
        public func __construct__(&self, key: K, value: V, hash: u64 = 0) -> void {
            self.key = move(key);
            self.val = move(value);
            self.hash = hash;
        }
    }

    public func value(&const self) -> &const V {
        return self.val;
    }

    public func valueMut(&self) -> &V {
        return self.val;
    }

    comptime if (isMovable(V)) ${
        #[allow(manual_move)]
        public func intoValue(self) -> V {
            var owned = ManuallyDrop[Self](move(self));
            var out = move(owned.getMut().val);
            comptime if (!isUnmanaged(K)) ${
                owned.getMut().key.__deinit__();
            }
            return out;
        }
    }

    comptime if (isMovable(K) && isMovable(V)) ${
        #[allow(manual_move)]
        public func intoPair(self) -> tuple[K, V] {
            var owned = ManuallyDrop[Self](move(self));
            var k = move(owned.getMut().key);
            var v = move(owned.getMut().val);
            return (move(k), move(v));
        }
    }
}

template[K: type, V: type] where (isMovable(K) && isMovable(V))
#[noncopyable]
private struct MapIntoIter {
    private var entries: ListIntoIter[optional[MapEntry[K, V]]];

    public func __construct__(&self, entries: ListIntoIter[optional[MapEntry[K, V]]]) -> void {
        self.entries = move(entries);
    }

    public func __next__(&self) -> optional[tuple[K, V]] {
        while (true) {
            var slot = self.entries.__next__();
            if (!slot.hasValue()) {
                return optional[tuple[K, V]]();
            }
            var entryOpt = slot.take();
            if (entryOpt.hasValue()) {
                return optional[tuple[K, V]](entryOpt.take().intoPair());
            }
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
            const slot: &const optional[MapEntry[K, V]] = self.entries.getUnchecked(i);
            if (slot.hasValue()) {
                const entry = slot.asPtr();
                return optional[tuple[K, V]]((entry->key, entry->val));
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
            const slot: &const optional[MapEntry[K, V]] = self.entries.getUnchecked(i);
            if (slot.hasValue()) {
                return slot.asPtr();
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
            const slot: &optional[MapEntry[K, V]] = self.entries.getUnchecked(i);
            if (slot.hasValue()) {
                return slot.asMutPtr();
            }
        }
        return nullptr;
    }
}

template[K: type, V: type] where (isMovable(K) && isMovable(V) && hasEq(K))
#[noncopyable]
public struct Map {
    private var entries: BufferPrefix[optional[MapEntry[K, V]]];
    private var liveCount: usize;
    comptime if (isHashable[K]()) ${
        private var index: HashIndex;
        private var hashK0: u64;
        private var hashK1: u64;
    }

    public func __construct__(&self) -> void {
        self.entries = BufferPrefix[optional[MapEntry[K, V]]]();
        self.liveCount = 0;
        comptime if (isHashable[K]()) ${
            self.index = HashIndex();
            self.hashK0 = 0x0706050403020100;
            self.hashK1 = 0x0F0E0D0C0B0A0908;
        }
    }

    public func __move_assign__(&self, other: &Self) -> void {
        if (addrOf(self) == addrOf(other)) {
            return;
        }
        self.entries.takeFrom(other.entries);
        self.liveCount = other.liveCount;
        other.liveCount = 0;
        comptime if (isHashable[K]()) ${
            self.index.takeFrom(other.index);
            self.hashK0 = other.hashK0;
            self.hashK1 = other.hashK1;
        }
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

    public static func withHashKeys(k0: u64, k1: u64, capacity: usize = 0) -> Self {
        var m = Self.withCapacity(capacity);
        comptime if (isHashable[K]()) ${
            m.hashK0 = k0;
            m.hashK1 = k1;
        } else ${
            _ = k0;
            _ = k1;
        }
        return m;
    }

    public static func withRandomState(capacity: usize = 0) -> Self {
        const (k0, k1) = randomHashKeys();
        return Self.withHashKeys(k0, k1, capacity);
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

    func rawEntriesSlice(&const self) -> slice[optional[MapEntry[K, V]]] {
        return self.entries.asSlice();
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
        #[inline("always")]
        private func hashKey(&const self, key: &const K) -> u64 {
            return hashValueFastWithKeys[K](key, self.hashK0, self.hashK1);
        }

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
            const tag = hashToH2(h);
            var pos = cast[usize](h) & mask;
            while (true) {
                const c = self.index.ctrlAt(pos);
                if (c == CtrlEmpty) {
                    return optional[tuple[usize, usize]]();
                }
                if (c == tag) {
                    const slotIdx = self.index.slotAt(pos);
                    const entryPtr = self.entries.get(slotIdx).asPtr();
                    if (entryPtr != nullptr && entryPtr->hash == h && keysEqual[K](entryPtr->key, key)) {
                        return optional[tuple[usize, usize]]((pos, slotIdx));
                    }
                }
                pos = (pos + 1) & mask;
            }
        }

        // Single-probe lookup that returns either (true, bucketPos, slotIdx) on hit,
        // or (false, insertBucketPos, wasEmpty ? 1 : 0) on miss when table has capacity.
        private func probeForInsert(&const self, key: &const K, h: u64) -> tuple[bool, usize, usize] {
            const bucketCount = self.index.bucketCount();
            const mask = bucketCount - 1;
            const tag = hashToH2(h);
            var pos = cast[usize](h) & mask;
            var firstTomb: usize = bucketCount;
            while (true) {
                const c = self.index.ctrlAt(pos);
                if (c == CtrlEmpty) {
                    if (firstTomb < bucketCount) {
                        return (false, firstTomb, cast[usize](0));
                    }
                    return (false, pos, cast[usize](1));
                }
                if (c == CtrlTombstone) {
                    if (firstTomb == bucketCount) {
                        firstTomb = pos;
                    }
                } elif (c == tag) {
                    const slotIdx = self.index.slotAt(pos);
                    const entryPtr = self.entries.get(slotIdx).asPtr();
                    if (entryPtr != nullptr && entryPtr->hash == h && keysEqual[K](entryPtr->key, key)) {
                        return (true, pos, slotIdx);
                    }
                }
                pos = (pos + 1) & mask;
            }
        }

        func insertWithKnownHash(&self, key: K, value: V, h: u64) -> optional[V] {
            if (self.index.bucketCount() > 0) {
                const (found, pos, info) = self.probeForInsert(key, h);
                if (found) {
                    var old = move(value);
                    swap(self.entries.getMut(info).asMutPtr()->val, old);
                    return optional[V](move(old));
                }
                if (self.entries.len() < self.entries.capacity() && !self.index.needsRehash()) {
                    const slotIdx = self.entries.len();
                    self.entries.push(optional[MapEntry[K, V]](MapEntry[K, V](move(key), move(value), h)));
                    self.liveCount += 1;
                    self.index.setBucket(pos, hashToH2(h), slotIdx, info != 0);
                    return optional[V]();
                }
            }
            self.prepareInsert();
            const slotIdx = self.entries.len();
            self.entries.push(optional[MapEntry[K, V]](MapEntry[K, V](move(key), move(value), h)));
            self.liveCount += 1;
            self.index.insertUnchecked(h, slotIdx);
            return optional[V]();
        }
    }

    private func findSlot(&const self, key: &const K) -> optional[usize] {
        comptime if (isHashable[K]()) ${
            if (self.liveCount == 0) {
                return optional[usize]();
            }
            const h = self.hashKey(key);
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

    public func reserve(&self, additional: usize) -> void {
        if (additional == 0) {
            return;
        }
        const neededEntries = checkedRequiredCapFor[optional[MapEntry[K, V]]](self.liveCount, additional);
        if (neededEntries <= self.entries.capacity()) {
            if (self.entries.capacity() - self.entries.len() < additional && self.liveCount < self.entries.len()) {
                self.compactEntries();
                comptime if (isHashable[K]()) ${
                    const needed = bucketCountForEntries(self.entries.capacity());
                    var target = self.index.bucketCount();
                    if (needed > target) {
                        target = needed;
                    }
                    self.rebuildIndex(target);
                }
            }
            return;
        }
        if (self.liveCount < self.entries.len()) {
            self.compactEntries();
            self.entries.reserveAdditional(additional);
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
        self.entries.reserveAdditional(additional);
        comptime if (isHashable[K]()) ${
            const needed = bucketCountForEntries(self.entries.capacity());
            if (needed > self.index.bucketCount()) {
                self.rebuildIndex(needed);
            }
        }
    }

    public func shrinkToFit(&self) -> void {
        if (self.liveCount < self.entries.len()) {
            self.compactEntries();
        }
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

    public func get(&const self, key: &const K) -> *const V {
        const idx = self.findSlot(key);
        if (!idx.hasValue()) {
            return nullptr;
        }
        return &self.entries.get(idx.value()).asPtr()->val;
    }

    public func getMut(&self, key: &const K) -> *V {
        const idx = self.findSlot(key);
        if (!idx.hasValue()) {
            return nullptr;
        }
        return &self.entries.getMut(idx.value()).asMutPtr()->val;
    }

    private func prepareInsert(&self) -> void {
        const cap = self.entries.capacity();
        if (self.entries.len() == cap) {
            // Only compact in place if >= 25% of entries are dead; otherwise grow geometrically to avoid O(N^2) thrashing.
            if (cap > 0 && self.liveCount <= cap - (cap >> 2)) {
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
            self.entries.reserveAdditional(1);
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
            const h = self.hashKey(key);
            return self.insertWithKnownHash(move(key), move(value), h);
        } else ${
            const idx = self.findSlot(key);
            if (idx.hasValue()) {
                var old = move(value);
                swap(self.entries.getMut(idx.value()).asMutPtr()->val, old);
                return optional[V](move(old));
            }
            self.prepareInsert();
            self.entries.push(optional[MapEntry[K, V]](MapEntry[K, V](move(key), move(value), 0)));
            self.liveCount += 1;
            return optional[V]();
        }
    }

    public func getOrInsert(&self, key: K, defaultValue: V) -> &V {
        comptime if (isHashable[K]()) ${
            const h = self.hashKey(key);
            if (self.index.bucketCount() > 0) {
                const (found, pos, info) = self.probeForInsert(key, h);
                if (found) {
                    return self.entries.getMut(info).asMutPtr()->val;
                }
                if (self.entries.len() < self.entries.capacity() && !self.index.needsRehash()) {
                    const slotIdx = self.entries.len();
                    self.entries.push(optional[MapEntry[K, V]](MapEntry[K, V](move(key), move(defaultValue), h)));
                    self.liveCount += 1;
                    self.index.setBucket(pos, hashToH2(h), slotIdx, info != 0);
                    return self.entries.getMut(slotIdx).asMutPtr()->val;
                }
            }
            self.prepareInsert();
            const slotIdx = self.entries.len();
            self.entries.push(optional[MapEntry[K, V]](MapEntry[K, V](move(key), move(defaultValue), h)));
            self.liveCount += 1;
            self.index.insertUnchecked(h, slotIdx);
            return self.entries.getMut(slotIdx).asMutPtr()->val;
        } else ${
            const existing = self.findSlot(key);
            if (existing.hasValue()) {
                return self.entries.getMut(existing.value()).asMutPtr()->val;
            }
            self.prepareInsert();
            const slotIdx = self.entries.len();
            self.entries.push(optional[MapEntry[K, V]](MapEntry[K, V](move(key), move(defaultValue), 0)));
            self.liveCount += 1;
            return self.entries.getMut(slotIdx).asMutPtr()->val;
        }
    }

    public func remove(&self, key: &const K) -> optional[V] {
        comptime if (isHashable[K]()) ${
            if (self.liveCount == 0) {
                return optional[V]();
            }
            const h = self.hashKey(key);
            const hit = self.findBucketAndSlot(key, h);
            if (!hit.hasValue()) {
                return optional[V]();
            }
            const (bucketPos, slotIdx) = hit.value();
            self.index.markTombstone(bucketPos);
            var removed = self.entries.getMut(slotIdx).take();
            self.liveCount -= 1;
            if (self.liveCount == 0) {
                self.entries.clear();
                if (self.index.bucketCount() <= 64) {
                    self.index.clear();
                }
            }
            return optional[V](move(removed).intoValue());
        } else ${
            const idx = self.findSlot(key);
            if (!idx.hasValue()) {
                return optional[V]();
            }
            var removed = self.entries.getMut(idx.value()).take();
            self.liveCount -= 1;
            if (self.liveCount == 0) {
                self.entries.clear();
            }
            return optional[V](move(removed).intoValue());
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
                if (entryPtr != nullptr && entryPtr->val == value) {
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
                if (entryPtr == nullptr) {
                    continue;
                }
                const otherVal = other.get(entryPtr->key);
                if (otherVal == nullptr || !(*otherVal == entryPtr->val)) {
                    return false;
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
                    out.push(entryPtr->val);
                }
            }
            return out;
        }
    }

    func hashKey0(&const self) -> u64 {
        comptime if (isHashable[K]()) ${
            return self.hashK0;
        } else ${
            return 0x0706050403020100;
        }
    }

    func hashKey1(&const self) -> u64 {
        comptime if (isHashable[K]()) ${
            return self.hashK1;
        } else ${
            return 0x0F0E0D0C0B0A0908;
        }
    }

    comptime if (isCopyConstructible(K) && isCopyConstructible(V)) ${
        public func clone(&const self) -> Self {
            var out = Self.withHashKeys(self.hashKey0(), self.hashKey1(), self.liveCount);
            const n = self.entries.len();
            for (var i: usize = 0; i < n; i += 1) {
                const entryPtr = self.entries.get(i).asPtr();
                if (entryPtr != nullptr) {
                    comptime if (isHashable[K]()) ${
                        const slotIdx = out.entries.len();
                        out.entries.push(optional[MapEntry[K, V]](MapEntry[K, V](entryPtr->key, entryPtr->val, entryPtr->hash)));
                        out.liveCount += 1;
                        out.index.insertUnchecked(entryPtr->hash, slotIdx);
                    } else ${
                        out.entries.push(optional[MapEntry[K, V]](MapEntry[K, V](entryPtr->key, entryPtr->val, 0)));
                        out.liveCount += 1;
                    }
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

    comptime if (!typeInfo(K).isComptimeOnly && !typeInfo(V).isComptimeOnly) ${
        comptime if (isCopyConstructible(K) && isCopyConstructible(V)) ${
            public func iter(&const self) -> Iter[tuple[K, V]] {
                return iterFrom[MapIterator[K, V], tuple[K, V]](self.__iter__());
            }
        }

        public func iterRef(&const self) -> Iter[*const MapEntry[K, V]] {
            return iterFromRef[MapRefIterator[K, V], MapEntry[K, V]](self.__iter_ref__());
        }

        public func iterMut(&self) -> Iter[*MapEntry[K, V]] {
            return iterFromMut[MapMutIterator[K, V], MapEntry[K, V]](self.__iter_mut__());
        }

        comptime if (isCopyConstructible(K)) ${
            public func keysIter(&const self) -> Iter[K] {
                return self.iterRef().map[K](lambda(e: *const MapEntry[K, V]) -> K => e->key);
            }
        }

        comptime if (isCopyConstructible(V)) ${
            public func valuesIter(&const self) -> Iter[V] {
                return self.iterRef().map[V](lambda(e: *const MapEntry[K, V]) -> V => e->value());
            }
        }

        public func keysIterRef(&const self) -> Iter[*const K] {
            return self.iterRef().map[*const K](lambda(e: *const MapEntry[K, V]) -> *const K => &e->key);
        }

        public func valuesIterRef(&const self) -> Iter[*const V] {
            return self.iterRef().map[*const V](lambda(e: *const MapEntry[K, V]) -> *const V => &e->value());
        }

        public func intoIter(self) -> Iter[tuple[K, V]] {
            var owned = move(self);
            var moved = BufferPrefix[optional[MapEntry[K, V]]]();
            moved.takeFrom(owned.entries);
            owned.liveCount = 0;
            return iterFrom[MapIntoIter[K, V], tuple[K, V]](MapIntoIter[K, V](ListIntoIter[optional[MapEntry[K, V]]](move(moved))));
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
        swap(out, self);
        return out;
    }
}

template[K: type, V: type] where (isMovable(K) && isMovable(V) && hasEq(K) && !typeInfo(K).isComptimeOnly && !typeInfo(V).isComptimeOnly)
extend Map[K, V] {
    public func getOrInsertWith(&self, key: K, makeDefault: func() -> V) -> &V {
        comptime if (isHashable[K]()) ${
            const h = self.hashKey(key);
            if (self.index.bucketCount() > 0) {
                const (found, pos, info) = self.probeForInsert(key, h);
                if (found) {
                    return self.entries.getMut(info).asMutPtr()->val;
                }
                if (self.entries.len() < self.entries.capacity() && !self.index.needsRehash()) {
                    const slotIdx = self.entries.len();
                    self.entries.push(optional[MapEntry[K, V]](MapEntry[K, V](move(key), makeDefault(), h)));
                    self.liveCount += 1;
                    self.index.setBucket(pos, hashToH2(h), slotIdx, info != 0);
                    return self.entries.getMut(slotIdx).asMutPtr()->val;
                }
            }
            self.prepareInsert();
            const slotIdx = self.entries.len();
            self.entries.push(optional[MapEntry[K, V]](MapEntry[K, V](move(key), makeDefault(), h)));
            self.liveCount += 1;
            self.index.insertUnchecked(h, slotIdx);
            return self.entries.getMut(slotIdx).asMutPtr()->val;
        } else ${
            const existing = self.findSlot(key);
            if (existing.hasValue()) {
                return self.entries.getMut(existing.value()).asMutPtr()->val;
            }
            self.prepareInsert();
            const slotIdx = self.entries.len();
            self.entries.push(optional[MapEntry[K, V]](MapEntry[K, V](move(key), makeDefault(), 0)));
            self.liveCount += 1;
            return self.entries.getMut(slotIdx).asMutPtr()->val;
        }
    }

    public func retain(&self, pred: func(&const K, &const V) -> bool) -> void {
        const n = self.entries.len();
        var w: usize = 0;
        for (var r: usize = 0; r < n; r += 1) {
            const entryPtr = self.entries.get(r).asPtr();
            if (entryPtr != nullptr && pred(entryPtr->key, entryPtr->val)) {
                if (w != r) {
                    self.entries.moveIntoHole(r, w);
                }
                w += 1;
            } else {
                self.entries.dropHole(r);
            }
        }
        if (w == n) {
            return;
        }
        self.entries.setCount(w);
        self.liveCount = w;
        comptime if (isHashable[K]()) ${
            if (self.index.bucketCount() > 0) {
                if (w == 0) {
                    self.index.clear();
                } else {
                    self.rebuildIndex(self.index.bucketCount());
                }
            }
        }
    }
}

// ============================================================================
// Set[T] & Iterators — Thin wrapper over Map[T, tuple[]]
// ============================================================================

template[T: type] where (isCopyConstructible(T))
public struct SetIterator {
    private var entries: slice[optional[MapEntry[T, tuple[]]]];
    private var index: usize;

    func __construct__(&self, entries: slice[optional[MapEntry[T, tuple[]]]]) -> void {
        self.entries = entries;
        self.index = 0;
    }

    public func __next__(&self) -> optional[T] {
        while (self.index < self.entries.len()) {
            const i = self.index;
            self.index += 1;
            const slot: &const optional[MapEntry[T, tuple[]]] = self.entries.getUnchecked(i);
            if (slot.hasValue()) {
                return optional[T](slot.asPtr()->key);
            }
        }
        return optional[T]();
    }
}

template[T: type]
public struct SetRefIterator {
    private var entries: slice[optional[MapEntry[T, tuple[]]]];
    private var index: usize;

    func __construct__(&self, entries: slice[optional[MapEntry[T, tuple[]]]]) -> void {
        self.entries = entries;
        self.index = 0;
    }

    public func __next__(&self) -> *const T {
        while (self.index < self.entries.len()) {
            const i = self.index;
            self.index += 1;
            const slot: &const optional[MapEntry[T, tuple[]]] = self.entries.getUnchecked(i);
            if (slot.hasValue()) {
                return &slot.asPtr()->key;
            }
        }
        return nullptr;
    }
}

template[T: type] where (isMovable(T) && hasEq(T))
#[noncopyable]
public struct Set {
    private var inner: Map[T, tuple[]];

    public func __construct__(&self) -> void {
        self.inner = Map[T, tuple[]]();
    }

    public static func withCapacity(capacity: usize) -> Self {
        var out = Self();
        out.inner = Map[T, tuple[]].withCapacity(capacity);
        return out;
    }

    public static func withHashKeys(k0: u64, k1: u64, capacity: usize = 0) -> Self {
        var out = Self();
        out.inner = Map[T, tuple[]].withHashKeys(k0, k1, capacity);
        return out;
    }

    public static func withRandomState(capacity: usize = 0) -> Self {
        var out = Self();
        out.inner = Map[T, tuple[]].withRandomState(capacity);
        return out;
    }

    public func len(&const self) -> usize {
        return self.inner.len();
    }

    public func isEmpty(&const self) -> bool {
        return self.inner.isEmpty();
    }

    public func capacity(&const self) -> usize {
        return self.inner.capacity();
    }

    public func reserve(&self, additional: usize) -> void {
        self.inner.reserve(additional);
    }

    public func shrinkToFit(&self) -> void {
        self.inner.shrinkToFit();
    }

    public func clear(&self) -> void {
        self.inner.clear();
    }

    public func insert(&self, item: T) -> bool {
        return !self.inner.insert(move(item), ()).hasValue();
    }

    public func remove(&self, item: &const T) -> bool {
        return self.inner.remove(item).hasValue();
    }

    public func __contains__(&const self, item: &const T) -> bool {
        return item in self.inner;
    }

    public func contains(&const self, item: &const T) -> bool {
        return item in self.inner;
    }

    public func isSubsetOf(&const self, other: &const Self) -> bool {
        if (self.len() > other.len()) {
            return false;
        }
        const entries = self.inner.rawEntriesSlice();
        for (var i: usize = 0; i < entries.len(); i += 1) {
            const slot: &const optional[MapEntry[T, tuple[]]] = entries.getUnchecked(i);
            if (slot.hasValue() && !(slot.value().key in other)) {
                return false;
            }
        }
        return true;
    }

    public func isSupersetOf(&const self, other: &const Self) -> bool {
        return other.isSubsetOf(self);
    }

    public func isDisjoint(&const self, other: &const Self) -> bool {
        if (self.len() > other.len()) {
            return other.isDisjoint(self);
        }
        const entries = self.inner.rawEntriesSlice();
        for (var i: usize = 0; i < entries.len(); i += 1) {
            const slot: &const optional[MapEntry[T, tuple[]]] = entries.getUnchecked(i);
            if (slot.hasValue() && (slot.value().key in other)) {
                return false;
            }
        }
        return true;
    }

    public func __eq__(&const self, other: &const Self) -> bool {
        return self.len() == other.len() && self.isSubsetOf(other);
    }

    comptime if (isCopyConstructible(T)) ${
        public func clone(&const self) -> Self {
            var out = Self();
            out.inner = self.inner.clone();
            return out;
        }

        public func unionWith(&const self, other: &const Self) -> Self {
            const cap = checkedRequiredCapFor[optional[MapEntry[T, tuple[]]]](self.len(), other.len());
            var out = Self.withHashKeys(self.inner.hashKey0(), self.inner.hashKey1(), cap);
            const a = self.inner.rawEntriesSlice();
            for (var i: usize = 0; i < a.len(); i += 1) {
                const slot: &const optional[MapEntry[T, tuple[]]] = a.getUnchecked(i);
                if (slot.hasValue()) {
                    comptime if (isHashable[T]()) ${
                        _ = out.inner.insertWithKnownHash(slot.value().key, (), slot.value().hash);
                    } else ${
                        _ = out.insert(slot.value().key);
                    }
                }
            }
            const sameKeys = self.inner.hashKey0() == other.inner.hashKey0() && self.inner.hashKey1() == other.inner.hashKey1();
            const b = other.inner.rawEntriesSlice();
            for (var i: usize = 0; i < b.len(); i += 1) {
                const slot: &const optional[MapEntry[T, tuple[]]] = b.getUnchecked(i);
                if (slot.hasValue()) {
                    comptime if (isHashable[T]()) ${
                        if (sameKeys) {
                            _ = out.inner.insertWithKnownHash(slot.value().key, (), slot.value().hash);
                        } else {
                            _ = out.insert(slot.value().key);
                        }
                    } else ${
                        _ = out.insert(slot.value().key);
                    }
                }
            }
            return out;
        }

        public func intersectionWith(&const self, other: &const Self) -> Self {
            var out = Self.withHashKeys(self.inner.hashKey0(), self.inner.hashKey1());
            if (self.len() <= other.len()) {
                const a = self.inner.rawEntriesSlice();
                for (var i: usize = 0; i < a.len(); i += 1) {
                    const slot: &const optional[MapEntry[T, tuple[]]] = a.getUnchecked(i);
                    if (slot.hasValue()) {
                        const item: &const T = slot.value().key;
                        if (item in other) {
                            _ = out.insert(item);
                        }
                    }
                }
            } else {
                const b = other.inner.rawEntriesSlice();
                for (var i: usize = 0; i < b.len(); i += 1) {
                    const slot: &const optional[MapEntry[T, tuple[]]] = b.getUnchecked(i);
                    if (slot.hasValue()) {
                        const item: &const T = slot.value().key;
                        if (item in self) {
                            _ = out.insert(item);
                        }
                    }
                }
            }
            return out;
        }

        public func differenceWith(&const self, other: &const Self) -> Self {
            var out = Self.withHashKeys(self.inner.hashKey0(), self.inner.hashKey1());
            const a = self.inner.rawEntriesSlice();
            for (var i: usize = 0; i < a.len(); i += 1) {
                const slot: &const optional[MapEntry[T, tuple[]]] = a.getUnchecked(i);
                if (slot.hasValue()) {
                    const item: &const T = slot.value().key;
                    if (!(item in other)) {
                        _ = out.insert(item);
                    }
                }
            }
            return out;
        }

        public func symmetricDifferenceWith(&const self, other: &const Self) -> Self {
            var out = Self.withHashKeys(self.inner.hashKey0(), self.inner.hashKey1());
            const a = self.inner.rawEntriesSlice();
            for (var i: usize = 0; i < a.len(); i += 1) {
                const slot: &const optional[MapEntry[T, tuple[]]] = a.getUnchecked(i);
                if (slot.hasValue()) {
                    const item: &const T = slot.value().key;
                    if (!(item in other)) {
                        _ = out.insert(item);
                    }
                }
            }
            const b = other.inner.rawEntriesSlice();
            for (var i: usize = 0; i < b.len(); i += 1) {
                const slot: &const optional[MapEntry[T, tuple[]]] = b.getUnchecked(i);
                if (slot.hasValue()) {
                    const item: &const T = slot.value().key;
                    if (!(item in self)) {
                        _ = out.insert(item);
                    }
                }
            }
            return out;
        }

        public func __iter__(&const self) -> SetIterator[T] {
            return SetIterator[T](self.inner.rawEntriesSlice());
        }
    }

    public func __iter_ref__(&const self) -> SetRefIterator[T] {
        return SetRefIterator[T](self.inner.rawEntriesSlice());
    }

    comptime if (!typeInfo(T).isComptimeOnly) ${
        comptime if (isCopyConstructible(T)) ${
            public func iter(&const self) -> Iter[T] {
                return iterFrom[SetIterator[T], T](self.__iter__());
            }
        }

        public func iterRef(&const self) -> Iter[*const T] {
            return iterFromRef[SetRefIterator[T], T](self.__iter_ref__());
        }

        public func intoIter(self) -> Iter[T] {
            var owned = move(self);
            var map = Map[T, tuple[]]();
            swap(map, owned.inner);
            return move(map).intoIter().map[T](lambda(kv: tuple[T, tuple[]]) -> T {
                var (k, _) = move(kv);
                return k;
            });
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
        swap(out, self);
        return out;
    }
}

template[T: type] where (isMovable(T) && hasEq(T) && !typeInfo(T).isComptimeOnly)
extend Set[T] {
    public func retain(&self, pred: func(&const T) -> bool) -> void {
        self.inner.retain(lambda[pred = move(pred)](k: &const T, _: &const tuple[]) -> bool {
            return pred(k);
        });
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

    private func __construct__(&self, capacity: usize) -> void {
        self.buf = allocBuffer[T](capacity);
        self.head = 0;
        self.count = 0;
    }

    public static func withCapacity(capacity: usize) -> Self {
        return Self(capacity);
    }

    public func __move_assign__(&self, other: &Self) -> void {
        if (addrOf(self) == addrOf(other)) {
            return;
        }
        self.clear();
        if (self.buf.len() > 0) {
            freeBuffer[T](self.buf);
        }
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

    public func reserve(&self, additional: usize) -> void {
        const required = checkedRequiredCapFor[T](self.count, additional);
        if (required <= self.buf.len()) {
            return;
        }
        const newCap = nextGrowCapacityFor[T](self.buf.len(), required);
        const newBuf = allocBuffer[T](newCap);
        const dstBase = newBuf.asMutPtr();
        if (self.count > 0) {
            const oldCap = self.buf.len();
            comptime if (isUnmanaged(T)) ${
                const firstLen = oldCap - self.head;
                if (self.count <= firstLen) {
                    copyNonOverlapping[T](dstBase, self.buf.asPtr().add(cast[isize](self.head)), self.count);
                } else {
                    copyNonOverlapping[T](dstBase, self.buf.asPtr().add(cast[isize](self.head)), firstLen);
                    copyNonOverlapping[T](dstBase.add(cast[isize](firstLen)), self.buf.asPtr(), self.count - firstLen);
                }
            } else ${
                for (var i: usize = 0; i < self.count; i += 1) {
                    const p = self.physIndex(i);
                    var moved = __ink_take_buffer_element[T](self.buf, p);
                    _ = new[dstBase.add(cast[isize](i))] T(move(moved));
                }
            }
        }
        if (self.buf.len() > 0) {
            freeBuffer[T](self.buf);
        }
        self.buf = newBuf;
        self.head = 0;
    }

    public func clear(&self) -> void {
        comptime if (!isUnmanaged(T)) ${
            const base = self.buf.asMutPtr();
            for (var i: usize = 0; i < self.count; i += 1) {
                const p = self.physIndex(i);
                base.add(cast[isize](p))->__deinit__();
            }
        }
        self.head = 0;
        self.count = 0;
    }

    public func __deinit__(&self) -> void {
        self.clear();
        if (self.buf.len() > 0) {
            freeBuffer[T](self.buf);
            self.buf = allocBuffer[T](0);
        }
    }

    public func pushBack(&self, value: T) -> void {
        if (self.count == self.buf.len()) {
            self.reserve(1);
        }
        const tail = self.physIndex(self.count);
        _ = new[self.buf.asMutPtr().add(cast[isize](tail))] T(move(value));
        self.count += 1;
    }

    public func pushFront(&self, value: T) -> void {
        if (self.count == self.buf.len()) {
            self.reserve(1);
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
            if (self.count > 0) {
                comptime if (isUnmanaged(T)) ${
                    const cap = self.buf.len();
                    const firstLen = cap - self.head;
                    const dst = out.buf.asMutPtr();
                    if (self.count <= firstLen) {
                        copyNonOverlapping[T](dst, self.buf.asPtr().add(cast[isize](self.head)), self.count);
                    } else {
                        copyNonOverlapping[T](dst, self.buf.asPtr().add(cast[isize](self.head)), firstLen);
                        copyNonOverlapping[T](dst.add(cast[isize](firstLen)), self.buf.asPtr(), self.count - firstLen);
                    }
                    out.count = self.count;
                } else ${
                    for (var i: usize = 0; i < self.count; i += 1) {
                        out.pushBack(self[i]);
                    }
                }
            }
            return out;
        }

        public func __iter__(&const self) -> DequeIterator[T] {
            return DequeIterator[T](self.buf, self.head, self.count);
        }
    }

    public func __iter_ref__(&const self) -> DequeRefIterator[T] {
        return DequeRefIterator[T](self.buf, self.head, self.count);
    }

    public func __iter_mut__(&self) -> DequeMutIterator[T] {
        return DequeMutIterator[T](self.buf, self.head, self.count);
    }

    comptime if (!typeInfo(T).isComptimeOnly) ${
        comptime if (isCopyConstructible(T)) ${
            public func iter(&const self) -> Iter[T] {
                return iterFrom[DequeIterator[T], T](self.__iter__());
            }
        }

        public func iterRef(&const self) -> Iter[*const T] {
            return iterFromRef[DequeRefIterator[T], T](self.__iter_ref__());
        }

        public func iterMut(&self) -> Iter[*T] {
            return iterFromMut[DequeMutIterator[T], T](self.__iter_mut__());
        }

        public func intoIter(self) -> Iter[T] {
            return Iter[T](lambda[cell = Cell[Deque[T]](move(self))]() -> optional[T] {
                return cell.asPtr()->popFront();
            });
        }
    }

    public static func __list_builder__(capacity: usize) -> Self {
        return Self.withCapacity(capacity);
    }

    public func __list_push__(&self, value: T) -> void {
        self.pushBack(move(value));
    }

    public func __list_finish__(&self) -> Self {
        var out = Self();
        swap(out, self);
        return out;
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

template[T: type] where (isCopyConstructible(T))
public struct DequeIterator {
    private var buf: slice[T];
    private var phys: usize;
    private var remaining: usize;

    func __construct__(&self, buf: slice[T], head: usize, count: usize) -> void {
        self.buf = buf;
        self.phys = head;
        self.remaining = count;
    }

    public func __next__(&self) -> optional[T] {
        if (self.remaining == 0) {
            return optional[T]();
        }
        const cur = self.phys;
        const nextPhys = cur + 1;
        self.phys = if (nextPhys >= self.buf.len()) cast[usize](0) else nextPhys;
        self.remaining -= 1;
        return optional[T](self.buf.getUnchecked(cur));
    }
}

template[T: type]
public struct DequeRefIterator {
    private var buf: slice[T];
    private var phys: usize;
    private var remaining: usize;

    func __construct__(&self, buf: slice[T], head: usize, count: usize) -> void {
        self.buf = buf;
        self.phys = head;
        self.remaining = count;
    }

    public func __next__(&self) -> *const T {
        if (self.remaining == 0) {
            return nullptr;
        }
        const cur = self.phys;
        const nextPhys = cur + 1;
        self.phys = if (nextPhys >= self.buf.len()) cast[usize](0) else nextPhys;
        self.remaining -= 1;
        return &self.buf.getUnchecked(cur);
    }
}

template[T: type]
public struct DequeMutIterator {
    private var buf: mut_slice[T];
    private var phys: usize;
    private var remaining: usize;

    func __construct__(&self, buf: mut_slice[T], head: usize, count: usize) -> void {
        self.buf = buf;
        self.phys = head;
        self.remaining = count;
    }

    public func __next__(&self) -> *T {
        if (self.remaining == 0) {
            return nullptr;
        }
        const cur = self.phys;
        const nextPhys = cur + 1;
        self.phys = if (nextPhys >= self.buf.len()) cast[usize](0) else nextPhys;
        self.remaining -= 1;
        return &self.buf.getUnchecked(cur);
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
            var i = n >> 1;
            while (i > 0) {
                i -= 1;
                h.siftDown(i);
            }
        }
        return h;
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

    public func reserve(&self, additional: usize) -> void {
        self.data.reserve(additional);
    }

    public func clear(&self) -> void {
        self.data.clear();
    }

    public func peek(&const self) -> *const T {
        return self.data.first();
    }

    private func siftUp(&self, startIdx: usize) -> void {
        if (startIdx == 0) {
            return;
        }
        const s = self.data.asMutSlice();
        const base = s.asMutPtr();
        var idx = startIdx;
        var parent = (idx - 1) >> 1;
        if (!(s.getUnchecked(parent) < s.getUnchecked(idx))) {
            return;
        }
        var val = takeSlotPtr[T](base.add(cast[isize](idx)));
        while (idx > 0) {
            parent = (idx - 1) >> 1;
            if (!(s.getUnchecked(parent) < val)) {
                break;
            }
            _ = new[base.add(cast[isize](idx))] T(takeSlotPtr[T](base.add(cast[isize](parent))));
            idx = parent;
        }
        _ = new[base.add(cast[isize](idx))] T(move(val));
    }

    private func siftDownRange(&self, startIdx: usize, end: usize) -> void {
        const half = end >> 1;
        if (startIdx >= half) {
            return;
        }
        const s = self.data.asMutSlice();
        const base = s.asMutPtr();
        var idx = startIdx;
        var holeVal = takeSlotPtr[T](base.add(cast[isize](idx)));
        while (idx < half) {
            var child = (idx << 1) + 1;
            const right = child + 1;
            if (right < end && s.getUnchecked(child) < s.getUnchecked(right)) {
                child = right;
            }
            if (!(holeVal < s.getUnchecked(child))) {
                break;
            }
            _ = new[base.add(cast[isize](idx))] T(takeSlotPtr[T](base.add(cast[isize](child))));
            idx = child;
        }
        _ = new[base.add(cast[isize](idx))] T(move(holeVal));
    }

    private func siftDown(&self, startIdx: usize) -> void {
        self.siftDownRange(startIdx, self.data.len());
    }

    public func push(&self, value: T) -> void {
        self.data.push(move(value));
        self.siftUp(self.data.len() - 1);
    }

    public func pop(&self) -> optional[T] {
        if (self.data.isEmpty()) {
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
        var end = owned.data.len();
        while (end > 1) {
            end -= 1;
            owned.data.swapAt(0, end);
            owned.siftDownRange(0, end);
        }
        var out = List[T]();
        swap(out, owned.data);
        return out;
    }

    comptime if (isCopyConstructible(T)) ${
        public func __iter__(&const self) -> std.core.SliceIterator[T] {
            return self.data.__iter__();
        }
    }

    public func __iter_ref__(&const self) -> std.core.SliceRefIterator[T] {
        return self.data.__iter_ref__();
    }

    comptime if (!typeInfo(T).isComptimeOnly) ${
        comptime if (isCopyConstructible(T)) ${
            public func iter(&const self) -> Iter[T] {
                return self.data.iter();
            }
        }

        public func iterRef(&const self) -> Iter[*const T] {
            return self.data.iterRef();
        }

        public func intoIter(self) -> Iter[T] {
            var owned = move(self);
            var out = List[T]();
            swap(out, owned.data);
            return move(out).intoIter();
        }
    }

    public static func __list_builder__(capacity: usize) -> Self {
        return Self.withCapacity(capacity);
    }

    public func __list_push__(&self, value: T) -> void {
        self.push(move(value));
    }

    public func __list_finish__(&self) -> Self {
        var out = Self();
        swap(out, self);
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
// BTreeMap[K, V] & BTreeSet[T] — Balanced ordered B-Tree (inline fixed-array nodes)
// ============================================================================

private comptime const BTreeMinKeys: usize = 7;
private comptime const BTreeMaxKeys: usize = 15;
private comptime const BTreeMaxChildren: usize = 16;

template[T: type] where (isMovable(T))
#[allow(manual_move)]
private func takeSlotPtr(slot: *T) -> T {
    return move(*slot);
}

template[K: type, V: type] where (isMovable(K) && isMovable(V) && hasLt(K))
#[noncopyable]
private struct BTreeNode {
    public var keys: MaybeUninit[array[K, BTreeMaxKeys]];
    public var vals: MaybeUninit[array[V, BTreeMaxKeys]];
    public var children: array[*u8, BTreeMaxChildren];
    public var keyCount: usize;
    public var childCount: usize;
    public var isLeaf: bool;

    public func __construct__(&self, isLeaf: bool) -> void {
        self.keys = MaybeUninit[array[K, BTreeMaxKeys]].uninit();
        self.vals = MaybeUninit[array[V, BTreeMaxKeys]].uninit();
        self.children = [nullptr; BTreeMaxChildren];
        self.keyCount = 0;
        self.childCount = 0;
        self.isLeaf = isLeaf;
    }

    private func keyPtr(&self, idx: usize) -> *K {
        return ptrCast[*K](self.keys.asMutPtr()).add(cast[isize](idx));
    }

    private func keyConstPtr(&const self, idx: usize) -> *const K {
        return ptrCast[*const K](self.keys.asPtr()).add(cast[isize](idx));
    }

    private func valPtr(&self, idx: usize) -> *V {
        return ptrCast[*V](self.vals.asMutPtr()).add(cast[isize](idx));
    }

    private func valConstPtr(&const self, idx: usize) -> *const V {
        return ptrCast[*const V](self.vals.asPtr()).add(cast[isize](idx));
    }

    public func keyAt(&const self, idx: usize) -> &const K {
        return *self.keyConstPtr(idx);
    }

    public func keyMut(&self, idx: usize) -> &K {
        return *self.keyPtr(idx);
    }

    public func valAt(&const self, idx: usize) -> &const V {
        return *self.valConstPtr(idx);
    }

    public func valMut(&self, idx: usize) -> &V {
        return *self.valPtr(idx);
    }

    public func takeKeyAt(&self, idx: usize) -> K {
        return takeSlotPtr[K](self.keyPtr(idx));
    }

    public func takeValAt(&self, idx: usize) -> V {
        return takeSlotPtr[V](self.valPtr(idx));
    }

    public func childAt(&const self, idx: usize) -> *BTreeNode[K, V] {
        return ptrCast[*BTreeNode[K, V]](self.children[idx]);
    }

    public func pushEntry(&self, key: K, val: V) -> void {
        const idx = self.keyCount;
        _ = new[self.keyPtr(idx)] K(move(key));
        _ = new[self.valPtr(idx)] V(move(val));
        self.keyCount += 1;
    }

    public func insertEntryAt(&self, idx: usize, key: K, val: V) -> void {
        const tail = self.keyCount - idx;
        if (tail > 0) {
            comptime if (isUnmanaged(K)) ${
                copyOverlapping[K](self.keyPtr(idx + 1), ptrCast[*const K](self.keyPtr(idx)), tail);
            } else ${
                var i = self.keyCount;
                while (i > idx) {
                    _ = new[self.keyPtr(i)] K(takeSlotPtr[K](self.keyPtr(i - 1)));
                    i -= 1;
                }
            }
            comptime if (isUnmanaged(V)) ${
                copyOverlapping[V](self.valPtr(idx + 1), ptrCast[*const V](self.valPtr(idx)), tail);
            } else ${
                var i = self.keyCount;
                while (i > idx) {
                    _ = new[self.valPtr(i)] V(takeSlotPtr[V](self.valPtr(i - 1)));
                    i -= 1;
                }
            }
        }
        _ = new[self.keyPtr(idx)] K(move(key));
        _ = new[self.valPtr(idx)] V(move(val));
        self.keyCount += 1;
    }

    public func removeEntryAt(&self, idx: usize) -> tuple[K, V] {
        var k = takeSlotPtr[K](self.keyPtr(idx));
        var v = takeSlotPtr[V](self.valPtr(idx));
        const tail = self.keyCount - idx - 1;
        if (tail > 0) {
            comptime if (isUnmanaged(K)) ${
                copyOverlapping[K](self.keyPtr(idx), ptrCast[*const K](self.keyPtr(idx + 1)), tail);
            } else ${
                var i = idx;
                while (i + 1 < self.keyCount) {
                    _ = new[self.keyPtr(i)] K(takeSlotPtr[K](self.keyPtr(i + 1)));
                    i += 1;
                }
            }
            comptime if (isUnmanaged(V)) ${
                copyOverlapping[V](self.valPtr(idx), ptrCast[*const V](self.valPtr(idx + 1)), tail);
            } else ${
                var i = idx;
                while (i + 1 < self.keyCount) {
                    _ = new[self.valPtr(i)] V(takeSlotPtr[V](self.valPtr(i + 1)));
                    i += 1;
                }
            }
        }
        self.keyCount -= 1;
        return (move(k), move(v));
    }

    public func popEntry(&self) -> tuple[K, V] {
        self.keyCount -= 1;
        var k = takeSlotPtr[K](self.keyPtr(self.keyCount));
        var v = takeSlotPtr[V](self.valPtr(self.keyCount));
        return (move(k), move(v));
    }

    public func pushChild(&self, child: *u8) -> void {
        self.children[self.childCount] = child;
        self.childCount += 1;
    }

    public func insertChildAt(&self, idx: usize, child: *u8) -> void {
        const tail = self.childCount - idx;
        if (tail > 0) {
            const base = self.children.asMutSlice().asMutPtr();
            copyOverlapping[*u8](base.add(cast[isize](idx + 1)), ptrCast[*const *u8](base.add(cast[isize](idx))), tail);
        }
        self.children[idx] = child;
        self.childCount += 1;
    }

    public func removeChildAt(&self, idx: usize) -> *u8 {
        const out = self.children[idx];
        const tail = self.childCount - idx - 1;
        if (tail > 0) {
            const base = self.children.asMutSlice().asMutPtr();
            copyOverlapping[*u8](base.add(cast[isize](idx)), ptrCast[*const *u8](base.add(cast[isize](idx + 1))), tail);
        }
        self.childCount -= 1;
        self.children[self.childCount] = nullptr;
        return out;
    }

    public func popChild(&self) -> *u8 {
        self.childCount -= 1;
        const out = self.children[self.childCount];
        self.children[self.childCount] = nullptr;
        return out;
    }

    public func __deinit__(&self) -> void {
        for (var i: usize = 0; i < self.childCount; i += 1) {
            const child = self.childAt(i);
            if (child != nullptr) {
                delete child;
                self.children[i] = nullptr;
            }
        }
        self.childCount = 0;
        comptime if (!isUnmanaged(K) || !isUnmanaged(V)) ${
            for (var i: usize = 0; i < self.keyCount; i += 1) {
                comptime if (!isUnmanaged(V)) ${
                    self.valPtr(i)->__deinit__();
                }
                comptime if (!isUnmanaged(K)) ${
                    self.keyPtr(i)->__deinit__();
                }
            }
        }
        self.keyCount = 0;
    }

    public func searchKeyIdx(&const self, key: &const K) -> tuple[bool, usize] {
        var lo: usize = 0;
        var hi = self.keyCount;
        while (lo < hi) {
            const mid = lo + ((hi - lo) >> 1);
            if (btreeKeyLess[K](self.keyAt(mid), key)) {
                lo = mid + 1;
            } else {
                hi = mid;
            }
        }
        if (lo < self.keyCount && !btreeKeyLess[K](key, self.keyAt(lo))) {
            comptime if (hasEq(K)) ${
                if (keysEqual[K](self.keyAt(lo), key)) {
                    return (true, lo);
                }
                return (false, lo);
            } else ${
                return (true, lo);
            }
        }
        return (false, lo);
    }

    public func splitChild(&self, childIdx: usize) -> void {
        const full = self.childAt(childIdx);
        const right = new BTreeNode[K, V](full->isLeaf);
        const rightKeys = full->keyCount - (BTreeMinKeys + 1);
        comptime if (isUnmanaged(K)) ${
            copyNonOverlapping[K](right->keyPtr(0), ptrCast[*const K](full->keyPtr(BTreeMinKeys + 1)), rightKeys);
        } else ${
            for (var i: usize = 0; i < rightKeys; i += 1) {
                _ = new[right->keyPtr(i)] K(full->takeKeyAt(BTreeMinKeys + 1 + i));
            }
        }
        comptime if (isUnmanaged(V)) ${
            copyNonOverlapping[V](right->valPtr(0), ptrCast[*const V](full->valPtr(BTreeMinKeys + 1)), rightKeys);
        } else ${
            for (var i: usize = 0; i < rightKeys; i += 1) {
                _ = new[right->valPtr(i)] V(full->takeValAt(BTreeMinKeys + 1 + i));
            }
        }
        right->keyCount = rightKeys;
        var midKey = full->takeKeyAt(BTreeMinKeys);
        var midVal = full->takeValAt(BTreeMinKeys);
        full->keyCount = BTreeMinKeys;
        if (!full->isLeaf) {
            const rightChildren = full->childCount - (BTreeMinKeys + 1);
            copyNonOverlapping[*u8](right->children.asMutSlice().asMutPtr(), ptrCast[*const *u8](full->children.asSlice().asPtr().add(cast[isize](BTreeMinKeys + 1))), rightChildren);
            for (var i: usize = BTreeMinKeys + 1; i < full->childCount; i += 1) {
                full->children[i] = nullptr;
            }
            right->childCount = rightChildren;
            full->childCount = BTreeMinKeys + 1;
        }
        self.insertEntryAt(childIdx, move(midKey), move(midVal));
        self.insertChildAt(childIdx + 1, ptrCast[*u8](right));
    }

    public func insertNonFull(&self, key: K, value: V) -> optional[V] {
        const (found, idx) = self.searchKeyIdx(key);
        if (found) {
            var old = move(value);
            swap(self.valMut(idx), old);
            return optional[V](move(old));
        }
        if (self.isLeaf) {
            self.insertEntryAt(idx, move(key), move(value));
            return optional[V]();
        }
        var targetIdx = idx;
        if (self.childAt(targetIdx)->keyCount == BTreeMaxKeys) {
            self.splitChild(targetIdx);
            if (btreeKeyLess[K](self.keyAt(targetIdx), key)) {
                targetIdx += 1;
            } elif (!btreeKeyLess[K](key, self.keyAt(targetIdx))) {
                comptime if (hasEq(K)) ${
                    if (keysEqual[K](self.keyAt(targetIdx), key)) {
                        var old = move(value);
                        swap(self.valMut(targetIdx), old);
                        return optional[V](move(old));
                    }
                } else ${
                    var old = move(value);
                    swap(self.valMut(targetIdx), old);
                    return optional[V](move(old));
                }
            }
        }
        return self.childAt(targetIdx)->insertNonFull(move(key), move(value));
    }

    private func ensureChildHasExtra(&self, idx: usize) -> usize {
        if (self.childAt(idx)->keyCount > BTreeMinKeys) {
            return idx;
        }
        // Borrow from left sibling in place without shifting parent entries.
        if (idx > 0 && self.childAt(idx - 1)->keyCount > BTreeMinKeys) {
            const left = self.childAt(idx - 1);
            const child = self.childAt(idx);
            var (lk, lv) = left->popEntry();
            swap(self.keyMut(idx - 1), lk);
            swap(self.valMut(idx - 1), lv);
            child->insertEntryAt(0, move(lk), move(lv));
            if (!left->isLeaf) {
                child->insertChildAt(0, left->popChild());
            }
            return idx;
        }
        // Borrow from right sibling in place without shifting parent entries.
        if (idx + 1 < self.childCount && self.childAt(idx + 1)->keyCount > BTreeMinKeys) {
            const right = self.childAt(idx + 1);
            const child = self.childAt(idx);
            var (rk, rv) = right->removeEntryAt(0);
            swap(self.keyMut(idx), rk);
            swap(self.valMut(idx), rv);
            child->pushEntry(move(rk), move(rv));
            if (!right->isLeaf) {
                child->pushChild(right->removeChildAt(0));
            }
            return idx;
        }
        // Merge with sibling.
        if (idx + 1 < self.childCount) {
            self.mergeChildren(idx);
            return idx;
        }
        self.mergeChildren(idx - 1);
        return idx - 1;
    }

    private func mergeChildren(&self, leftIdx: usize) -> void {
        const left = self.childAt(leftIdx);
        const right = ptrCast[*BTreeNode[K, V]](self.removeChildAt(leftIdx + 1));
        var (pKey, pVal) = self.removeEntryAt(leftIdx);
        left->pushEntry(move(pKey), move(pVal));
        const rKeys = right->keyCount;
        if (rKeys > 0) {
            const dstOff = left->keyCount;
            comptime if (isUnmanaged(K)) ${
                copyNonOverlapping[K](left->keyPtr(dstOff), ptrCast[*const K](right->keyPtr(0)), rKeys);
            } else ${
                for (var i: usize = 0; i < rKeys; i += 1) {
                    _ = new[left->keyPtr(dstOff + i)] K(right->takeKeyAt(i));
                }
            }
            comptime if (isUnmanaged(V)) ${
                copyNonOverlapping[V](left->valPtr(dstOff), ptrCast[*const V](right->valPtr(0)), rKeys);
            } else ${
                for (var i: usize = 0; i < rKeys; i += 1) {
                    _ = new[left->valPtr(dstOff + i)] V(right->takeValAt(i));
                }
            }
            left->keyCount += rKeys;
            right->keyCount = 0;
        }
        if (right->childCount > 0) {
            copyNonOverlapping[*u8](left->children.asMutSlice().asMutPtr().add(cast[isize](left->childCount)), ptrCast[*const *u8](right->children.asSlice().asPtr()), right->childCount);
            for (var i: usize = 0; i < right->childCount; i += 1) {
                right->children[i] = nullptr;
            }
            left->childCount += right->childCount;
            right->childCount = 0;
        }
        delete right;
    }

    private func removeMax(&self) -> tuple[K, V] {
        if (self.isLeaf) {
            return self.popEntry();
        }
        const lastIdx = self.childCount - 1;
        const safeIdx = self.ensureChildHasExtra(lastIdx);
        return self.childAt(safeIdx)->removeMax();
    }

    public func removeKey(&self, key: &const K) -> optional[V] {
        const (found, idx) = self.searchKeyIdx(key);
        if (found) {
            if (self.isLeaf) {
                var (_, v) = self.removeEntryAt(idx);
                return optional[V](move(v));
            }
            if (self.childAt(idx)->keyCount > BTreeMinKeys) {
                var (pk, pv) = self.childAt(idx)->removeMax();
                var oldVal = move(pv);
                swap(self.valMut(idx), oldVal);
                swap(self.keyMut(idx), pk);
                return optional[V](move(oldVal));
            }
            const nextChild = self.ensureChildHasExtra(idx);
            if (nextChild == idx && self.childAt(idx)->keyCount > BTreeMinKeys) {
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
                return &cur->valAt(idx);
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
                return &cur->valMut(idx);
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
        if (self.root->keyCount == BTreeMaxKeys) {
            const newRoot = new BTreeNode[K, V](false);
            newRoot->pushChild(ptrCast[*u8](self.root));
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
        }
        // Always collapse an empty root even if a merge occurred while searching for a missing key.
        if (self.root->keyCount == 0) {
            const oldRoot = self.root;
            if (oldRoot->isLeaf) {
                self.root = nullptr;
            } else {
                self.root = ptrCast[*BTreeNode[K, V]](oldRoot->removeChildAt(0));
            }
            delete oldRoot;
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
        if (cur->keyCount == 0) {
            return nullptr;
        }
        return &cur->keyAt(0);
    }

    public func lastKey(&const self) -> *const K {
        var cur = self.root;
        if (cur == nullptr) {
            return nullptr;
        }
        while (!cur->isLeaf) {
            cur = cur->childAt(cur->childCount - 1);
        }
        if (cur->keyCount == 0) {
            return nullptr;
        }
        return &cur->keyAt(cur->keyCount - 1);
    }

    comptime if (isCopyConstructible(K)) ${
        private static func collectKeys(node: *const BTreeNode[K, V], out: &List[K]) -> void {
            if (node == nullptr) { return; }
            const n = node->keyCount;
            for (var i: usize = 0; i < n; i += 1) {
                if (!node->isLeaf) {
                    Self.collectKeys(node->childAt(i), out);
                }
                out.push(node->keyAt(i));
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
            const n = node->keyCount;
            for (var i: usize = 0; i < n; i += 1) {
                if (!node->isLeaf) {
                    Self.collectValues(node->childAt(i), out);
                }
                out.push(node->valAt(i));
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

    comptime if (isCopyConstructible(K) && isCopyConstructible(V)) ${
        private static func cloneNode(node: *const BTreeNode[K, V]) -> *BTreeNode[K, V] {
            if (node == nullptr) {
                return nullptr;
            }
            const copy = new BTreeNode[K, V](node->isLeaf);
            for (var i: usize = 0; i < node->keyCount; i += 1) {
                copy->pushEntry(node->keyAt(i), node->valAt(i));
            }
            if (!node->isLeaf) {
                for (var i: usize = 0; i < node->childCount; i += 1) {
                    copy->pushChild(ptrCast[*u8](Self.cloneNode(node->childAt(i))));
                }
            }
            return copy;
        }

        public func clone(&const self) -> Self {
            var out = Self();
            out.root = Self.cloneNode(self.root);
            out.count = self.count;
            return out;
        }

        public func __iter__(&const self) -> BTreeMapIterator[K, V] {
            return BTreeMapIterator[K, V](self.root);
        }
    }

    public func __iter_ref__(&const self) -> BTreeMapRefIterator[K, V] {
        return BTreeMapRefIterator[K, V](self.root);
    }

    comptime if (!typeInfo(K).isComptimeOnly && !typeInfo(V).isComptimeOnly) ${
        comptime if (isCopyConstructible(K) && isCopyConstructible(V)) ${
            public func iter(&const self) -> Iter[tuple[K, V]] {
                return iterFrom[BTreeMapIterator[K, V], tuple[K, V]](self.__iter__());
            }
        }

        public func iterRef(&const self) -> Iter[tuple[*const K, *const V]] {
            return iterFrom[BTreeMapRefIterator[K, V], tuple[*const K, *const V]](self.__iter_ref__());
        }

        comptime if (isCopyConstructible(K)) ${
            public func keysIter(&const self) -> Iter[K] {
                return self.iterRef().map[K](lambda(kv: tuple[*const K, *const V]) -> K => *kv[0]);
            }
        }

        comptime if (isCopyConstructible(V)) ${
            public func valuesIter(&const self) -> Iter[V] {
                return self.iterRef().map[V](lambda(kv: tuple[*const K, *const V]) -> V => *kv[1]);
            }
        }

        public func keysIterRef(&const self) -> Iter[*const K] {
            return self.iterRef().map[*const K](lambda(kv: tuple[*const K, *const V]) -> *const K => kv[0]);
        }

        public func valuesIterRef(&const self) -> Iter[*const V] {
            return self.iterRef().map[*const V](lambda(kv: tuple[*const K, *const V]) -> *const V => kv[1]);
        }
    }

    public static func __map_builder__(_: usize) -> Self {
        return Self();
    }

    public func __map_insert__(&self, key: K, value: V) -> void {
        _ = self.insert(move(key), move(value));
    }

    public func __map_finish__(&self) -> Self {
        var out = Self();
        swap(out, self);
        return out;
    }

    comptime if (hasEq(V)) ${
        public func __eq__(&const self, other: &const Self) -> bool {
            if (self.count != other.count) {
                return false;
            }
            var itA = self.__iter_ref__();
            var itB = other.__iter_ref__();
            while (true) {
                var a = itA.__next__();
                var b = itB.__next__();
                if (!a.hasValue()) {
                    return !b.hasValue();
                }
                if (!b.hasValue()) {
                    return false;
                }
                const (ka, va) = a.take();
                const (kb, vb) = b.take();
                if (btreeKeyLess[K](*ka, *kb) || btreeKeyLess[K](*kb, *ka)) {
                    return false;
                }
                comptime if (hasEq(K)) ${
                    if (!keysEqual[K](*ka, *kb)) {
                        return false;
                    }
                }
                if (!(*va == *vb)) {
                    return false;
                }
            }
        }
    }
}

private comptime const BTreeMaxIterDepth: usize = 24;

template[K: type, V: type] where (isMovable(K) && isMovable(V) && hasLt(K))
private struct BTreeCursorFrame {
    public var node: *const BTreeNode[K, V];
    public var idx: usize;

    public func __construct__(&self, node: *const BTreeNode[K, V] = nullptr, idx: usize = 0) -> void {
        self.node = node;
        self.idx = idx;
    }
}

template[K: type, V: type] where (isMovable(K) && isMovable(V) && hasLt(K) && isCopyConstructible(K) && isCopyConstructible(V))
#[noncopyable]
public struct BTreeMapIterator {
    private var stack: array[BTreeCursorFrame[K, V], BTreeMaxIterDepth];
    private var depth: usize;

    private func pushLeft(&self, start: *const BTreeNode[K, V]) -> void {
        var cur = start;
        while (cur != nullptr && self.depth < BTreeMaxIterDepth) {
            self.stack[self.depth] = BTreeCursorFrame[K, V](cur, 0);
            self.depth += 1;
            if (cur->isLeaf) {
                break;
            }
            cur = cur->childAt(0);
        }
    }

    func __construct__(&self, root: *const BTreeNode[K, V]) -> void {
        var st = [BTreeCursorFrame[K, V](); BTreeMaxIterDepth];
        var d: usize = 0;
        var cur = root;
        while (cur != nullptr && d < BTreeMaxIterDepth) {
            st[d] = BTreeCursorFrame[K, V](cur, 0);
            d += 1;
            if (cur->isLeaf) {
                break;
            }
            cur = cur->childAt(0);
        }
        self.stack = st;
        self.depth = d;
    }

    public func __next__(&self) -> optional[tuple[K, V]] {
        while (self.depth > 0) {
            const topIdx = self.depth - 1;
            const node = self.stack[topIdx].node;
            const i = self.stack[topIdx].idx;
            if (i < node->keyCount) {
                self.stack[topIdx].idx = i + 1;
                const k: K = node->keyAt(i);
                const v: V = node->valAt(i);
                if (!node->isLeaf) {
                    self.pushLeft(node->childAt(i + 1));
                }
                return optional[tuple[K, V]]((move(k), move(v)));
            }
            self.depth -= 1;
        }
        return optional[tuple[K, V]]();
    }
}

template[K: type, V: type] where (isMovable(K) && isMovable(V) && hasLt(K))
#[noncopyable]
public struct BTreeMapRefIterator {
    private var stack: array[BTreeCursorFrame[K, V], BTreeMaxIterDepth];
    private var depth: usize;

    private func pushLeft(&self, start: *const BTreeNode[K, V]) -> void {
        var cur = start;
        while (cur != nullptr && self.depth < BTreeMaxIterDepth) {
            self.stack[self.depth] = BTreeCursorFrame[K, V](cur, 0);
            self.depth += 1;
            if (cur->isLeaf) {
                break;
            }
            cur = cur->childAt(0);
        }
    }

    func __construct__(&self, root: *const BTreeNode[K, V]) -> void {
        var st = [BTreeCursorFrame[K, V](); BTreeMaxIterDepth];
        var d: usize = 0;
        var cur = root;
        while (cur != nullptr && d < BTreeMaxIterDepth) {
            st[d] = BTreeCursorFrame[K, V](cur, 0);
            d += 1;
            if (cur->isLeaf) {
                break;
            }
            cur = cur->childAt(0);
        }
        self.stack = st;
        self.depth = d;
    }

    public func __next__(&self) -> optional[tuple[*const K, *const V]] {
        while (self.depth > 0) {
            const topIdx = self.depth - 1;
            const node = self.stack[topIdx].node;
            const i = self.stack[topIdx].idx;
            if (i < node->keyCount) {
                self.stack[topIdx].idx = i + 1;
                const kp: *const K = &node->keyAt(i);
                const vp: *const V = &node->valAt(i);
                if (!node->isLeaf) {
                    self.pushLeft(node->childAt(i + 1));
                }
                return optional[tuple[*const K, *const V]]((kp, vp));
            }
            self.depth -= 1;
        }
        return optional[tuple[*const K, *const V]]();
    }
}

template[T: type] where (isMovable(T) && hasLt(T))
#[noncopyable]
public struct BTreeSet {
    private var inner: BTreeMap[T, u8];

    public func __construct__(&self) -> void {
        self.inner = BTreeMap[T, u8]();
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

        public func clone(&const self) -> Self {
            var out = Self();
            out.inner = self.inner.clone();
            return out;
        }

        public func __iter__(&const self) -> BTreeSetIterator[T] {
            return BTreeSetIterator[T](self.inner.__iter__());
        }
    }

    public func __iter_ref__(&const self) -> BTreeSetRefIterator[T] {
        return BTreeSetRefIterator[T](self.inner.__iter_ref__());
    }

    comptime if (!typeInfo(T).isComptimeOnly) ${
        comptime if (isCopyConstructible(T)) ${
            public func iter(&const self) -> Iter[T] {
                return iterFrom[BTreeSetIterator[T], T](self.__iter__());
            }
        }

        public func iterRef(&const self) -> Iter[*const T] {
            return iterFromRef[BTreeSetRefIterator[T], T](self.__iter_ref__());
        }
    }

    public static func __list_builder__(_: usize) -> Self {
        return Self();
    }

    public func __list_push__(&self, value: T) -> void {
        _ = self.insert(move(value));
    }

    public func __list_finish__(&self) -> Self {
        var out = Self();
        swap(out, self);
        return out;
    }

    public func __eq__(&const self, other: &const Self) -> bool {
        return self.inner == other.inner;
    }
}

template[T: type] where (isMovable(T) && hasLt(T) && isCopyConstructible(T))
#[noncopyable]
public struct BTreeSetIterator {
    private var inner: BTreeMapIterator[T, u8];

    func __construct__(&self, inner: BTreeMapIterator[T, u8]) -> void {
        self.inner = move(inner);
    }

    public func __next__(&self) -> optional[T] {
        var pair = self.inner.__next__();
        if (!pair.hasValue()) {
            return optional[T]();
        }
        const (k, _) = pair.take();
        return optional[T](move(k));
    }
}

template[T: type] where (isMovable(T) && hasLt(T))
#[noncopyable]
public struct BTreeSetRefIterator {
    private var inner: BTreeMapRefIterator[T, u8];

    func __construct__(&self, inner: BTreeMapRefIterator[T, u8]) -> void {
        self.inner = move(inner);
    }

    public func __next__(&self) -> *const T {
        var pair = self.inner.__next__();
        if (!pair.hasValue()) {
            return nullptr;
        }
        const (kp, _) = pair.take();
        return kp;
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
        if (bitCount == 0) {
            return b;
        }
        const wordCount = ((bitCount - 1) / 64) + 1;
        b.words = List[u64].repeat(0, wordCount);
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
        const s = self.words.asSlice();
        const n = s.len();
        for (var i: usize = 0; i < n; i += 1) {
            if (s.getUnchecked(i) != 0) {
                return false;
            }
        }
        return true;
    }

    public func clear(&self) -> void {
        const s = self.words.asMutSlice();
        const n = s.len();
        if (n > 0) {
            if (!isComptime()) {
                writeBytes(ptrCast[*u8](s.asMutPtr()), 0, n * 8);
                return;
            }
            for (var i: usize = 0; i < n; i += 1) {
                s.getUnchecked(i) = 0;
            }
        }
    }

    private func ensureBit(&self, bit: usize) -> void {
        if (bit == usize.MAX) {
            trapCapacityOverflow();
        }
        if (bit >= self.bitLen) {
            self.bitLen = bit + 1;
        }
        const wordIdx = bit / 64;
        if (self.words.len() <= wordIdx) {
            self.words.resize(wordIdx + 1, 0);
        }
    }

    public func set(&self, bit: usize) -> void {
        self.ensureBit(bit);
        const w = bit / 64;
        const shift = cast[u32](bit & 63);
        const s = self.words.asMutSlice();
        s.getUnchecked(w) = s.getUnchecked(w) | (cast[u64](1) << shift);
    }

    public func clearBit(&self, bit: usize) -> void {
        const w = bit / 64;
        if (w >= self.words.len()) {
            return;
        }
        const shift = cast[u32](bit & 63);
        const s = self.words.asMutSlice();
        s.getUnchecked(w) = s.getUnchecked(w) & ~(cast[u64](1) << shift);
    }

    public func toggle(&self, bit: usize) -> void {
        self.ensureBit(bit);
        const w = bit / 64;
        const shift = cast[u32](bit & 63);
        const s = self.words.asMutSlice();
        s.getUnchecked(w) = s.getUnchecked(w) ^ (cast[u64](1) << shift);
    }

    public func test(&const self, bit: usize) -> bool {
        const w = bit / 64;
        const s = self.words.asSlice();
        if (w >= s.len()) {
            return false;
        }
        const shift = cast[u32](bit & 63);
        return ((s.getUnchecked(w) >> shift) & 1) != 0;
    }

    public func countOnes(&const self) -> usize {
        var total: usize = 0;
        const s = self.words.asSlice();
        const n = s.len();
        for (var i: usize = 0; i < n; i += 1) {
            total += cast[usize](s.getUnchecked(i).countOnes());
        }
        return total;
    }

    public func firstSet(&const self) -> optional[usize] {
        return self.nextSet(0);
    }

    public func nextSet(&const self, startBit: usize) -> optional[usize] {
        const s = self.words.asSlice();
        const n = s.len();
        var w = startBit / 64;
        if (w >= n) {
            return optional[usize]();
        }
        var word = s.getUnchecked(w) & (~cast[u64](0) << cast[u32](startBit & 63));
        while (true) {
            if (word != 0) {
                return optional[usize](w * 64 + cast[usize](word.trailingZeros()));
            }
            w += 1;
            if (w >= n) {
                return optional[usize]();
            }
            word = s.getUnchecked(w);
        }
    }

    public func unionAssign(&self, other: &const Self) -> void {
        if (other.bitLen > self.bitLen) {
            self.bitLen = other.bitLen;
        }
        const otherLen = other.words.len();
        if (self.words.len() < otherLen) {
            self.words.resize(otherLen, 0);
        }
        const dst = self.words.asMutSlice();
        const src = other.words.asSlice();
        for (var i: usize = 0; i < otherLen; i += 1) {
            dst.getUnchecked(i) = dst.getUnchecked(i) | src.getUnchecked(i);
        }
    }

    public func intersectAssign(&self, other: &const Self) -> void {
        const selfLen = self.words.len();
        const otherLen = other.words.len();
        const common = if (selfLen < otherLen) selfLen else otherLen;
        const dst = self.words.asMutSlice();
        const src = other.words.asSlice();
        for (var i: usize = 0; i < common; i += 1) {
            dst.getUnchecked(i) = dst.getUnchecked(i) & src.getUnchecked(i);
        }
        if (common < selfLen) {
            if (!isComptime()) {
                writeBytes(ptrCast[*u8](dst.asMutPtr().add(cast[isize](common))), 0, (selfLen - common) * 8);
            } else {
                for (var i = common; i < selfLen; i += 1) {
                    dst.getUnchecked(i) = 0;
                }
            }
        }
    }

    public func differenceAssign(&self, other: &const Self) -> void {
        const selfLen = self.words.len();
        const otherLen = other.words.len();
        const common = if (selfLen < otherLen) selfLen else otherLen;
        const dst = self.words.asMutSlice();
        const src = other.words.asSlice();
        for (var i: usize = 0; i < common; i += 1) {
            dst.getUnchecked(i) = dst.getUnchecked(i) & ~src.getUnchecked(i);
        }
    }

    public func xorAssign(&self, other: &const Self) -> void {
        if (other.bitLen > self.bitLen) {
            self.bitLen = other.bitLen;
        }
        const otherLen = other.words.len();
        if (self.words.len() < otherLen) {
            self.words.resize(otherLen, 0);
        }
        const dst = self.words.asMutSlice();
        const src = other.words.asSlice();
        for (var i: usize = 0; i < otherLen; i += 1) {
            dst.getUnchecked(i) = dst.getUnchecked(i) ^ src.getUnchecked(i);
        }
    }

    public func clone(&const self) -> Self {
        var out = Self();
        out.words = self.words.clone();
        out.bitLen = self.bitLen;
        return out;
    }

    public func __eq__(&const self, other: &const Self) -> bool {
        const a = self.words.asSlice();
        const b = other.words.asSlice();
        const aLen = a.len();
        const bLen = b.len();
        const common = if (aLen < bLen) aLen else bLen;
        for (var i: usize = 0; i < common; i += 1) {
            if (a.getUnchecked(i) != b.getUnchecked(i)) {
                return false;
            }
        }
        for (var i = common; i < aLen; i += 1) {
            if (a.getUnchecked(i) != 0) { return false; }
        }
        for (var i = common; i < bLen; i += 1) {
            if (b.getUnchecked(i) != 0) { return false; }
        }
        return true;
    }

    public func __iter__(&const self) -> BitSetIterator {
        return BitSetIterator(self.words.asSlice());
    }

    public func iter(&const self) -> Iter[usize] {
        return iterFrom[BitSetIterator, usize](self.__iter__());
    }
}

public struct BitSetIterator {
    private var words: slice[u64];
    private var wordIdx: usize;
    private var currentWord: u64;

    func __construct__(&self, words: slice[u64]) -> void {
        self.words = words;
        self.wordIdx = 0;
        self.currentWord = if (words.len() > 0) words.getUnchecked(0) else cast[u64](0);
    }

    public func __next__(&self) -> optional[usize] {
        const n = self.words.len();
        if (self.wordIdx >= n) {
            return optional[usize]();
        }
        while (self.currentWord == 0) {
            self.wordIdx += 1;
            if (self.wordIdx >= n) {
                return optional[usize]();
            }
            self.currentWord = self.words.getUnchecked(self.wordIdx);
        }
        const bit = cast[usize](self.currentWord.trailingZeros());
        self.currentWord = self.currentWord & (self.currentWord - 1);
        return optional[usize](self.wordIdx * 64 + bit);
    }
}
