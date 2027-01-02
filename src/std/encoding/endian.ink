// std.encoding.endian — Little-endian & big-endian primitive encoding/decoding and symmetric binary cursors.

from std.core import Debug, Display, Error, Result, TextSink, trapBoundsCheck;
from std.collections import List;

public struct EndianError : Error, Display, Debug {
    public var msg: string;

    public func __construct__(&self, msg: string) -> void {
        self.msg = move(msg);
    }

    public func message(&const self) -> string { return self.msg; }
    public func code(&const self) -> i32 { return 1; }
    public func formatTo(&const self, out: &TextSink) -> void { out.writeStr(self.msg); }
    public func debugTo(&const self, out: &TextSink) -> void {
        out.writeStr("EndianError(\"");
        out.writeStr(self.msg);
        out.writeStr("\")");
    }
    public func __eq__(&const self, other: &const Self) -> bool { return self.msg == other.msg; }
}

// ============================================================================
// Little-endian read / write
// ============================================================================

public func readU16Le(b: slice[u8]) -> u16 {
    if (b.len() < 2) { trapBoundsCheck(); }
    return cast[u16](b.getUnchecked(0)) | (cast[u16](b.getUnchecked(1)) << 8);
}

public func readU32Le(b: slice[u8]) -> u32 {
    if (b.len() < 4) { trapBoundsCheck(); }
    return cast[u32](b.getUnchecked(0)) | (cast[u32](b.getUnchecked(1)) << 8) | (cast[u32](b.getUnchecked(2)) << 16) | (cast[u32](b.getUnchecked(3)) << 24);
}

public func readU64Le(b: slice[u8]) -> u64 {
    if (b.len() < 8) { trapBoundsCheck(); }
    const lo = cast[u64](b.getUnchecked(0)) | (cast[u64](b.getUnchecked(1)) << 8) | (cast[u64](b.getUnchecked(2)) << 16) | (cast[u64](b.getUnchecked(3)) << 24);
    const hi = cast[u64](b.getUnchecked(4)) | (cast[u64](b.getUnchecked(5)) << 8) | (cast[u64](b.getUnchecked(6)) << 16) | (cast[u64](b.getUnchecked(7)) << 24);
    return lo | (hi << 32);
}

public func readI16Le(b: slice[u8]) -> i16 { return cast[i16](readU16Le(b)); }
public func readI32Le(b: slice[u8]) -> i32 { return cast[i32](readU32Le(b)); }
public func readI64Le(b: slice[u8]) -> i64 { return cast[i64](readU64Le(b)); }
public func readF32Le(b: slice[u8]) -> f32 { return f32.fromBits(readU32Le(b)); }
public func readF64Le(b: slice[u8]) -> f64 { return f64.fromBits(readU64Le(b)); }

public func writeU16Le(dst: mut_slice[u8], v: u16) -> void {
    if (dst.len() < 2) { trapBoundsCheck(); }
    dst.getUnchecked(0) = cast[u8](v & 0xFF);
    dst.getUnchecked(1) = cast[u8]((v >> 8) & 0xFF);
}

public func writeU32Le(dst: mut_slice[u8], v: u32) -> void {
    if (dst.len() < 4) { trapBoundsCheck(); }
    dst.getUnchecked(0) = cast[u8](v & 0xFF);
    dst.getUnchecked(1) = cast[u8]((v >> 8) & 0xFF);
    dst.getUnchecked(2) = cast[u8]((v >> 16) & 0xFF);
    dst.getUnchecked(3) = cast[u8]((v >> 24) & 0xFF);
}

public func writeU64Le(dst: mut_slice[u8], v: u64) -> void {
    if (dst.len() < 8) { trapBoundsCheck(); }
    dst.getUnchecked(0) = cast[u8](v & 0xFF);
    dst.getUnchecked(1) = cast[u8]((v >> 8) & 0xFF);
    dst.getUnchecked(2) = cast[u8]((v >> 16) & 0xFF);
    dst.getUnchecked(3) = cast[u8]((v >> 24) & 0xFF);
    dst.getUnchecked(4) = cast[u8]((v >> 32) & 0xFF);
    dst.getUnchecked(5) = cast[u8]((v >> 40) & 0xFF);
    dst.getUnchecked(6) = cast[u8]((v >> 48) & 0xFF);
    dst.getUnchecked(7) = cast[u8]((v >> 56) & 0xFF);
}

public func writeI16Le(dst: mut_slice[u8], v: i16) -> void { writeU16Le(dst, cast[u16](v)); }
public func writeI32Le(dst: mut_slice[u8], v: i32) -> void { writeU32Le(dst, cast[u32](v)); }
public func writeI64Le(dst: mut_slice[u8], v: i64) -> void { writeU64Le(dst, cast[u64](v)); }
public func writeF32Le(dst: mut_slice[u8], v: f32) -> void { writeU32Le(dst, v.toBits()); }
public func writeF64Le(dst: mut_slice[u8], v: f64) -> void { writeU64Le(dst, v.toBits()); }

// ============================================================================
// Big-endian (network byte order) read / write
// ============================================================================

public func readU16Be(b: slice[u8]) -> u16 {
    if (b.len() < 2) { trapBoundsCheck(); }
    return (cast[u16](b.getUnchecked(0)) << 8) | cast[u16](b.getUnchecked(1));
}

public func readU32Be(b: slice[u8]) -> u32 {
    if (b.len() < 4) { trapBoundsCheck(); }
    return (cast[u32](b.getUnchecked(0)) << 24) | (cast[u32](b.getUnchecked(1)) << 16) | (cast[u32](b.getUnchecked(2)) << 8) | cast[u32](b.getUnchecked(3));
}

public func readU64Be(b: slice[u8]) -> u64 {
    if (b.len() < 8) { trapBoundsCheck(); }
    const hi = (cast[u64](b.getUnchecked(0)) << 24) | (cast[u64](b.getUnchecked(1)) << 16) | (cast[u64](b.getUnchecked(2)) << 8) | cast[u64](b.getUnchecked(3));
    const lo = (cast[u64](b.getUnchecked(4)) << 24) | (cast[u64](b.getUnchecked(5)) << 16) | (cast[u64](b.getUnchecked(6)) << 8) | cast[u64](b.getUnchecked(7));
    return (hi << 32) | lo;
}

public func readI16Be(b: slice[u8]) -> i16 { return cast[i16](readU16Be(b)); }
public func readI32Be(b: slice[u8]) -> i32 { return cast[i32](readU32Be(b)); }
public func readI64Be(b: slice[u8]) -> i64 { return cast[i64](readU64Be(b)); }
public func readF32Be(b: slice[u8]) -> f32 { return f32.fromBits(readU32Be(b)); }
public func readF64Be(b: slice[u8]) -> f64 { return f64.fromBits(readU64Be(b)); }

public func writeU16Be(dst: mut_slice[u8], v: u16) -> void {
    if (dst.len() < 2) { trapBoundsCheck(); }
    dst.getUnchecked(0) = cast[u8]((v >> 8) & 0xFF);
    dst.getUnchecked(1) = cast[u8](v & 0xFF);
}

public func writeU32Be(dst: mut_slice[u8], v: u32) -> void {
    if (dst.len() < 4) { trapBoundsCheck(); }
    dst.getUnchecked(0) = cast[u8]((v >> 24) & 0xFF);
    dst.getUnchecked(1) = cast[u8]((v >> 16) & 0xFF);
    dst.getUnchecked(2) = cast[u8]((v >> 8) & 0xFF);
    dst.getUnchecked(3) = cast[u8](v & 0xFF);
}

public func writeU64Be(dst: mut_slice[u8], v: u64) -> void {
    if (dst.len() < 8) { trapBoundsCheck(); }
    dst.getUnchecked(0) = cast[u8]((v >> 56) & 0xFF);
    dst.getUnchecked(1) = cast[u8]((v >> 48) & 0xFF);
    dst.getUnchecked(2) = cast[u8]((v >> 40) & 0xFF);
    dst.getUnchecked(3) = cast[u8]((v >> 32) & 0xFF);
    dst.getUnchecked(4) = cast[u8]((v >> 24) & 0xFF);
    dst.getUnchecked(5) = cast[u8]((v >> 16) & 0xFF);
    dst.getUnchecked(6) = cast[u8]((v >> 8) & 0xFF);
    dst.getUnchecked(7) = cast[u8](v & 0xFF);
}

public func writeI16Be(dst: mut_slice[u8], v: i16) -> void { writeU16Be(dst, cast[u16](v)); }
public func writeI32Be(dst: mut_slice[u8], v: i32) -> void { writeU32Be(dst, cast[u32](v)); }
public func writeI64Be(dst: mut_slice[u8], v: i64) -> void { writeU64Be(dst, cast[u64](v)); }
public func writeF32Be(dst: mut_slice[u8], v: f32) -> void { writeU32Be(dst, v.toBits()); }
public func writeF64Be(dst: mut_slice[u8], v: f64) -> void { writeU64Be(dst, v.toBits()); }

// ============================================================================
// ByteReader & ByteWriter — Bounds-checked symmetric sequential binary cursors
// ============================================================================

public struct ByteReader {
    private var data: slice[u8];
    private var pos: usize;

    public func __construct__(&self, data: slice[u8]) -> void {
        self.data = data;
        self.pos = 0;
    }

    public func position(&const self) -> usize { return self.pos; }
    public func remaining(&const self) -> usize { return self.data.len() - self.pos; }
    public func isEmpty(&const self) -> bool { return self.pos >= self.data.len(); }

    private func takeSlice(&self, count: usize, what: &const string) -> Result[slice[u8], EndianError] {
        if (count > self.data.len() - self.pos) {
            return Result[slice[u8], EndianError].err(EndianError("unexpected EOF reading " + what));
        }
        const s = self.data[self.pos..(self.pos + count)];
        self.pos += count;
        return Result[slice[u8], EndianError].ok(s);
    }

    public func skip(&self, count: usize) -> Result[tuple[], EndianError] {
        var r = self.takeSlice(count, "bytes");
        if (r.isErr()) { return Result[tuple[], EndianError].err(r.takeError()); }
        return Result[tuple[], EndianError].ok(());
    }

    public func readBytes(&self, count: usize) -> Result[slice[u8], EndianError] {
        return self.takeSlice(count, "bytes");
    }

    public func readU8(&self) -> Result[u8, EndianError] {
        var s = self.takeSlice(1, "u8");
        if (s.isErr()) { return Result[u8, EndianError].err(s.takeError()); }
        return Result[u8, EndianError].ok(s.value().getUnchecked(0));
    }

    public func readI8(&self) -> Result[i8, EndianError] {
        var r = self.readU8();
        if (r.isErr()) { return Result[i8, EndianError].err(r.takeError()); }
        return Result[i8, EndianError].ok(cast[i8](r.value()));
    }

    public func readU16Le(&self) -> Result[u16, EndianError] {
        var s = self.takeSlice(2, "u16");
        if (s.isErr()) { return Result[u16, EndianError].err(s.takeError()); }
        return Result[u16, EndianError].ok(readU16Le(s.value()));
    }

    public func readU32Le(&self) -> Result[u32, EndianError] {
        var s = self.takeSlice(4, "u32");
        if (s.isErr()) { return Result[u32, EndianError].err(s.takeError()); }
        return Result[u32, EndianError].ok(readU32Le(s.value()));
    }

    public func readU64Le(&self) -> Result[u64, EndianError] {
        var s = self.takeSlice(8, "u64");
        if (s.isErr()) { return Result[u64, EndianError].err(s.takeError()); }
        return Result[u64, EndianError].ok(readU64Le(s.value()));
    }

    public func readI16Le(&self) -> Result[i16, EndianError] {
        var r = self.readU16Le();
        if (r.isErr()) { return Result[i16, EndianError].err(r.takeError()); }
        return Result[i16, EndianError].ok(cast[i16](r.value()));
    }

    public func readI32Le(&self) -> Result[i32, EndianError] {
        var r = self.readU32Le();
        if (r.isErr()) { return Result[i32, EndianError].err(r.takeError()); }
        return Result[i32, EndianError].ok(cast[i32](r.value()));
    }

    public func readI64Le(&self) -> Result[i64, EndianError] {
        var r = self.readU64Le();
        if (r.isErr()) { return Result[i64, EndianError].err(r.takeError()); }
        return Result[i64, EndianError].ok(cast[i64](r.value()));
    }

    public func readF32Le(&self) -> Result[f32, EndianError] {
        var r = self.readU32Le();
        if (r.isErr()) { return Result[f32, EndianError].err(r.takeError()); }
        return Result[f32, EndianError].ok(f32.fromBits(r.value()));
    }

    public func readF64Le(&self) -> Result[f64, EndianError] {
        var r = self.readU64Le();
        if (r.isErr()) { return Result[f64, EndianError].err(r.takeError()); }
        return Result[f64, EndianError].ok(f64.fromBits(r.value()));
    }

    public func readU16Be(&self) -> Result[u16, EndianError] {
        var s = self.takeSlice(2, "u16");
        if (s.isErr()) { return Result[u16, EndianError].err(s.takeError()); }
        return Result[u16, EndianError].ok(readU16Be(s.value()));
    }

    public func readU32Be(&self) -> Result[u32, EndianError] {
        var s = self.takeSlice(4, "u32");
        if (s.isErr()) { return Result[u32, EndianError].err(s.takeError()); }
        return Result[u32, EndianError].ok(readU32Be(s.value()));
    }

    public func readU64Be(&self) -> Result[u64, EndianError] {
        var s = self.takeSlice(8, "u64");
        if (s.isErr()) { return Result[u64, EndianError].err(s.takeError()); }
        return Result[u64, EndianError].ok(readU64Be(s.value()));
    }

    public func readI16Be(&self) -> Result[i16, EndianError] {
        var r = self.readU16Be();
        if (r.isErr()) { return Result[i16, EndianError].err(r.takeError()); }
        return Result[i16, EndianError].ok(cast[i16](r.value()));
    }

    public func readI32Be(&self) -> Result[i32, EndianError] {
        var r = self.readU32Be();
        if (r.isErr()) { return Result[i32, EndianError].err(r.takeError()); }
        return Result[i32, EndianError].ok(cast[i32](r.value()));
    }

    public func readI64Be(&self) -> Result[i64, EndianError] {
        var r = self.readU64Be();
        if (r.isErr()) { return Result[i64, EndianError].err(r.takeError()); }
        return Result[i64, EndianError].ok(cast[i64](r.value()));
    }

    public func readF32Be(&self) -> Result[f32, EndianError] {
        var r = self.readU32Be();
        if (r.isErr()) { return Result[f32, EndianError].err(r.takeError()); }
        return Result[f32, EndianError].ok(f32.fromBits(r.value()));
    }

    public func readF64Be(&self) -> Result[f64, EndianError] {
        var r = self.readU64Be();
        if (r.isErr()) { return Result[f64, EndianError].err(r.takeError()); }
        return Result[f64, EndianError].ok(f64.fromBits(r.value()));
    }
}

#[noncopyable]
public struct ByteWriter {
    private var buf: List[u8];

    public func __construct__(&self) -> void {
        self.buf = List[u8]();
    }

    public static func withCapacity(cap: usize) -> Self {
        var out = Self();
        out.buf = List[u8].withCapacity(cap);
        return out;
    }

    public func len(&const self) -> usize { return self.buf.len(); }
    public func isEmpty(&const self) -> bool { return self.buf.isEmpty(); }
    public func asBytes(&const self) -> slice[u8] { return self.buf.asSlice(); }
    public func clear(&self) -> void { self.buf.clear(); }

    public func intoBytes(self) -> List[u8] {
        var owned = move(self);
        var out = List[u8]();
        swap(out, owned.buf);
        return out;
    }

    public func writeBytes(&self, bytes: slice[u8]) -> void {
        self.buf.extendFromSlice(bytes);
    }

    public func writeU8(&self, v: u8) -> void { self.buf.push(v); }
    public func writeI8(&self, v: i8) -> void { self.buf.push(cast[u8](v)); }

    public func writeU16Le(&self, v: u16) -> void {
        var tmp: array[u8, 2] = [0; 2];
        const dst: mut_slice[u8] = tmp;
        writeU16Le(dst, v);
        const view: slice[u8] = tmp;
        self.buf.extendFromSlice(view);
    }

    public func writeU32Le(&self, v: u32) -> void {
        var tmp: array[u8, 4] = [0; 4];
        const dst: mut_slice[u8] = tmp;
        writeU32Le(dst, v);
        const view: slice[u8] = tmp;
        self.buf.extendFromSlice(view);
    }

    public func writeU64Le(&self, v: u64) -> void {
        var tmp: array[u8, 8] = [0; 8];
        const dst: mut_slice[u8] = tmp;
        writeU64Le(dst, v);
        const view: slice[u8] = tmp;
        self.buf.extendFromSlice(view);
    }

    public func writeI16Le(&self, v: i16) -> void { self.writeU16Le(cast[u16](v)); }
    public func writeI32Le(&self, v: i32) -> void { self.writeU32Le(cast[u32](v)); }
    public func writeI64Le(&self, v: i64) -> void { self.writeU64Le(cast[u64](v)); }
    public func writeF32Le(&self, v: f32) -> void { self.writeU32Le(v.toBits()); }
    public func writeF64Le(&self, v: f64) -> void { self.writeU64Le(v.toBits()); }

    public func writeU16Be(&self, v: u16) -> void {
        var tmp: array[u8, 2] = [0; 2];
        const dst: mut_slice[u8] = tmp;
        writeU16Be(dst, v);
        const view: slice[u8] = tmp;
        self.buf.extendFromSlice(view);
    }

    public func writeU32Be(&self, v: u32) -> void {
        var tmp: array[u8, 4] = [0; 4];
        const dst: mut_slice[u8] = tmp;
        writeU32Be(dst, v);
        const view: slice[u8] = tmp;
        self.buf.extendFromSlice(view);
    }

    public func writeU64Be(&self, v: u64) -> void {
        var tmp: array[u8, 8] = [0; 8];
        const dst: mut_slice[u8] = tmp;
        writeU64Be(dst, v);
        const view: slice[u8] = tmp;
        self.buf.extendFromSlice(view);
    }

    public func writeI16Be(&self, v: i16) -> void { self.writeU16Be(cast[u16](v)); }
    public func writeI32Be(&self, v: i32) -> void { self.writeU32Be(cast[u32](v)); }
    public func writeI64Be(&self, v: i64) -> void { self.writeU64Be(cast[u64](v)); }
    public func writeF32Be(&self, v: f32) -> void { self.writeU32Be(v.toBits()); }
    public func writeF64Be(&self, v: f64) -> void { self.writeU64Be(v.toBits()); }
}
