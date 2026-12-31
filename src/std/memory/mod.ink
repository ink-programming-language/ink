// std.memory — Layout, Allocator, Box[T], Rc[T]/Weak[T], Arc[T]/ArcWeak[T], Arena, PoolAllocator, and raw memory ops.

from std.core import ManuallyDrop, MaybeUninit;
from std.debug import assertMsg, panic;

#[abi("C"), linkImport("__ink_heap_alloc")]
private func rtHeapAlloc(size: usize, align: usize) -> *u8;

#[abi("C"), linkImport("__ink_heap_free")]
private func rtHeapFree(ptr: *u8, size: usize, align: usize) -> void;

#[abi("C"), linkImport("__ink_mem_copy")]
private func rtMemCopy(dst: *u8, src: *const u8, len: usize) -> void;

#[abi("C"), linkImport("__ink_mem_move")]
private func rtMemMove(dst: *u8, src: *const u8, len: usize) -> void;

#[abi("C"), linkImport("__ink_mem_set")]
private func rtMemSet(dst: *u8, value: u8, len: usize) -> void;

#[abi("C"), linkImport("__ink_mem_cmp")]
private func rtMemCmp(a: *const u8, b: *const u8, len: usize) -> i32;

#[abi("C"), linkImport("__ink_arc_inc")]
private func rtArcInc(counter: *usize) -> usize;

#[abi("C"), linkImport("__ink_arc_dec")]
private func rtArcDec(counter: *usize) -> usize;

#[abi("C"), linkImport("__ink_arc_load")]
private func rtArcLoad(counter: *const usize) -> usize;

#[abi("C"), linkImport("__ink_arc_try_inc_nonzero")]
private func rtArcTryIncNonzero(counter: *usize) -> bool;

// ============================================================================
// Low-level memory operations
// ============================================================================

template[T: type]
public comptime func sizeOf() -> usize {
    return typeInfo(T).size.value();
}

template[T: type]
public comptime func alignOf() -> usize {
    return typeInfo(T).align.value();
}

template[T: type]
public func copyNonOverlapping(dst: *T, src: *const T, count: usize) -> void {
    if (count == 0) {
        return;
    }
    comptime const elemSize: usize = typeInfo(T).size.value();
    rtMemCopy(ptrCast[*u8](dst), ptrCast[*const u8](src), count * elemSize);
}

template[T: type]
public func copyOverlapping(dst: *T, src: *const T, count: usize) -> void {
    if (count == 0) {
        return;
    }
    comptime const elemSize: usize = typeInfo(T).size.value();
    rtMemMove(ptrCast[*u8](dst), ptrCast[*const u8](src), count * elemSize);
}

public func writeBytes(dst: *u8, value: u8, count: usize) -> void {
    if (count > 0) {
        rtMemSet(dst, value, count);
    }
}

public func compareBytes(a: *const u8, b: *const u8, count: usize) -> i32 {
    if (count == 0) {
        return 0;
    }
    return rtMemCmp(a, b, count);
}

template[T: type] where (isUnmanaged(T))
public func zeroed() -> T {
    var slot = MaybeUninit[T].uninit();
    comptime const elemSize: usize = typeInfo(T).size.value();
    if (elemSize > 0) {
        rtMemSet(ptrCast[*u8](slot.asMutPtr()), 0, elemSize);
    }
    return move(slot).assumeInit();
}

template[T: type] where (isMovable(T))
public func replace(dst: &T, src: T) -> T {
    var old = move(src);
    swap(dst, old);
    return old;
}

template[T: type] where (isMovable(T))
public func forget(value: T) -> void {
    const _ = ManuallyDrop[T](move(value));
}

// ============================================================================
// Layout and Allocator abstraction
// ============================================================================

public struct Layout {
    public var size: usize;
    public var align: usize;

    public func __construct__(&self, size: usize, align: usize) -> void {
        assertMsg(align > 0 && (align & (align - 1)) == 0, "Layout alignment must be a power of two");
        self.size = size;
        self.align = align;
    }

    template[T: type]
    public static func of() -> Self {
        comptime const s: usize = typeInfo(T).size.value();
        comptime const a: usize = typeInfo(T).align.value();
        return Self(s, a);
    }

    template[T: type]
    public static func array(count: usize) -> optional[Self] {
        comptime const s: usize = typeInfo(T).size.value();
        comptime const a: usize = typeInfo(T).align.value();
        if (s > 0 && count > cast[usize](isize.MAX) / s) {
            return optional[Self]();
        }
        return optional[Self](Self(s * count, a));
    }

    public func __eq__(&const self, other: &const Self) -> bool {
        return self.size == other.size && self.align == other.align;
    }
}

public interface Allocator {
    func allocate(&self, layout: Layout) -> *u8;
    func deallocate(&self, ptr: *u8, layout: Layout) -> void;
}

public struct GlobalAllocator : Allocator {
    public func __construct__(&self) -> void {}

    public func allocate(&self, layout: Layout) -> *u8 {
        if (layout.size == 0) {
            return nullptr;
        }
        return rtHeapAlloc(layout.size, layout.align);
    }

    public func deallocate(&self, ptr: *u8, layout: Layout) -> void {
        if (ptr != nullptr && layout.size > 0) {
            rtHeapFree(ptr, layout.size, layout.align);
        }
    }
}

// ============================================================================
// Box[T] — Exclusive stable-address heap owner (supports nonmovable T)
// ============================================================================

template[T: type]
#[noncopyable]
public struct Box {
    private var ptr: *T;

    private func __construct__(&self, ptr: *T) -> void {
        self.ptr = ptr;
    }

    template[Args: type...]
    public static func make(forward args: Args...) -> Self {
        return Self(new T(forward(args)...));
    }

    comptime if (isMovable(T)) ${
        public static func fromValue(value: T) -> Self {
            return Self(new T(move(value)));
        }
    }

    public static func fromRaw(raw: *T) -> Self {
        assertMsg(raw != nullptr, "Box.fromRaw requires non-null pointer");
        return Self(raw);
    }

    public func asPtr(&const self) -> *const T {
        return self.ptr;
    }

    public func asMutPtr(&self) -> *T {
        return self.ptr;
    }

    public func asRef(&const self) -> &const T {
        return *self.ptr;
    }

    public func asMut(&self) -> &T {
        return *self.ptr;
    }

    public func __deref__(&const self) -> &const T {
        return *self.ptr;
    }

    public func __deref__(&self) -> &T {
        return *self.ptr;
    }

    public func intoRaw(self) -> *T {
        var owned = move(self);
        const raw = owned.ptr;
        owned.ptr = nullptr;
        return raw;
    }

    comptime if (isMovable(T)) ${
        public func take(self) -> T {
            var owned = move(self);
            const p = owned.ptr;
            owned.ptr = nullptr;
            var slot = MaybeUninit[T].uninit();
            comptime const s: usize = typeInfo(T).size.value();
            comptime const a: usize = typeInfo(T).align.value();
            if (s > 0) {
                rtMemCopy(ptrCast[*u8](slot.asMutPtr()), ptrCast[*const u8](p), s);
                rtHeapFree(ptrCast[*u8](p), s, a);
            }
            return move(slot).assumeInit();
        }
    }

    public func __move_assign__(&self, other: &Self) -> void {
        if (addrOf(self) == addrOf(other)) {
            return;
        }
        swap(self.ptr, other.ptr);
    }

    public func __deinit__(&self) -> void {
        if (self.ptr != nullptr) {
            delete self.ptr;
            self.ptr = nullptr;
        }
    }
}

// ============================================================================
// Rc[T] & Weak[T] — Single-threaded reference-counted smart pointer
// ============================================================================

template[T: type]
private struct RcInner {
    public var strong: usize;
    public var weak: usize;
    public var payload: MaybeUninit[T];

    public func __construct__(&self) -> void {
        self.strong = 1;
        self.weak = 1;
        self.payload = MaybeUninit[T].uninit();
    }
}

template[T: type]
public struct Rc {
    private var inner: *RcInner[T];

    private func __construct__(&self, inner: *RcInner[T]) -> void {
        self.inner = inner;
    }

    template[Args: type...]
    public static func make(forward args: Args...) -> Self {
        const node = new RcInner[T]();
        _ = node->payload.emplace(forward(args)...);
        return Self(node);
    }

    comptime if (isMovable(T)) ${
        public static func fromValue(value: T) -> Self {
            const node = new RcInner[T]();
            _ = node->payload.write(move(value));
            return Self(node);
        }
    }

    public func strongCount(&const self) -> usize {
        if (self.inner == nullptr) { return 0; }
        return self.inner->strong;
    }

    public func weakCount(&const self) -> usize {
        if (self.inner == nullptr) { return 0; }
        return self.inner->weak - 1;
    }

    public func asPtr(&const self) -> *const T {
        return self.inner->payload.asPtr();
    }

    public func get(&const self) -> &const T {
        return self.inner->payload.assumeInitRef();
    }

    public func getMut(&self) -> *T {
        if (self.inner != nullptr && self.inner->strong == 1 && self.inner->weak == 1) {
            return self.inner->payload.asMutPtr();
        }
        return nullptr;
    }

    public func __deref__(&const self) -> &const T {
        return self.inner->payload.assumeInitRef();
    }

    public func clone(&const self) -> Self {
        self.inner->strong += 1;
        return Self(self.inner);
    }

    public func downgrade(&const self) -> Weak[T] {
        self.inner->weak += 1;
        return Weak[T](self.inner);
    }

    public func __copy__(&const self) -> Self {
        return self.clone();
    }

    public func __assign__(&self, other: &const Self) -> void {
        if (self.inner == other.inner) {
            return;
        }
        self.release();
        self.inner = other.inner;
        if (self.inner != nullptr) {
            self.inner->strong += 1;
        }
    }

    public func __move_assign__(&self, other: &Self) -> void {
        if (addrOf(self) == addrOf(other)) {
            return;
        }
        swap(self.inner, other.inner);
    }

    private func release(&self) -> void {
        if (self.inner == nullptr) {
            return;
        }
        const node = self.inner;
        self.inner = nullptr;
        node->strong -= 1;
        if (node->strong == 0) {
            node->payload.assumeInitDrop();
            node->weak -= 1;
            if (node->weak == 0) {
                delete node;
            }
        }
    }

    public func __deinit__(&self) -> void {
        self.release();
    }
}

template[T: type]
public struct Weak {
    private var inner: *RcInner[T];

    public func __construct__(&self) -> void {
        self.inner = nullptr;
    }

    func __construct__(&self, inner: *RcInner[T]) -> void {
        self.inner = inner;
    }

    public func strongCount(&const self) -> usize {
        if (self.inner == nullptr) { return 0; }
        return self.inner->strong;
    }

    public func upgrade(&const self) -> optional[Rc[T]] {
        if (self.inner == nullptr || self.inner->strong == 0) {
            return optional[Rc[T]]();
        }
        self.inner->strong += 1;
        return optional[Rc[T]](Rc[T](self.inner));
    }

    public func clone(&const self) -> Self {
        if (self.inner != nullptr) {
            self.inner->weak += 1;
        }
        return Self(self.inner);
    }

    public func __copy__(&const self) -> Self {
        return self.clone();
    }

    public func __assign__(&self, other: &const Self) -> void {
        if (self.inner == other.inner) {
            return;
        }
        self.release();
        self.inner = other.inner;
        if (self.inner != nullptr) {
            self.inner->weak += 1;
        }
    }

    public func __move_assign__(&self, other: &Self) -> void {
        if (addrOf(self) == addrOf(other)) {
            return;
        }
        swap(self.inner, other.inner);
    }

    private func release(&self) -> void {
        if (self.inner == nullptr) {
            return;
        }
        const node = self.inner;
        self.inner = nullptr;
        node->weak -= 1;
        if (node->weak == 0) {
            delete node;
        }
    }

    public func __deinit__(&self) -> void {
        self.release();
    }
}

// ============================================================================
// Arc[T] & ArcWeak[T] — Thread-safe atomic reference-counted smart pointer
// ============================================================================

template[T: type]
private struct ArcInner {
    public var strong: usize;
    public var weak: usize;
    public var payload: MaybeUninit[T];

    public func __construct__(&self) -> void {
        self.strong = 1;
        self.weak = 1;
        self.payload = MaybeUninit[T].uninit();
    }
}

template[T: type]
public struct Arc {
    private var inner: *ArcInner[T];

    private func __construct__(&self, inner: *ArcInner[T]) -> void {
        self.inner = inner;
    }

    template[Args: type...]
    public static func make(forward args: Args...) -> Self {
        const node = new ArcInner[T]();
        _ = node->payload.emplace(forward(args)...);
        return Self(node);
    }

    comptime if (isMovable(T)) ${
        public static func fromValue(value: T) -> Self {
            const node = new ArcInner[T]();
            _ = node->payload.write(move(value));
            return Self(node);
        }
    }

    public func strongCount(&const self) -> usize {
        if (self.inner == nullptr) { return 0; }
        return rtArcLoad(&self.inner->strong);
    }

    public func weakCount(&const self) -> usize {
        if (self.inner == nullptr) { return 0; }
        const w = rtArcLoad(&self.inner->weak);
        return if (w > 0) (w - 1) else cast[usize](0);
    }

    public func asPtr(&const self) -> *const T {
        return self.inner->payload.asPtr();
    }

    public func get(&const self) -> &const T {
        return self.inner->payload.assumeInitRef();
    }

    public func getMut(&self) -> *T {
        if (self.inner != nullptr && rtArcLoad(&self.inner->strong) == 1 && rtArcLoad(&self.inner->weak) == 1) {
            return self.inner->payload.asMutPtr();
        }
        return nullptr;
    }

    public func __deref__(&const self) -> &const T {
        return self.inner->payload.assumeInitRef();
    }

    public func clone(&const self) -> Self {
        _ = rtArcInc(&self.inner->strong);
        return Self(self.inner);
    }

    public func downgrade(&const self) -> ArcWeak[T] {
        _ = rtArcInc(&self.inner->weak);
        return ArcWeak[T](self.inner);
    }

    public func __copy__(&const self) -> Self {
        return self.clone();
    }

    public func __assign__(&self, other: &const Self) -> void {
        if (self.inner == other.inner) {
            return;
        }
        self.release();
        self.inner = other.inner;
        if (self.inner != nullptr) {
            _ = rtArcInc(&self.inner->strong);
        }
    }

    public func __move_assign__(&self, other: &Self) -> void {
        if (addrOf(self) == addrOf(other)) {
            return;
        }
        swap(self.inner, other.inner);
    }

    private func release(&self) -> void {
        if (self.inner == nullptr) {
            return;
        }
        const node = self.inner;
        self.inner = nullptr;
        if (rtArcDec(&node->strong) == 1) {
            node->payload.assumeInitDrop();
            if (rtArcDec(&node->weak) == 1) {
                delete node;
            }
        }
    }

    public func __deinit__(&self) -> void {
        self.release();
    }
}

template[T: type]
public struct ArcWeak {
    private var inner: *ArcInner[T];

    public func __construct__(&self) -> void {
        self.inner = nullptr;
    }

    func __construct__(&self, inner: *ArcInner[T]) -> void {
        self.inner = inner;
    }

    public func strongCount(&const self) -> usize {
        if (self.inner == nullptr) { return 0; }
        return rtArcLoad(&self.inner->strong);
    }

    public func upgrade(&const self) -> optional[Arc[T]] {
        if (self.inner == nullptr) {
            return optional[Arc[T]]();
        }
        if (rtArcTryIncNonzero(&self.inner->strong)) {
            return optional[Arc[T]](Arc[T](self.inner));
        }
        return optional[Arc[T]]();
    }

    public func clone(&const self) -> Self {
        if (self.inner != nullptr) {
            _ = rtArcInc(&self.inner->weak);
        }
        return Self(self.inner);
    }

    public func __copy__(&const self) -> Self {
        return self.clone();
    }

    public func __assign__(&self, other: &const Self) -> void {
        if (self.inner == other.inner) {
            return;
        }
        self.release();
        self.inner = other.inner;
        if (self.inner != nullptr) {
            _ = rtArcInc(&self.inner->weak);
        }
    }

    public func __move_assign__(&self, other: &Self) -> void {
        if (addrOf(self) == addrOf(other)) {
            return;
        }
        swap(self.inner, other.inner);
    }

    private func release(&self) -> void {
        if (self.inner == nullptr) {
            return;
        }
        const node = self.inner;
        self.inner = nullptr;
        if (rtArcDec(&node->weak) == 1) {
            delete node;
        }
    }

    public func __deinit__(&self) -> void {
        self.release();
    }
}

// ============================================================================
// Arena — Bump-pointer slab region allocator implementing Allocator
// ============================================================================

private comptime const InitialSlabBytes: usize = 4096;
private comptime const MaxSlabBytes: usize = 65536;

private struct ArenaSlab {
    public var next: *ArenaSlab;
    public var buf: mut_slice[u8];
    public var used: usize;
}

public struct ArenaCheckpoint {
    var slab: *ArenaSlab;
    var used: usize;
}

#[noncopyable]
public struct Arena : Allocator {
    private var head: *ArenaSlab;
    private var nextSlabSize: usize;

    public func __construct__(&self) -> void {
        self.head = nullptr;
        self.nextSlabSize = InitialSlabBytes;
    }

    public func __move_assign__(&self, other: &Self) -> void {
        if (addrOf(self) == addrOf(other)) {
            return;
        }
        self.reset();
        self.head = other.head;
        self.nextSlabSize = other.nextSlabSize;
        other.head = nullptr;
        other.nextSlabSize = InitialSlabBytes;
    }

    private func allocRawBytes(&self, totalBytes: usize, elemAlign: usize) -> *u8 {
        const alignMask = elemAlign - 1;
        const maxBytes = cast[usize](isize.MAX);
        if (self.head != nullptr) {
            const slab = self.head;
            const curPtr = (*slab).buf.asMutPtr().byteOffset(cast[isize]((*slab).used));
            const pad = (0 - ptrAddr(curPtr)) & alignMask;
            const rem = (*slab).buf.len() - (*slab).used;
            if (pad <= rem && totalBytes <= rem - pad) {
                const alignedPtr = curPtr.byteOffset(cast[isize](pad));
                (*slab).used = (*slab).used + pad + totalBytes;
                return alignedPtr;
            }
        }
        if (totalBytes > maxBytes - alignMask) {
            _ = allocBuffer[u8](usize.MAX);
        }
        const neededBytes = totalBytes + alignMask;
        if (neededBytes > self.nextSlabSize) {
            const raw = allocBuffer[u8](neededBytes);
            const base = raw.asMutPtr();
            const pad = (0 - ptrAddr(base)) & alignMask;
            const alignedPtr = base.byteOffset(cast[isize](pad));
            const usedBytes = pad + totalBytes;
            if (self.head != nullptr) {
                const node = new ArenaSlab(next = (*self.head).next, buf = raw, used = usedBytes);
                (*self.head).next = node;
            } else {
                self.head = new ArenaSlab(next = nullptr, buf = raw, used = usedBytes);
            }
            return alignedPtr;
        }
        const slabBytes = self.nextSlabSize;
        if (self.nextSlabSize < MaxSlabBytes) {
            self.nextSlabSize = self.nextSlabSize * 2;
        }
        const raw = allocBuffer[u8](slabBytes);
        const base = raw.asMutPtr();
        const pad = (0 - ptrAddr(base)) & alignMask;
        const alignedPtr = base.byteOffset(cast[isize](pad));
        const node = new ArenaSlab(next = self.head, buf = raw, used = pad + totalBytes);
        self.head = node;
        return alignedPtr;
    }

    public func allocate(&self, layout: Layout) -> *u8 {
        if (layout.size == 0) {
            return nullptr;
        }
        return self.allocRawBytes(layout.size, layout.align);
    }

    public func deallocate(&self, ptr: *u8, layout: Layout) -> void {
        _ = ptr;
        _ = layout;
        // Arena frees memory in bulk via reset() / rewind() / __deinit__().
    }

    template[T: type]
    public func alloc(&self, count: usize) -> mut_slice[T] {
        if (count == 0) {
            return mut_slice[T].fromRawParts(nullptr, 0);
        }
        comptime if (!typeInfo(T).size.hasValue() || !typeInfo(T).align.hasValue()) ${
            compileError("Arena.alloc requires a runtime-sized element type");
        }
        comptime const elemSize: usize = typeInfo(T).size.value();
        comptime const elemAlign: usize = typeInfo(T).align.value();
        const maxBytes = cast[usize](isize.MAX);
        if (elemSize > 0 && count > maxBytes / elemSize) {
            return allocBuffer[T](count);
        }
        const alignedPtr = self.allocRawBytes(count * elemSize, elemAlign);
        return mut_slice[T].fromRawParts(ptrCast[*T](alignedPtr), count);
    }

    template[T: type, Args: type...]
    public func create(&self, forward args: Args...) -> *T {
        const slot = self.alloc[T](1);
        return new[slot.asMutPtr()] T(forward(args)...);
    }

    template[T: type] where (isCopyConstructible(T))
    public func allocSliceCopy(&self, src: slice[T]) -> mut_slice[T] {
        const n = src.len();
        const dst = self.alloc[T](n);
        const base = dst.asMutPtr();
        for (var i: usize = 0; i < n; i += 1) {
            _ = new[base.add(cast[isize](i))] T(src.getUnchecked(i));
        }
        return dst;
    }

    public func usedBytes(&const self) -> usize {
        var total: usize = 0;
        var cur = self.head;
        while (cur != nullptr) {
            total += (*cur).used;
            cur = (*cur).next;
        }
        return total;
    }

    public func slabCount(&const self) -> usize {
        var count: usize = 0;
        var cur = self.head;
        while (cur != nullptr) {
            count += 1;
            cur = (*cur).next;
        }
        return count;
    }

    public func checkpoint(&const self) -> ArenaCheckpoint {
        if (self.head == nullptr) {
            return ArenaCheckpoint(slab = nullptr, used = 0);
        }
        return ArenaCheckpoint(slab = self.head, used = (*self.head).used);
    }

    public func rewind(&self, mark: ArenaCheckpoint) -> void {
        while (self.head != nullptr && self.head != mark.slab) {
            const next = (*self.head).next;
            freeBuffer[u8]((*self.head).buf);
            delete self.head;
            self.head = next;
        }
        if (self.head != nullptr) {
            (*self.head).used = mark.used;
        } else {
            self.nextSlabSize = InitialSlabBytes;
        }
    }

    public func reset(&self) -> void {
        var cur = self.head;
        self.head = nullptr;
        self.nextSlabSize = InitialSlabBytes;
        while (cur != nullptr) {
            const next = (*cur).next;
            freeBuffer[u8]((*cur).buf);
            delete cur;
            cur = next;
        }
    }

    public func __deinit__(&self) -> void {
        self.reset();
    }
}

// ============================================================================
// PoolAllocator — Fixed-block-size free-list slab allocator
// ============================================================================

private struct PoolBlockNode {
    public var next: *PoolBlockNode;
}

private struct PoolChunk {
    public var next: *PoolChunk;
    public var buf: mut_slice[u8];
}

#[noncopyable]
public struct PoolAllocator {
    private var blockSize: usize;
    private var blockAlign: usize;
    private var blocksPerChunk: usize;
    private var freeList: *PoolBlockNode;
    private var chunks: *PoolChunk;

    public func __construct__(&self, blockSize: usize, blockAlign: usize = 8, blocksPerChunk: usize = 64) -> void {
        comptime const minSize = typeInfo(PoolBlockNode).size.value();
        comptime const minAlign = typeInfo(PoolBlockNode).align.value();
        var align = if (blockAlign < minAlign) minAlign else blockAlign;
        if ((align & (align - 1)) != 0) {
            panic("PoolAllocator alignment must be a power of two");
        }
        var size = if (blockSize < minSize) minSize else blockSize;
        size = (size + align - 1) & ~(align - 1);
        self.blockSize = size;
        self.blockAlign = align;
        self.blocksPerChunk = if (blocksPerChunk == 0) cast[usize](64) else blocksPerChunk;
        self.freeList = nullptr;
        self.chunks = nullptr;
    }

    private func growChunk(&self) -> void {
        const totalBytes = self.blockSize * self.blocksPerChunk + self.blockAlign;
        const buf = allocBuffer[u8](totalBytes);
        const base = buf.asMutPtr().alignUp(self.blockAlign);
        for (var i: usize = 0; i < self.blocksPerChunk; i += 1) {
            const p = ptrCast[*PoolBlockNode](base.byteOffset(cast[isize](i * self.blockSize)));
            _ = new[p] PoolBlockNode(next = self.freeList);
            self.freeList = p;
        }
        self.chunks = new PoolChunk(next = self.chunks, buf = buf);
    }

    public func allocBlock(&self) -> *u8 {
        if (self.freeList == nullptr) {
            self.growChunk();
        }
        const node = self.freeList;
        self.freeList = node->next;
        return ptrCast[*u8](node);
    }

    public func freeBlock(&self, ptr: *u8) -> void {
        if (ptr == nullptr) {
            return;
        }
        const node = ptrCast[*PoolBlockNode](ptr);
        _ = new[node] PoolBlockNode(next = self.freeList);
        self.freeList = node;
    }

    public func __deinit__(&self) -> void {
        var cur = self.chunks;
        self.chunks = nullptr;
        self.freeList = nullptr;
        while (cur != nullptr) {
            const next = cur->next;
            freeBuffer[u8](cur->buf);
            delete cur;
            cur = next;
        }
    }
}
