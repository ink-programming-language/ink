// std.memory — Layout, Allocator, Box[T], unified SharedPtr (Rc/Arc) & WeakPtr (Weak/ArcWeak), Arena, PoolAllocator, and raw memory ops.

from std.core import MaybeUninit, Result, alignOf as coreAlignOf, compareBytes as coreCompareBytes, copyNonOverlapping as coreCopyNonOverlapping, copyOverlapping as coreCopyOverlapping, forget as coreForget, isComptime, replace as coreReplace, sizeOf as coreSizeOf, trapCapacityOverflow, writeBytes as coreWriteBytes, zeroed as coreZeroed;
from std.atomic import Atomic, MemoryOrder, atomicThreadFence;
from std.debug import assertMsg, panic;

#[abi("C"), linkImport("__ink_heap_alloc")]
private func rtHeapAlloc(size: usize, align: usize) -> *u8;

#[abi("C"), linkImport("__ink_heap_free")]
private func rtHeapFree(ptr: *u8, size: usize, align: usize) -> void;

#[abi("C"), linkImport("__ink_thread_yield")]
private func rtMemThreadYield() -> void;

// ============================================================================
// Low-level memory operations (canonical implementations live in std.core)
// ============================================================================

template[T: type]
public comptime func sizeOf() -> usize {
    return coreSizeOf[T]();
}

template[T: type]
public comptime func alignOf() -> usize {
    return coreAlignOf[T]();
}

template[T: type]
public func copyNonOverlapping(dst: *T, src: *const T, count: usize) -> void {
    coreCopyNonOverlapping[T](dst, src, count);
}

template[T: type]
public func copyOverlapping(dst: *T, src: *const T, count: usize) -> void {
    coreCopyOverlapping[T](dst, src, count);
}

public func writeBytes(dst: *u8, value: u8, count: usize) -> void {
    coreWriteBytes(dst, value, count);
}

public func compareBytes(a: *const u8, b: *const u8, count: usize) -> i32 {
    return coreCompareBytes(a, b, count);
}

template[T: type] where (isUnmanaged(T))
public func zeroed() -> T {
    return coreZeroed[T]();
}

template[T: type] where (isMovable(T))
public func replace(dst: &T, src: T) -> T {
    return coreReplace[T](dst, move(src));
}

template[T: type] where (isMovable(T))
public func forget(value: T) -> void {
    coreForget[T](move(value));
}

// ============================================================================
// Layout and Allocator abstraction
// ============================================================================

public struct Layout {
    private var sizeVal: usize;
    private var alignVal: usize;

    public func __construct__(&self, size: usize, align: usize) -> void {
        assertMsg(align > 0 && (align & (align - 1)) == 0, "Layout alignment must be a power of two");
        assertMsg(size <= cast[usize](isize.MAX) - (align - 1), "Layout size exceeds maximum aligned allocation size");
        self.sizeVal = size;
        self.alignVal = align;
    }

    public func size(&const self) -> usize {
        return self.sizeVal;
    }

    public func align(&const self) -> usize {
        return self.alignVal;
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
        comptime const maxTotal: usize = cast[usize](isize.MAX) - (a - 1);
        if (s > 0 && count > maxTotal / s) {
            return optional[Self]();
        }
        return optional[Self](Self(s * count, a));
    }

    public func __eq__(&const self, other: &const Self) -> bool {
        return self.sizeVal == other.sizeVal && self.alignVal == other.alignVal;
    }
}

public func allocateZeroed(alloc: &Allocator, layout: Layout) -> *u8 {
    const ptr = alloc.allocate(layout);
    if (ptr != nullptr && layout.size() > 0) {
        coreWriteBytes(ptr, 0, layout.size());
    }
    return ptr;
}

public func reallocate(alloc: &Allocator, ptr: *u8, oldLayout: Layout, newLayout: Layout) -> *u8 {
    if (newLayout.size() == 0) {
        alloc.deallocate(ptr, oldLayout);
        return nullptr;
    }
    const next = alloc.allocate(newLayout);
    if (next == nullptr) {
        return nullptr;
    }
    if (ptr != nullptr && oldLayout.size() > 0) {
        const copyLen = if (oldLayout.size() < newLayout.size()) oldLayout.size() else newLayout.size();
        coreCopyNonOverlapping[u8](next, ptrCast[*const u8](ptr), copyLen);
        alloc.deallocate(ptr, oldLayout);
    }
    return next;
}

public interface Allocator {
    func allocate(&self, layout: Layout) -> *u8;
    func deallocate(&self, ptr: *u8, layout: Layout) -> void;
}

public struct GlobalAllocator : Allocator {
    public func __construct__(&self) -> void {}

    public func allocate(&self, layout: Layout) -> *u8 {
        if (layout.size() == 0) {
            return nullptr;
        }
        return rtHeapAlloc(layout.size(), layout.align());
    }

    public func deallocate(&self, ptr: *u8, layout: Layout) -> void {
        if (ptr != nullptr && layout.size() > 0) {
            rtHeapFree(ptr, layout.size(), layout.align());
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

    // Disallow take() on non-final polymorphic classes to prevent object slicing and sized-free mismatch.
    comptime if (isMovable(T) && (typeInfo(T).kind != TypeKind.Class || typeInfo(T).isFinal)) ${
        public func take(self) -> T {
            var owned = move(self);
            const p = owned.ptr;
            owned.ptr = nullptr;
            assertMsg(p != nullptr, "Box.take on moved-from Box");
            if (isComptime()) {
                comptime if (isCopyConstructible(T)) ${
                    var copy: T = *p;
                    delete p;
                    return move(copy);
                } else ${
                    panic("Box.take of non-copyable T is not supported in comptime");
                }
            }
            var slot = MaybeUninit[T].uninit();
            comptime const s: usize = typeInfo(T).size.value();
            comptime const a: usize = typeInfo(T).align.value();
            if (s > 0) {
                coreCopyNonOverlapping[u8](ptrCast[*u8](slot.asMutPtr()), ptrCast[*const u8](p), s);
                rtHeapFree(ptrCast[*u8](p), s, a);
            }
            return move(slot).assumeInit();
        }
    }

    comptime if (isCopyConstructible(T)) ${
        public func clone(&const self) -> Self {
            assertMsg(self.ptr != nullptr, "Box.clone on moved-from Box");
            return Self(new T(*self.ptr));
        }
    }

    comptime if (hasEq(T)) ${
        public func __eq__(&const self, other: &const Self) -> bool {
            if (self.ptr == other.ptr) {
                return true;
            }
            if (self.ptr == nullptr || other.ptr == nullptr) {
                return false;
            }
            return *self.ptr == *other.ptr;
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
// Unified SharedPtr[T, IsAtomic] & WeakPtr[T, IsAtomic]
// Rc[T] = SharedPtr[T, false], Arc[T] = SharedPtr[T, true]
// ============================================================================

private comptime const MaxRefCount: usize = cast[usize](isize.MAX);

template[T: type, IsAtomic: bool]
private struct SharedInner {
    comptime if (IsAtomic) ${
        public var strong: Atomic[usize];
        public var weak: Atomic[usize];
    } else ${
        public var strong: usize;
        public var weak: usize;
    }
    public var payload: MaybeUninit[T];

    public func __construct__(&self) -> void {
        comptime if (IsAtomic) ${
            self.strong = Atomic[usize](1);
            self.weak = Atomic[usize](1);
        } else ${
            self.strong = 1;
            self.weak = 1;
        }
        self.payload = MaybeUninit[T].uninit();
    }
}

template[T: type, IsAtomic: bool]
public struct SharedPtr {
    private var inner: *SharedInner[T, IsAtomic];

    func __construct__(&self, inner: *SharedInner[T, IsAtomic]) -> void {
        self.inner = inner;
    }

    template[Args: type...]
    public static func make(forward args: Args...) -> Self {
        const node = new SharedInner[T, IsAtomic]();
        _ = node->payload.emplace(forward(args)...);
        return Self(node);
    }

    comptime if (isMovable(T)) ${
        public static func fromValue(value: T) -> Self {
            const node = new SharedInner[T, IsAtomic]();
            _ = node->payload.write(move(value));
            return Self(node);
        }
    }

    public func strongCount(&const self) -> usize {
        if (self.inner == nullptr) { return 0; }
        comptime if (IsAtomic) ${
            return self.inner->strong.load(MemoryOrder.Acquire);
        } else ${
            return self.inner->strong;
        }
    }

    public func weakCount(&const self) -> usize {
        if (self.inner == nullptr) { return 0; }
        comptime if (IsAtomic) ${
            const w = self.inner->weak.load(MemoryOrder.Acquire);
            if (w == usize.MAX || w == 0) {
                return 0;
            }
            return w - 1;
        } else ${
            return if (self.inner->weak > 0) (self.inner->weak - 1) else cast[usize](0);
        }
    }

    public func asPtr(&const self) -> *const T {
        if (self.inner == nullptr) {
            return nullptr;
        }
        return self.inner->payload.asPtr();
    }

    public func get(&const self) -> &const T {
        assertMsg(self.inner != nullptr, "SharedPtr.get on moved-from pointer");
        return self.inner->payload.assumeInitRef();
    }

    public func ptrEq(&const self, other: &const Self) -> bool {
        return self.inner == other.inner;
    }

    comptime if (hasEq(T)) ${
        public func __eq__(&const self, other: &const Self) -> bool {
            if (self.inner == other.inner) {
                return true;
            }
            if (self.inner == nullptr || other.inner == nullptr) {
                return false;
            }
            return self.inner->payload.assumeInitRef() == other.inner->payload.assumeInitRef();
        }
    }

    public func getMut(&self) -> *T {
        if (self.inner == nullptr) {
            return nullptr;
        }
        comptime if (IsAtomic) ${
            // Acquire weak lock (1 -> usize.MAX) so no concurrent downgrade/upgrade can race with our check.
            if (!self.inner->weak.compareExchange(1, usize.MAX, MemoryOrder.Acquire, MemoryOrder.Relaxed)) {
                return nullptr;
            }
            const isUnique = self.inner->strong.load(MemoryOrder.Acquire) == 1;
            self.inner->weak.store(1, MemoryOrder.Release);
            if (isUnique) {
                return self.inner->payload.asMutPtr();
            }
            return nullptr;
        } else ${
            if (self.inner->strong == 1 && self.inner->weak == 1) {
                return self.inner->payload.asMutPtr();
            }
            return nullptr;
        }
    }

    public func __deref__(&const self) -> &const T {
        assertMsg(self.inner != nullptr, "SharedPtr.__deref__ on moved-from pointer");
        return self.inner->payload.assumeInitRef();
    }

    private static func incStrong(node: *SharedInner[T, IsAtomic]) -> void {
        comptime if (IsAtomic) ${
            const prev = node->strong.fetchAdd(1, MemoryOrder.Relaxed);
            if (prev >= MaxRefCount) {
                trapCapacityOverflow();
            }
        } else ${
            if (node->strong >= MaxRefCount) {
                trapCapacityOverflow();
            }
            node->strong += 1;
        }
    }

    public func clone(&const self) -> Self {
        if (self.inner != nullptr) {
            Self.incStrong(self.inner);
        }
        return Self(self.inner);
    }

    public func downgrade(&const self) -> WeakPtr[T, IsAtomic] {
        if (self.inner == nullptr) {
            return WeakPtr[T, IsAtomic]();
        }
        comptime if (IsAtomic) ${
            var cur = self.inner->weak.load(MemoryOrder.Relaxed);
            while (true) {
                if (cur == usize.MAX) {
                    rtMemThreadYield();
                    cur = self.inner->weak.load(MemoryOrder.Relaxed);
                    continue;
                }
                if (cur >= MaxRefCount) {
                    trapCapacityOverflow();
                }
                const (ok, observed) = self.inner->weak.compareExchangeWeakObserved(cur, cur + 1, MemoryOrder.Acquire, MemoryOrder.Relaxed);
                if (ok) {
                    break;
                }
                cur = observed;
            }
        } else ${
            if (self.inner->weak >= MaxRefCount) {
                trapCapacityOverflow();
            }
            self.inner->weak += 1;
        }
        return WeakPtr[T, IsAtomic](self.inner);
    }

    public func __copy__(&const self) -> Self {
        return self.clone();
    }

    public func __assign__(&self, other: &const Self) -> void {
        const next = other.inner;
        if (self.inner == next) {
            return;
        }
        if (next != nullptr) {
            Self.incStrong(next);
        }
        self.release();
        self.inner = next;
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
        comptime if (IsAtomic) ${
            if (node->strong.fetchSub(1, MemoryOrder.Release) == 1) {
                atomicThreadFence(MemoryOrder.Acquire);
                node->payload.assumeInitDrop();
                if (node->weak.fetchSub(1, MemoryOrder.Release) == 1) {
                    atomicThreadFence(MemoryOrder.Acquire);
                    delete node;
                }
            }
        } else ${
            node->strong -= 1;
            if (node->strong == 0) {
                node->payload.assumeInitDrop();
                node->weak -= 1;
                if (node->weak == 0) {
                    delete node;
                }
            }
        }
    }

    public func __deinit__(&self) -> void {
        self.release();
    }
}

template[T: type, IsAtomic: bool]
public struct WeakPtr {
    private var inner: *SharedInner[T, IsAtomic];

    public func __construct__(&self) -> void {
        self.inner = nullptr;
    }

    func __construct__(&self, inner: *SharedInner[T, IsAtomic]) -> void {
        self.inner = inner;
    }

    public func strongCount(&const self) -> usize {
        if (self.inner == nullptr) { return 0; }
        comptime if (IsAtomic) ${
            return self.inner->strong.load(MemoryOrder.Acquire);
        } else ${
            return self.inner->strong;
        }
    }

    public func weakCount(&const self) -> usize {
        if (self.inner == nullptr) { return 0; }
        comptime if (IsAtomic) ${
            const s = self.inner->strong.load(MemoryOrder.Acquire);
            const w = self.inner->weak.load(MemoryOrder.Acquire);
            if (w == usize.MAX) {
                return 0;
            }
            if (s > 0) {
                return if (w > 0) (w - 1) else cast[usize](0);
            }
            return w;
        } else ${
            if (self.inner->strong > 0) {
                return if (self.inner->weak > 0) (self.inner->weak - 1) else cast[usize](0);
            }
            return self.inner->weak;
        }
    }

    public func ptrEq(&const self, other: &const Self) -> bool {
        return self.inner == other.inner;
    }

    public func upgrade(&const self) -> optional[SharedPtr[T, IsAtomic]] {
        if (self.inner == nullptr) {
            return optional[SharedPtr[T, IsAtomic]]();
        }
        comptime if (IsAtomic) ${
            var cur = self.inner->strong.load(MemoryOrder.Relaxed);
            while (cur != 0) {
                if (cur >= MaxRefCount) {
                    trapCapacityOverflow();
                }
                const (ok, observed) = self.inner->strong.compareExchangeWeakObserved(cur, cur + 1, MemoryOrder.Acquire, MemoryOrder.Relaxed);
                if (ok) {
                    return optional[SharedPtr[T, IsAtomic]](SharedPtr[T, IsAtomic](self.inner));
                }
                cur = observed;
            }
            return optional[SharedPtr[T, IsAtomic]]();
        } else ${
            if (self.inner->strong == 0) {
                return optional[SharedPtr[T, IsAtomic]]();
            }
            if (self.inner->strong >= MaxRefCount) {
                trapCapacityOverflow();
            }
            self.inner->strong += 1;
            return optional[SharedPtr[T, IsAtomic]](SharedPtr[T, IsAtomic](self.inner));
        }
    }

    private static func incWeak(node: *SharedInner[T, IsAtomic]) -> void {
        comptime if (IsAtomic) ${
            const prev = node->weak.fetchAdd(1, MemoryOrder.Relaxed);
            if (prev >= MaxRefCount) {
                trapCapacityOverflow();
            }
        } else ${
            if (node->weak >= MaxRefCount) {
                trapCapacityOverflow();
            }
            node->weak += 1;
        }
    }

    public func clone(&const self) -> Self {
        if (self.inner != nullptr) {
            Self.incWeak(self.inner);
        }
        return Self(self.inner);
    }

    public func __copy__(&const self) -> Self {
        return self.clone();
    }

    public func __assign__(&self, other: &const Self) -> void {
        const next = other.inner;
        if (self.inner == next) {
            return;
        }
        if (next != nullptr) {
            Self.incWeak(next);
        }
        self.release();
        self.inner = next;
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
        comptime if (IsAtomic) ${
            if (node->weak.fetchSub(1, MemoryOrder.Release) == 1) {
                atomicThreadFence(MemoryOrder.Acquire);
                delete node;
            }
        } else ${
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

template[T: type, IsAtomic: bool] where (isMovable(T) && (typeInfo(T).kind != TypeKind.Class || typeInfo(T).isFinal))
extend SharedPtr[T, IsAtomic] {
    #[allow(manual_move)]
    public func tryUnwrap(self) -> Result[T, Self] {
        var owned = move(self);
        if (owned.inner == nullptr) {
            return Result[T, Self].err(move(owned));
        }
        const node = owned.inner;
        comptime if (IsAtomic) ${
            if (!node->strong.compareExchange(1, 0, MemoryOrder.Acquire, MemoryOrder.Relaxed)) {
                return Result[T, Self].err(move(owned));
            }
            owned.inner = nullptr;
            var val = move(*node->payload.asMutPtr());
            if (node->weak.fetchSub(1, MemoryOrder.Release) == 1) {
                atomicThreadFence(MemoryOrder.Acquire);
                delete node;
            }
            return Result[T, Self].ok(move(val));
        } else ${
            if (node->strong != 1) {
                return Result[T, Self].err(move(owned));
            }
            node->strong = 0;
            owned.inner = nullptr;
            var val = move(*node->payload.asMutPtr());
            node->weak -= 1;
            if (node->weak == 0) {
                delete node;
            }
            return Result[T, Self].ok(move(val));
        }
    }
}

template[T: type]
public using Rc = SharedPtr[T, false];

template[T: type]
public using Weak = WeakPtr[T, false];

template[T: type]
public using Arc = SharedPtr[T, true];

template[T: type]
public using ArcWeak = WeakPtr[T, true];

// ============================================================================
// Arena — Bump-pointer slab region allocator implementing Allocator
// ============================================================================

private comptime const InitialSlabBytes: usize = 4096;
private comptime const MaxSlabBytes: usize = 65536;

private struct ArenaSlab {
    public var next: *ArenaSlab;
    public var capWords: usize;
    public var payloadCap: usize;
    public var used: usize;
}

private comptime const ArenaSlabHeaderBytes: usize = (typeInfo(ArenaSlab).size.value() + 7) & ~cast[usize](7);
private const nextArenaInstanceId: Atomic[u64] = Atomic[u64](1);

private func allocArenaSlab(next: *ArenaSlab, payloadBytes: usize) -> *ArenaSlab {
    const totalOpt = payloadBytes.checkedAdd(ArenaSlabHeaderBytes);
    if (!totalOpt.hasValue() || totalOpt.value() > cast[usize](isize.MAX) - 7) {
        trapCapacityOverflow();
    }
    const words = (totalOpt.value() + 7) >> 3;
    const raw = allocBuffer[u64](words);
    const slab = ptrCast[*ArenaSlab](raw.asMutPtr());
    _ = new[slab] ArenaSlab(next = next, capWords = words, payloadCap = words * 8 - ArenaSlabHeaderBytes, used = 0);
    return slab;
}

private func freeArenaSlab(slab: *ArenaSlab) -> void {
    const words = (*slab).capWords;
    freeBuffer[u64](mut_slice[u64].fromRawParts(ptrCast[*u64](slab), words));
}

private func arenaSlabPayloadBase(slab: *ArenaSlab) -> *u8 {
    return ptrCast[*u8](slab).byteOffset(cast[isize](ArenaSlabHeaderBytes));
}

private func arenaListContains(head: *ArenaSlab, target: *ArenaSlab) -> bool {
    if (target == nullptr) {
        return true;
    }
    var cur = head;
    while (cur != nullptr) {
        if (cur == target) {
            return true;
        }
        cur = (*cur).next;
    }
    return false;
}

public struct ArenaCheckpoint {
    var arenaId: u64;
    var generation: u64;
    var slab: *ArenaSlab;
    var used: usize;
    var oversized: *ArenaSlab;
    var nextSlabSize: usize;
}

#[noncopyable]
public struct Arena : Allocator {
    private var id: u64;
    private var generation: u64;
    private var head: *ArenaSlab;
    private var oversized: *ArenaSlab;
    private var nextSlabSize: usize;

    public func __construct__(&self) -> void {
        self.id = if (isComptime()) cast[u64](1) else nextArenaInstanceId.fetchAdd(1, MemoryOrder.Relaxed);
        self.generation = 0;
        self.head = nullptr;
        self.oversized = nullptr;
        self.nextSlabSize = InitialSlabBytes;
    }

    public func __move_assign__(&self, other: &Self) -> void {
        if (addrOf(self) == addrOf(other)) {
            return;
        }
        self.reset();
        self.id = other.id;
        self.generation = other.generation;
        self.head = other.head;
        self.oversized = other.oversized;
        self.nextSlabSize = other.nextSlabSize;
        other.head = nullptr;
        other.oversized = nullptr;
        other.nextSlabSize = InitialSlabBytes;
        other.generation += 1;
    }

    private func allocRawBytes(&self, totalBytes: usize, elemAlign: usize) -> *u8 {
        const alignMask = elemAlign - 1;
        const maxBytes = cast[usize](isize.MAX);
        if (self.head != nullptr) {
            const slab = self.head;
            const curPtr = arenaSlabPayloadBase(slab).byteOffset(cast[isize]((*slab).used));
            const pad = (0 - ptrAddr(curPtr)) & alignMask;
            const rem = (*slab).payloadCap - (*slab).used;
            if (pad <= rem && totalBytes <= rem - pad) {
                const alignedPtr = curPtr.byteOffset(cast[isize](pad));
                (*slab).used = (*slab).used + pad + totalBytes;
                return alignedPtr;
            }
        }
        if (totalBytes > maxBytes - alignMask) {
            trapCapacityOverflow();
        }
        const neededBytes = totalBytes + alignMask;
        if (neededBytes > self.nextSlabSize) {
            const slab = allocArenaSlab(self.oversized, neededBytes);
            const base = arenaSlabPayloadBase(slab);
            const pad = (0 - ptrAddr(base)) & alignMask;
            const alignedPtr = base.byteOffset(cast[isize](pad));
            (*slab).used = pad + totalBytes;
            self.oversized = slab;
            return alignedPtr;
        }
        const slabBytes = self.nextSlabSize;
        if (self.nextSlabSize < MaxSlabBytes) {
            self.nextSlabSize = self.nextSlabSize * 2;
        }
        const slab = allocArenaSlab(self.head, slabBytes);
        const base = arenaSlabPayloadBase(slab);
        const pad = (0 - ptrAddr(base)) & alignMask;
        const alignedPtr = base.byteOffset(cast[isize](pad));
        (*slab).used = pad + totalBytes;
        self.head = slab;
        return alignedPtr;
    }

    public func allocate(&self, layout: Layout) -> *u8 {
        if (layout.size() == 0) {
            return nullptr;
        }
        return self.allocRawBytes(layout.size(), layout.align());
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
            trapCapacityOverflow();
        }
        const alignedPtr = self.allocRawBytes(count * elemSize, elemAlign);
        return mut_slice[T].fromRawParts(ptrCast[*T](alignedPtr), count);
    }

    template[T: type, Args: type...] where (isUnmanaged(T))
    public func create(&self, forward args: Args...) -> *T {
        const slot = self.alloc[T](1);
        return new[slot.asMutPtr()] T(forward(args)...);
    }

    template[T: type] where (isUnmanaged(T) && isCopyConstructible(T))
    public func allocSliceCopy(&self, src: slice[T]) -> mut_slice[T] {
        const n = src.len();
        const dst = self.alloc[T](n);
        if (n > 0) {
            std.core.copyNonOverlapping[T](dst.asMutPtr(), src.asPtr(), n);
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
        var ov = self.oversized;
        while (ov != nullptr) {
            total += (*ov).used;
            ov = (*ov).next;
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
        var ov = self.oversized;
        while (ov != nullptr) {
            count += 1;
            ov = (*ov).next;
        }
        return count;
    }

    public func checkpoint(&const self) -> ArenaCheckpoint {
        if (self.head == nullptr) {
            return ArenaCheckpoint(arenaId = self.id, generation = self.generation, slab = nullptr, used = 0, oversized = self.oversized, nextSlabSize = self.nextSlabSize);
        }
        return ArenaCheckpoint(arenaId = self.id, generation = self.generation, slab = self.head, used = (*self.head).used, oversized = self.oversized, nextSlabSize = self.nextSlabSize);
    }

    public func rewind(&self, mark: ArenaCheckpoint) -> void {
        assertMsg(mark.arenaId == self.id, "Arena.rewind called with checkpoint from another Arena");
        assertMsg(mark.generation == self.generation, "Arena.rewind called with stale checkpoint after reset");
        assertMsg(arenaListContains(self.head, mark.slab) && arenaListContains(self.oversized, mark.oversized), "Arena.rewind called with invalidated checkpoint");
        if (mark.slab != nullptr) {
            assertMsg(mark.used <= (*mark.slab).payloadCap, "Arena.rewind checkpoint offset out of bounds");
            if (self.head == mark.slab) {
                assertMsg(mark.used <= (*self.head).used, "Arena.rewind cannot advance past current arena position");
            }
        }
        while (self.head != nullptr && self.head != mark.slab) {
            const next = (*self.head).next;
            freeArenaSlab(self.head);
            self.head = next;
        }
        while (self.oversized != nullptr && self.oversized != mark.oversized) {
            const next = (*self.oversized).next;
            freeArenaSlab(self.oversized);
            self.oversized = next;
        }
        if (self.head != nullptr) {
            (*self.head).used = mark.used;
            self.nextSlabSize = mark.nextSlabSize;
        } else {
            self.nextSlabSize = InitialSlabBytes;
        }
    }

    public func reset(&self) -> void {
        var cur = self.head;
        self.head = nullptr;
        while (cur != nullptr) {
            const next = (*cur).next;
            freeArenaSlab(cur);
            cur = next;
        }
        var ov = self.oversized;
        self.oversized = nullptr;
        while (ov != nullptr) {
            const next = (*ov).next;
            freeArenaSlab(ov);
            ov = next;
        }
        self.nextSlabSize = InitialSlabBytes;
        self.generation += 1;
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
    public var capWords: usize;
}

private comptime const PoolChunkHeaderBytes: usize = (typeInfo(PoolChunk).size.value() + 7) & ~cast[usize](7);

#[noncopyable]
public struct PoolAllocator : Allocator {
    private var blockSizeVal: usize;
    private var blockAlignVal: usize;
    private var blocksPerChunk: usize;
    private var freeList: *PoolBlockNode;
    private var chunks: *PoolChunk;

    public func __construct__(&self, blockSize: usize, blockAlign: usize = 8, blocksPerChunk: usize = 64) -> void {
        if (blockAlign == 0 || (blockAlign & (blockAlign - 1)) != 0) {
            panic("PoolAllocator alignment must be a power of two");
        }
        comptime const minSize = typeInfo(PoolBlockNode).size.value();
        comptime const minAlign = typeInfo(PoolBlockNode).align.value();
        const align = if (blockAlign < minAlign) minAlign else blockAlign;
        const rawSize = if (blockSize < minSize) minSize else blockSize;
        const paddedOpt = rawSize.checkedAdd(align - 1);
        if (!paddedOpt.hasValue()) {
            trapCapacityOverflow();
        }
        const size = paddedOpt.value() & ~(align - 1);
        const perChunk = if (blocksPerChunk == 0) cast[usize](64) else blocksPerChunk;
        const spanOpt = size.checkedMul(perChunk);
        if (!spanOpt.hasValue()) {
            trapCapacityOverflow();
        }
        const totalOpt = spanOpt.value().checkedAdd(align);
        if (!totalOpt.hasValue()) {
            trapCapacityOverflow();
        }
        const allocOpt = totalOpt.value().checkedAdd(PoolChunkHeaderBytes);
        if (!allocOpt.hasValue() || allocOpt.value() > cast[usize](isize.MAX) - 7) {
            trapCapacityOverflow();
        }
        self.blockSizeVal = size;
        self.blockAlignVal = align;
        self.blocksPerChunk = perChunk;
        self.freeList = nullptr;
        self.chunks = nullptr;
    }

    public func blockSize(&const self) -> usize { return self.blockSizeVal; }
    public func blockAlign(&const self) -> usize { return self.blockAlignVal; }

    public func chunkCount(&const self) -> usize {
        var count: usize = 0;
        var cur = self.chunks;
        while (cur != nullptr) {
            count += 1;
            cur = cur->next;
        }
        return count;
    }

    public func __move_assign__(&self, other: &Self) -> void {
        if (addrOf(self) == addrOf(other)) {
            return;
        }
        self.releaseAll();
        self.blockSizeVal = other.blockSizeVal;
        self.blockAlignVal = other.blockAlignVal;
        self.blocksPerChunk = other.blocksPerChunk;
        self.freeList = other.freeList;
        self.chunks = other.chunks;
        other.freeList = nullptr;
        other.chunks = nullptr;
    }

    private func growChunk(&self) -> void {
        const spanOpt = self.blockSizeVal.checkedMul(self.blocksPerChunk);
        if (!spanOpt.hasValue()) {
            trapCapacityOverflow();
        }
        const totalOpt = spanOpt.value().checkedAdd(self.blockAlignVal);
        if (!totalOpt.hasValue()) {
            trapCapacityOverflow();
        }
        const allocOpt = totalOpt.value().checkedAdd(PoolChunkHeaderBytes);
        if (!allocOpt.hasValue() || allocOpt.value() > cast[usize](isize.MAX) - 7) {
            trapCapacityOverflow();
        }
        const words = (allocOpt.value() + 7) >> 3;
        const raw = allocBuffer[u64](words);
        const chunk = ptrCast[*PoolChunk](raw.asMutPtr());
        _ = new[chunk] PoolChunk(next = self.chunks, capWords = words);
        const base = ptrCast[*u8](chunk).byteOffset(cast[isize](PoolChunkHeaderBytes)).alignUp(self.blockAlignVal);
        for (var i: usize = 0; i < self.blocksPerChunk; i += 1) {
            const p = ptrCast[*PoolBlockNode](base.byteOffset(cast[isize](i * self.blockSizeVal)));
            _ = new[p] PoolBlockNode(next = self.freeList);
            self.freeList = p;
        }
        self.chunks = chunk;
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

    public func allocate(&self, layout: Layout) -> *u8 {
        if (layout.size() == 0) {
            return nullptr;
        }
        if (layout.size() > self.blockSizeVal || layout.align() > self.blockAlignVal) {
            return nullptr;
        }
        return self.allocBlock();
    }

    public func deallocate(&self, ptr: *u8, layout: Layout) -> void {
        _ = layout;
        self.freeBlock(ptr);
    }

    public func reset(&self) -> void {
        self.releaseAll();
    }

    private func releaseAll(&self) -> void {
        var cur = self.chunks;
        self.chunks = nullptr;
        self.freeList = nullptr;
        while (cur != nullptr) {
            const next = cur->next;
            const words = cur->capWords;
            freeBuffer[u64](mut_slice[u64].fromRawParts(ptrCast[*u64](cur), words));
            cur = next;
        }
    }

    public func __deinit__(&self) -> void {
        self.releaseAll();
    }
}
