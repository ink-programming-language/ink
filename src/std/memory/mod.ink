// std.memory — Bump-pointer slab region allocator Arena (docs/std/memory.md).

private comptime const InitialSlabBytes: usize = 4096;
private comptime const MaxSlabBytes: usize = 65536;

private struct ArenaSlab {
    public var next: *ArenaSlab;
    public var buf: mut_slice[u8];
    public var used: usize;
}

private class ArenaTypedSlab {
    public var next: *ArenaTypedSlab;

    public func __construct__(&self, next: *ArenaTypedSlab) -> void {
        self.next = next;
    }

    #[virtual]
    public func release(&self) -> void {}
}

template[T: type]
private class ArenaTypedBuffer : ArenaTypedSlab {
    public var buf: mut_slice[T];

    public func __construct__(&self, next: *ArenaTypedSlab, buf: mut_slice[T]) -> void {
        super(next);
        self.buf = buf;
    }

    #[override]
    public func release(&self) -> void {
        freeBuffer[T](self.buf);
        self.buf = mut_slice[T].fromRawParts(nullptr, 0);
    }
}

#[noncopyable]
public struct Arena {
    private var head: *ArenaSlab;
    private var typedHead: *ArenaTypedSlab;
    private var nextSlabSize: usize;

    public func __construct__(&self) -> void {
        self.head = nullptr;
        self.typedHead = nullptr;
        self.nextSlabSize = InitialSlabBytes;
    }

    public func __move_assign__(&self, other: &Self) -> void {
        if (addrOf(self) == addrOf(other)) {
            return;
        }
        self.reset();
        self.head = other.head;
        self.typedHead = other.typedHead;
        self.nextSlabSize = other.nextSlabSize;
        other.head = nullptr;
        other.typedHead = nullptr;
        other.nextSlabSize = InitialSlabBytes;
    }

    template[T: type]
    public func alloc(&self, count: usize) -> mut_slice[T] {
        if (count == 0) {
            return mut_slice[T].fromRawParts(nullptr, 0);
        }
        comptime if (!typeInfo(T).size.hasValue() || !typeInfo(T).align.hasValue()) ${
            const typedBuf = allocBuffer[T](count);
            const typedNode = new ArenaTypedBuffer[T](next = self.typedHead, buf = typedBuf);
            self.typedHead = typedNode;
            return typedBuf;
        } else ${
            comptime const elemSize: usize = typeInfo(T).size.value();
            comptime const elemAlign: usize = typeInfo(T).align.value();
            comptime const alignMask: usize = elemAlign - 1;
            const maxBytes = cast[usize](isize.MAX);
            if (elemSize > 0 && count > maxBytes / elemSize) {
                // Trigger standard buffer capacity/OOM trap via allocBuffer.
                return allocBuffer[T](count);
            }
            const totalBytes = count * elemSize;

            // Fast path: bump-allocate inside the active slab without heap allocation.
            if (self.head != nullptr) {
                const slab = self.head;
                const curPtr = (*slab).buf.asMutPtr().byteOffset(cast[isize]((*slab).used));
                const pad = (0 - ptrAddr(curPtr)) & alignMask;
                const rem = (*slab).buf.len() - (*slab).used;
                if (pad <= rem && totalBytes <= rem - pad) {
                    const alignedPtr = curPtr.byteOffset(cast[isize](pad));
                    (*slab).used = (*slab).used + pad + totalBytes;
                    return mut_slice[T].fromRawParts(ptrCast[*T](alignedPtr), count);
                }
            }

            // Slow path: allocate a fresh slab (or dedicated slab for oversized requests).
            if (totalBytes > maxBytes - alignMask) {
                // Trigger standard buffer capacity/OOM trap instead of allocating an undersized slab.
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
                    // Keep the current active slab at head so its remaining free space stays reusable.
                    const node = new ArenaSlab(next = (*self.head).next, buf = raw, used = usedBytes);
                    (*self.head).next = node;
                } else {
                    self.head = new ArenaSlab(next = nullptr, buf = raw, used = usedBytes);
                }
                return mut_slice[T].fromRawParts(ptrCast[*T](alignedPtr), count);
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
            return mut_slice[T].fromRawParts(ptrCast[*T](alignedPtr), count);
        }
    }

    public func reset(&self) -> void {
        var cur = self.head;
        self.head = nullptr;
        var typedCur = self.typedHead;
        self.typedHead = nullptr;
        self.nextSlabSize = InitialSlabBytes;
        while (cur != nullptr) {
            const next = (*cur).next;
            freeBuffer[u8]((*cur).buf);
            delete cur;
            cur = next;
        }
        while (typedCur != nullptr) {
            const next = (*typedCur).next;
            (*typedCur).release();
            delete typedCur;
            typedCur = next;
        }
    }

    public func __deinit__(&self) -> void {
        self.reset();
    }
}
