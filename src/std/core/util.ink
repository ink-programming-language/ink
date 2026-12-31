// Internal helper utilities for std.core (multi-module std.core.util).

// Write ASCII decimal digits for `value` into the tail of `out` (len >= 20)
// and return the starting offset within `out`.
public func formatUnsignedDecimalBytes(value: u64, out: mut_slice[u8]) -> usize {
    var pos: usize = out.len();
    if (value == 0) {
        pos -= 1;
        out[pos] = 48;
        return pos;
    }
    var cur: u64 = value;
    while (cur > 0) {
        pos -= 1;
        out[pos] = cast[u8](48 + (cur % 10));
        cur = cur / 10;
    }
    return pos;
}

// Write ASCII decimal digits (and leading '-' if negative) for `value` into
// the tail of `out` (len >= 21) and return the starting offset within `out`.
public func formatSignedDecimalBytes(value: i64, out: mut_slice[u8]) -> usize {
    if (value >= 0) {
        return formatUnsignedDecimalBytes(cast[u64](value), out);
    }
    // Avoid overflow on i64.MIN (-9223372036854775808) by peeling off the last digit first.
    var pos: usize = out.len();
    pos -= 1;
    out[pos] = cast[u8](48 + cast[u64](-(value % 10)));
    var cur: u64 = cast[u64](-(value / 10));
    while (cur > 0) {
        pos -= 1;
        out[pos] = cast[u8](48 + (cur % 10));
        cur = cur / 10;
    }
    pos -= 1;
    out[pos] = 45;
    return pos;
}

// Format unsigned integer in radix 2..=36 into tail of `out` (len >= 65).
public func formatUnsignedRadixBytes(value: u64, radix: u32, uppercase: bool, out: mut_slice[u8]) -> usize {
    const base: u64 = cast[u64](radix);
    var pos: usize = out.len();
    if (value == 0) {
        pos -= 1;
        out[pos] = 48;
        return pos;
    }
    const alphaBase: u8 = if (uppercase) cast[u8](55) else cast[u8](87);
    var cur: u64 = value;
    while (cur > 0) {
        pos -= 1;
        const d: u8 = cast[u8](cur % base);
        if (d < 10) {
            out[pos] = cast[u8](48) + d;
        } else {
            out[pos] = alphaBase + d;
        }
        cur = cur / base;
    }
    return pos;
}

// Format signed integer in radix 2..=36 into tail of `out` (len >= 66).
public func formatSignedRadixBytes(value: i64, radix: u32, uppercase: bool, out: mut_slice[u8]) -> usize {
    if (value >= 0) {
        return formatUnsignedRadixBytes(cast[u64](value), radix, uppercase, out);
    }
    const base: i64 = cast[i64](radix);
    const alphaBase: u8 = if (uppercase) cast[u8](55) else cast[u8](87);
    var pos: usize = out.len();
    pos -= 1;
    const lastDigit: u8 = cast[u8](-(value % base));
    if (lastDigit < 10) {
        out[pos] = cast[u8](48) + lastDigit;
    } else {
        out[pos] = alphaBase + lastDigit;
    }
    var cur: u64 = cast[u64](-(value / base));
    const ubase: u64 = cast[u64](radix);
    while (cur > 0) {
        pos -= 1;
        const d: u8 = cast[u8](cur % ubase);
        if (d < 10) {
            out[pos] = cast[u8](48) + d;
        } else {
            out[pos] = alphaBase + d;
        }
        cur = cur / ubase;
    }
    pos -= 1;
    out[pos] = 45;
    return pos;
}

// Encode a Unicode scalar value as UTF-8 into `out` (len >= 4) and return byte length (1..=4).
public func encodeUtf8Scalar(ch: char, out: mut_slice[u8]) -> usize {
    const code: u32 = cast[u32](ch);
    if (code <= 0x7F) {
        out[0] = cast[u8](code);
        return 1;
    }
    if (code <= 0x7FF) {
        out[0] = cast[u8](0xC0 | (code >> 6));
        out[1] = cast[u8](0x80 | (code & 0x3F));
        return 2;
    }
    if (code <= 0xFFFF) {
        out[0] = cast[u8](0xE0 | (code >> 12));
        out[1] = cast[u8](0x80 | ((code >> 6) & 0x3F));
        out[2] = cast[u8](0x80 | (code & 0x3F));
        return 3;
    }
    out[0] = cast[u8](0xF0 | (code >> 18));
    out[1] = cast[u8](0x80 | ((code >> 12) & 0x3F));
    out[2] = cast[u8](0x80 | ((code >> 6) & 0x3F));
    out[3] = cast[u8](0x80 | (code & 0x3F));
    return 4;
}

public func utf8ScalarByteLen(ch: char) -> usize {
    const code: u32 = cast[u32](ch);
    if (code <= 0x7F) {
        return 1;
    }
    if (code <= 0x7FF) {
        return 2;
    }
    if (code <= 0xFFFF) {
        return 3;
    }
    return 4;
}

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

// Validate a byte slice as strict RFC 3629 UTF-8. Returns empty optional on success,
// or the first invalid byte index on failure.
public func findInvalidUtf8Byte(bytes: slice[u8]) -> optional[usize] {
    var pos: usize = 0;
    const n = bytes.len();
    while (pos < n) {
        const decoded = decodeUtf8Scalar(bytes, pos);
        if (!decoded.hasValue()) {
            return optional[usize](pos);
        }
        const (_, step) = decoded.value();
        pos += step;
    }
    return optional[usize]();
}

public func isUtf8Boundary(bytes: slice[u8], index: usize) -> bool {
    const n = bytes.len();
    if (index == 0 || index == n) {
        return true;
    }
    if (index > n) {
        return false;
    }
    return !isUtf8Cont(bytes[index]);
}

public func nextUnicodeScalarCode(code: u32) -> u32 {
    if (code == 0xD7FF) {
        return 0xE000;
    }
    return code + 1;
}

// Bitwise helper routines (comptime & runtime portable).
public func countOnesU64(v: u64) -> u32 {
    var x: u64 = v;
    x = x - ((x >> 1) & 0x5555555555555555);
    x = (x & 0x3333333333333333) + ((x >> 2) & 0x3333333333333333);
    x = (x + (x >> 4)) & 0x0F0F0F0F0F0F0F0F;
    return cast[u32]((x * 0x0101010101010101) >> 56);
}

public func leadingZerosU64(v: u64, bitWidth: u32) -> u32 {
    if (v == 0) {
        return bitWidth;
    }
    var count: u32 = 0;
    var bit: u32 = bitWidth;
    while (bit > 0) {
        bit -= 1;
        if (((v >> cast[u64](bit)) & 1) != 0) {
            return count;
        }
        count += 1;
    }
    return count;
}

public func trailingZerosU64(v: u64, bitWidth: u32) -> u32 {
    if (v == 0) {
        return bitWidth;
    }
    var count: u32 = 0;
    var cur: u64 = v;
    while ((cur & 1) == 0 && count < bitWidth) {
        cur = cur >> 1;
        count += 1;
    }
    return count;
}

public func swapBytesU16(v: u16) -> u16 {
    return (v >> 8) | (v << 8);
}

public func swapBytesU32(v: u32) -> u32 {
    return ((v & 0x000000FF) << 24) | ((v & 0x0000FF00) << 8) | ((v & 0x00FF0000) >> 8) | ((v & 0xFF000000) >> 24);
}

public func swapBytesU64(v: u64) -> u64 {
    const lo = cast[u64](swapBytesU32(cast[u32](v)));
    const hi = cast[u64](swapBytesU32(cast[u32](v >> 32)));
    return (lo << 32) | hi;
}
