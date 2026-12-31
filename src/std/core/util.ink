// UTF-8 decoding utility submodule for std.core (multi-module std.core.util).

private func isUtf8Cont(b: u8) -> bool {
    return (b & 0xC0) == 0x80;
}

// Decode one RFC 3629 UTF-8 scalar value at `bytes[offset..]`.
// Returns empty optional on out-of-range offset, truncated sequence, overlong encoding, surrogate, or > U+10FFFF.
public func decodeUtf8Scalar(bytes: slice[u8], offset: usize) -> optional[tuple[u32, usize]] {
    const n = bytes.len();
    if (offset >= n) {
        return optional[tuple[u32, usize]]();
    }
    const b0: u8 = bytes[offset];
    if (b0 < 0x80) {
        return optional[tuple[u32, usize]]((cast[u32](b0), cast[usize](1)));
    }
    if (b0 >= 0xC2 && b0 <= 0xDF) {
        if (n - offset < 2) {
            return optional[tuple[u32, usize]]();
        }
        const b1: u8 = bytes[offset + 1];
        if (!isUtf8Cont(b1)) {
            return optional[tuple[u32, usize]]();
        }
        const cp: u32 = ((cast[u32](b0) & 0x1F) << 6) | (cast[u32](b1) & 0x3F);
        return optional[tuple[u32, usize]]((cp, cast[usize](2)));
    }
    if (b0 >= 0xE0 && b0 <= 0xEF) {
        if (n - offset < 3) {
            return optional[tuple[u32, usize]]();
        }
        const b1: u8 = bytes[offset + 1];
        const b2: u8 = bytes[offset + 2];
        if (!isUtf8Cont(b1) || !isUtf8Cont(b2)) {
            return optional[tuple[u32, usize]]();
        }
        if ((b0 == 0xE0 && b1 < 0xA0) || (b0 == 0xED && b1 >= 0xA0)) {
            return optional[tuple[u32, usize]]();
        }
        const cp: u32 = ((cast[u32](b0) & 0x0F) << 12) | ((cast[u32](b1) & 0x3F) << 6) | (cast[u32](b2) & 0x3F);
        return optional[tuple[u32, usize]]((cp, cast[usize](3)));
    }
    if (b0 >= 0xF0 && b0 <= 0xF4) {
        if (n - offset < 4) {
            return optional[tuple[u32, usize]]();
        }
        const b1: u8 = bytes[offset + 1];
        const b2: u8 = bytes[offset + 2];
        const b3: u8 = bytes[offset + 3];
        if (!isUtf8Cont(b1) || !isUtf8Cont(b2) || !isUtf8Cont(b3)) {
            return optional[tuple[u32, usize]]();
        }
        if ((b0 == 0xF0 && b1 < 0x90) || (b0 == 0xF4 && b1 >= 0x90)) {
            return optional[tuple[u32, usize]]();
        }
        const cp: u32 = ((cast[u32](b0) & 0x07) << 18) | ((cast[u32](b1) & 0x3F) << 12) | ((cast[u32](b2) & 0x3F) << 6) | (cast[u32](b3) & 0x3F);
        return optional[tuple[u32, usize]]((cp, cast[usize](4)));
    }
    return optional[tuple[u32, usize]]();
}
