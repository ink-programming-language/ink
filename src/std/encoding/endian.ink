// std.encoding.endian — Little-endian & big-endian primitive encoding/decoding and binary cursor helpers.

from std.core import Error, Result;
from std.collections import List;

public struct EndianError : Error {
    public var msg: string;

    public func __construct__(&self, msg: string) -> void {
        self.msg = move(msg);
    }

    public func message(&const self) -> string { return self.msg; }
    public func code(&const self) -> i32 { return 1; }
}

// ============================================================================
// Little-endian read / write
// ============================================================================

public func readU16Le(b: slice[u8]) -> u16 {
    return cast[u16](b[0]) | (cast[u16](b[1]) << 8);
}

public func readU32Le(b: slice[u8]) -> u32 {
    return cast[u32](b[0]) | (cast[u32](b[1]) << 8) | (cast[u32](b[2]) << 16) | (cast[u32](b[3]) << 24);
}

public func readU64Le(b: slice[u8]) -> u64 {
    const lo = cast[u64](readU32Le(b[0..4]));
    const hi = cast[u64](readU32Le(b[4..8]));
    return lo | (hi << 32);
}

public func readI16Le(b: slice[u8]) -> i16 { return cast[i16](readU16Le(b)); }
public func readI32Le(b: slice[u8]) -> i32 { return cast[i32](readU32Le(b)); }
public func readI64Le(b: slice[u8]) -> i64 { return cast[i64](readU64Le(b)); }
public func readF32Le(b: slice[u8]) -> f32 { return f32.fromBits(readU32Le(b)); }
public func readF64Le(b: slice[u8]) -> f64 { return f64.fromBits(readU64Le(b)); }

public func writeU16Le(dst: mut_slice[u8], v: u16) -> void {
    dst[0] = cast[u8](v & 0xFF);
    dst[1] = cast[u8]((v >> 8) & 0xFF);
}

public func writeU32Le(dst: mut_slice[u8], v: u32) -> void {
    dst[0] = cast[u8](v & 0xFF);
    dst[1] = cast[u8]((v >> 8) & 0xFF);
    dst[2] = cast[u8]((v >> 16) & 0xFF);
    dst[3] = cast[u8]((v >> 24) & 0xFF);
}

public func writeU64Le(dst: mut_slice[u8], v: u64) -> void {
    writeU32Le(dst[0..4], cast[u32](v & 0xFFFFFFFF));
    writeU32Le(dst[4..8], cast[u32](v >> 32));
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
    return (cast[u16](b[0]) << 8) | cast[u16](b[1]);
}

public func readU32Be(b: slice[u8]) -> u32 {
    return (cast[u32](b[0]) << 24) | (cast[u32](b[1]) << 16) | (cast[u32](b[2]) << 8) | cast[u32](b[3]);
}

public func readU64Be(b: slice[u8]) -> u64 {
    const hi = cast[u64](readU32Be(b[0..4]));
    const lo = cast[u64](readU32Be(b[4..8]));
    return (hi << 32) | lo;
}

public func readI16Be(b: slice[u8]) -> i16 { return cast[i16](readU16Be(b)); }
public func readI32Be(b: slice[u8]) -> i32 { return cast[i32](readU32Be(b)); }
public func readI64Be(b: slice[u8]) -> i64 { return cast[i64](readU64Be(b)); }
public func readF32Be(b: slice[u8]) -> f32 { return f32.fromBits(readU32Be(b)); }
public func readF64Be(b: slice[u8]) -> f64 { return f64.fromBits(readU64Be(b)); }

public func writeU16Be(dst: mut_slice[u8], v: u16) -> void {
    dst[0] = cast[u8]((v >> 8) & 0xFF);
    dst[1] = cast[u8](v & 0xFF);
}

public func writeU32Be(dst: mut_slice[u8], v: u32) -> void {
    dst[0] = cast[u8]((v >> 24) & 0xFF);
    dst[1] = cast[u8]((v >> 16) & 0xFF);
    dst[2] = cast[u8]((v >> 8) & 0xFF);
    dst[3] = cast[u8](v & 0xFF);
}

public func writeU64Be(dst: mut_slice[u8], v: u64) -> void {
    writeU32Be(dst[0..4], cast[u32](v >> 32));
    writeU32Be(dst[4..8], cast[u32](v & 0xFFFFFFFF));
}

public func writeI16Be(dst: mut_slice[u8], v: i16) -> void { writeU16Be(dst, cast[u16](v)); }
public func writeI32Be(dst: mut_slice[u8], v: i32) -> void { writeU32Be(dst, cast[u32](v)); }
public func writeI64Be(dst: mut_slice[u8], v: i64) -> void { writeU64Be(dst, cast[u64](v)); }
public func writeF32Be(dst: mut_slice[u8], v: f32) -> void { writeU32Be(dst, v.toBits()); }
public func writeF64Be(dst: mut_slice[u8], v: f64) -> void { writeU64Be(dst, v.toBits()); }

// ============================================================================
// ByteReader & ByteWriter — Bounds-checked sequential binary readers/writers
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

    public func readU8(&self) -> Result[u8, EndianError] {
        if (self.pos + 1 > self.data.len()) { return Result[u8, EndianError].err(EndianError("unexpected EOF reading u8")); }
        const v = self.data[self.pos];
        self.pos += 1;
        return Result[u8, EndianError].ok(v);
    }

    public func readU16Le(&self) -> Result[u16, EndianError] {
        if (self.pos + 2 > self.data.len()) { return Result[u16, EndianError].err(EndianError("unexpected EOF reading u16")); }
        const v = readU16Le(self.data[self.pos..(self.pos + 2)]);
        self.pos += 2;
        return Result[u16, EndianError].ok(v);
    }

    public func readU32Le(&self) -> Result[u32, EndianError] {
        if (self.pos + 4 > self.data.len()) { return Result[u32, EndianError].err(EndianError("unexpected EOF reading u32")); }
        const v = readU32Le(self.data[self.pos..(self.pos + 4)]);
        self.pos += 4;
        return Result[u32, EndianError].ok(v);
    }

    public func readU64Le(&self) -> Result[u64, EndianError] {
        if (self.pos + 8 > self.data.len()) { return Result[u64, EndianError].err(EndianError("unexpected EOF reading u64")); }
        const v = readU64Le(self.data[self.pos..(self.pos + 8)]);
        self.pos += 8;
        return Result[u64, EndianError].ok(v);
    }

    public func readU16Be(&self) -> Result[u16, EndianError] {
        if (self.pos + 2 > self.data.len()) { return Result[u16, EndianError].err(EndianError("unexpected EOF reading u16")); }
        const v = readU16Be(self.data[self.pos..(self.pos + 2)]);
        self.pos += 2;
        return Result[u16, EndianError].ok(v);
    }

    public func readU32Be(&self) -> Result[u32, EndianError] {
        if (self.pos + 4 > self.data.len()) { return Result[u32, EndianError].err(EndianError("unexpected EOF reading u32")); }
        const v = readU32Be(self.data[self.pos..(self.pos + 4)]);
        self.pos += 4;
        return Result[u32, EndianError].ok(v);
    }

    public func readU64Be(&self) -> Result[u64, EndianError] {
        if (self.pos + 8 > self.data.len()) { return Result[u64, EndianError].err(EndianError("unexpected EOF reading u64")); }
        const v = readU64Be(self.data[self.pos..(self.pos + 8)]);
        self.pos += 8;
        return Result[u64, EndianError].ok(v);
    }

    public func readF64Le(&self) -> Result[f64, EndianError] {
        var r = self.readU64Le();
        if (r.isErr()) { return Result[f64, EndianError].err(r.takeError()); }
        return Result[f64, EndianError].ok(f64.fromBits(r.value()));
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

    public func len(&const self) -> usize { return self.buf.len(); }
    public func asBytes(&const self) -> slice[u8] { return self.buf.asSlice(); }

    public func writeU8(&self, v: u8) -> void { self.buf.push(v); }

    public func writeU16Le(&self, v: u16) -> void {
        self.buf.push(cast[u8](v & 0xFF));
        self.buf.push(cast[u8]((v >> 8) & 0xFF));
    }

    public func writeU32Le(&self, v: u32) -> void {
        self.buf.push(cast[u8](v & 0xFF));
        self.buf.push(cast[u8]((v >> 8) & 0xFF));
        self.buf.push(cast[u8]((v >> 16) & 0xFF));
        self.buf.push(cast[u8]((v >> 24) & 0xFF));
    }

    public func writeU64Le(&self, v: u64) -> void {
        self.writeU32Le(cast[u32](v & 0xFFFFFFFF));
        self.writeU32Le(cast[u32](v >> 32));
    }

    public func writeU16Be(&self, v: u16) -> void {
        self.buf.push(cast[u8]((v >> 8) & 0xFF));
        self.buf.push(cast[u8](v & 0xFF));
    }

    public func writeU32Be(&self, v: u32) -> void {
        self.buf.push(cast[u8]((v >> 24) & 0xFF));
        self.buf.push(cast[u8]((v >> 16) & 0xFF));
        self.buf.push(cast[u8]((v >> 8) & 0xFF));
        self.buf.push(cast[u8](v & 0xFF));
    }

    public func writeU64Be(&self, v: u64) -> void {
        self.writeU32Be(cast[u32](v >> 32));
        self.writeU32Be(cast[u32](v & 0xFFFFFFFF));
    }

    public func writeF64Le(&self, v: f64) -> void { self.writeU64Le(v.toBits()); }
    public func writeF64Be(&self, v: f64) -> void { self.writeU64Be(v.toBits()); }
}
