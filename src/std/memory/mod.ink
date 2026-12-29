// std.memory — Region allocator Arena (docs/std/memory.md).

private struct ArenaChunk {
    public var next: *ArenaChunk;
    public var buf: mut_slice[u8];
}

#[noncopyable]
public struct Arena {
    private var head: *ArenaChunk;

    public func __construct__(&self) -> void {
        self.head = nullptr;
    }

    public func __move_assign__(&self, other: &Self) -> void {
        if (addrOf(self) == addrOf(other)) {
            return;
        }
        self.reset();
        self.head = other.head;
        other.head = nullptr;
    }

    template[T: type]
    public func alloc(&self, count: usize) -> mut_slice[T] {
        if (count == 0) {
            return mut_slice[T].fromRawParts(nullptr, 0);
        }
        comptime const elemSize: usize = typeInfo(T).size.value();
        comptime const elemAlign: usize = typeInfo(T).align.value();
        const maxBytes = cast[usize](isize.MAX);
        if (elemSize > 0 && count > maxBytes / elemSize) {
            // Trigger standard buffer capacity/OOM trap via allocBuffer.
            return allocBuffer[T](count);
        }
        const totalBytes = count * elemSize;
        var pad: usize = 0;
        if (elemAlign > 1) {
            pad = elemAlign - 1;
        }
        if (totalBytes > maxBytes - pad) {
            // Trigger standard buffer capacity/OOM trap instead of allocating an undersized chunk.
            _ = allocBuffer[u8](usize.MAX);
        }
        const allocSize = totalBytes + pad;
        const raw = allocBuffer[u8](allocSize);
        const node = new ArenaChunk(next = self.head, buf = raw);
        self.head = node;
        const alignedBytePtr = raw.asMutPtr().alignUp(elemAlign);
        return mut_slice[T].fromRawParts(ptrCast[*T](alignedBytePtr), count);
    }

    public func reset(&self) -> void {
        var cur = self.head;
        self.head = nullptr;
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
