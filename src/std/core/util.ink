// Internal helper utilities for std.core (multi-module std.core.util).

// Maximum legal byte length for a heap-backed Ink string (excluding SSO inlineTag & staticTag bits).
public comptime const StringMaxLen: usize = (cast[usize](1) << cast[u32](typeInfo(usize).size.value() * 8 - 2)) - 1;

// Shared ASCII hex nibble encoding and decoding helpers.
public func hexDigit(nibble: u8, uppercase: bool) -> u8 {
    const n = nibble & 0x0F;
    if (n < 10) {
        return cast[u8](48) + n;
    }
    const base: u8 = if (uppercase) cast[u8](65) else cast[u8](97);
    return base + (n - 10);
}

public func decodeHexNibble(b: u8) -> i32 {
    if (b >= 48 && b <= 57) {
        return cast[i32](b - 48);
    }
    if (b >= 65 && b <= 70) {
        return cast[i32](b - 55);
    }
    if (b >= 97 && b <= 102) {
        return cast[i32](b - 87);
    }
    return -1;
}

// Shared SplitMix64 mixing step (used by std.hash and std.rand).
public func splitMix64Mix(value: u64) -> u64 {
    var x: u64 = value + 0x9E3779B97F4A7C15;
    x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9;
    x = (x ^ (x >> 27)) * 0x94D049BB133111EB;
    return x ^ (x >> 31);
}

private comptime const DecimalPairDigits: string = "00010203040506070809101112131415161718192021222324252627282930313233343536373839404142434445464748495051525354555657585960616263646566676869707172737475767778798081828384858687888990919293949596979899";

// Write ASCII decimal digits for `value` into the tail of `out` (len >= 20)
// and return the starting offset within `out`. Processes 2 digits per division.
public func formatUnsignedDecimalBytes(value: u64, out: mut_slice[u8]) -> usize {
    var pos: usize = out.len();
    if (pos == 0) {
        return 0;
    }
    if (value < 10) {
        pos -= 1;
        out[pos] = cast[u8](48 + value);
        return pos;
    }
    const pairs = DecimalPairDigits.bytes();
    var cur: u64 = value;
    while (cur >= 100) {
        if (pos < 2) {
            return out.len();
        }
        const rem = cast[usize]((cur % 100) * 2);
        cur = cur / 100;
        pos -= 2;
        out[pos] = pairs[rem];
        out[pos + 1] = pairs[rem + 1];
    }
    if (cur >= 10) {
        if (pos < 2) {
            return out.len();
        }
        const rem = cast[usize](cur * 2);
        pos -= 2;
        out[pos] = pairs[rem];
        out[pos + 1] = pairs[rem + 1];
    } else {
        if (pos == 0) {
            return out.len();
        }
        pos -= 1;
        out[pos] = cast[u8](48 + cur);
    }
    return pos;
}

// Write ASCII decimal digits (and leading '-' if negative) for `value` into
// the tail of `out` (len >= 21) and return the starting offset within `out`.
public func formatSignedDecimalBytes(value: i64, out: mut_slice[u8]) -> usize {
    if (value >= 0) {
        return formatUnsignedDecimalBytes(cast[u64](value), out);
    }
    var pos: usize = out.len();
    if (pos < 2) {
        return out.len();
    }
    // Avoid overflow on i64.MIN (-9223372036854775808) without relying on std.core wrapping helpers.
    const mag: u64 = cast[u64](-(value + 1)) + 1;
    const start = formatUnsignedDecimalBytes(mag, out[1..pos]);
    if (start >= pos - 1) {
        return out.len();
    }
    out[start] = 45; // '-'
    return start;
}

// Format unsigned integer in radix 2..=36 into tail of `out` (len >= 65).
public func formatUnsignedRadixBytes(value: u64, radix: u32, uppercase: bool, out: mut_slice[u8]) -> usize {
    if (radix < 2 || radix > 36 || out.len() == 0) {
        return out.len();
    }
    if (radix == 10) {
        return formatUnsignedDecimalBytes(value, out);
    }
    var pos: usize = out.len();
    if (value == 0) {
        pos -= 1;
        out[pos] = 48;
        return pos;
    }
    if (radix == 16) {
        const digits = (if (uppercase) "0123456789ABCDEF" else "0123456789abcdef").bytes();
        var cur: u64 = value;
        while (cur > 0) {
            if (pos == 0) { return out.len(); }
            pos -= 1;
            out[pos] = digits[cast[usize](cur & 0x0F)];
            cur = cur >> 4;
        }
        return pos;
    }
    if (radix == 2) {
        var cur: u64 = value;
        while (cur > 0) {
            if (pos == 0) { return out.len(); }
            pos -= 1;
            out[pos] = cast[u8](48 + (cur & 1));
            cur = cur >> 1;
        }
        return pos;
    }
    if (radix == 8) {
        var cur: u64 = value;
        while (cur > 0) {
            if (pos == 0) { return out.len(); }
            pos -= 1;
            out[pos] = cast[u8](48 + (cur & 7));
            cur = cur >> 3;
        }
        return pos;
    }
    const base: u64 = cast[u64](radix);
    const alphaBase: u8 = if (uppercase) cast[u8](55) else cast[u8](87);
    var cur: u64 = value;
    while (cur > 0) {
        if (pos == 0) {
            return out.len();
        }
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
    if (radix < 2 || radix > 36 || out.len() == 0) {
        return out.len();
    }
    if (value >= 0) {
        return formatUnsignedRadixBytes(cast[u64](value), radix, uppercase, out);
    }
    if (out.len() < 2) {
        return out.len();
    }
    const mag: u64 = cast[u64](-(value + 1)) + 1;
    const start = formatUnsignedRadixBytes(mag, radix, uppercase, out[1..out.len()]);
    if (start >= out.len() - 1) {
        return out.len();
    }
    out[start] = 45;
    return start;
}

// Encode a Unicode scalar value as UTF-8 into `out` (len >= utf8ScalarByteLen(ch)) and return byte length (1..=4), or 0 if `out` is too small.
public func encodeUtf8Scalar(ch: char, out: mut_slice[u8]) -> usize {
    const code: u32 = cast[u32](ch);
    if (code <= 0x7F) {
        if (out.len() < 1) { return 0; }
        out[0] = cast[u8](code);
        return 1;
    }
    if (code <= 0x7FF) {
        if (out.len() < 2) { return 0; }
        out[0] = cast[u8](0xC0 | (code >> 6));
        out[1] = cast[u8](0x80 | (code & 0x3F));
        return 2;
    }
    if (code <= 0xFFFF) {
        if (out.len() < 3) { return 0; }
        out[0] = cast[u8](0xE0 | (code >> 12));
        out[1] = cast[u8](0x80 | ((code >> 6) & 0x3F));
        out[2] = cast[u8](0x80 | (code & 0x3F));
        return 3;
    }
    if (out.len() < 4) { return 0; }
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

// Compute the length (1..=3) of the maximal subpart of an ill-formed UTF-8 subsequence
// per Unicode Standard Chapter 3 (Best Practices for Using U+FFFD, Table 3-7).
// Caller guarantees decodeUtf8Scalar(bytes, offset) returned empty and offset < bytes.len().
public func utf8MaximalSubpartLen(bytes: slice[u8], offset: usize) -> usize {
    const n = bytes.len();
    const rem = n - offset;
    if (rem == 0) {
        return 0;
    }
    const b0 = bytes[offset];
    if (b0 >= 0xC2 && b0 <= 0xDF) {
        // Valid lead byte, but truncated or followed by non-continuation -> 1 byte subpart.
        return 1;
    }
    if (b0 >= 0xE0 && b0 <= 0xEF) {
        if (rem >= 2) {
            const b1 = bytes[offset + 1];
            const b1Valid = if (b0 == 0xE0) (b1 >= 0xA0 && b1 <= 0xBF) elif (b0 == 0xED) (b1 >= 0x80 && b1 <= 0x9F) else isUtf8Cont(b1);
            if (b1Valid) {
                return 2;
            }
        }
        return 1;
    }
    if (b0 >= 0xF0 && b0 <= 0xF4) {
        if (rem >= 2) {
            const b1 = bytes[offset + 1];
            const b1Valid = if (b0 == 0xF0) (b1 >= 0x90 && b1 <= 0xBF) elif (b0 == 0xF4) (b1 >= 0x80 && b1 <= 0x8F) else isUtf8Cont(b1);
            if (b1Valid) {
                if (rem >= 3 && isUtf8Cont(bytes[offset + 2])) {
                    return 3;
                }
                return 2;
            }
        }
        return 1;
    }
    return 1;
}

// Validate a byte slice as strict RFC 3629 UTF-8. Returns empty optional on success,
// or the first invalid byte index on failure. Fast 8-byte ASCII batch scan.
public func findInvalidUtf8Byte(bytes: slice[u8]) -> optional[usize] {
    var pos: usize = 0;
    const n = bytes.len();
    while (pos < n) {
        while (pos + 8 <= n) {
            const ored: u8 = bytes[pos] | bytes[pos + 1] | bytes[pos + 2] | bytes[pos + 3] | bytes[pos + 4] | bytes[pos + 5] | bytes[pos + 6] | bytes[pos + 7];
            if ((ored & 0x80) != 0) {
                break;
            }
            pos += 8;
        }
        while (pos < n && bytes[pos] < 0x80) {
            pos += 1;
        }
        if (pos >= n) {
            break;
        }
        const b0 = bytes[pos];
        if (b0 >= 0xC2 && b0 <= 0xDF) {
            if (n - pos < 2 || !isUtf8Cont(bytes[pos + 1])) {
                return optional[usize](pos);
            }
            pos += 2;
        } elif (b0 >= 0xE0 && b0 <= 0xEF) {
            if (n - pos < 3) {
                return optional[usize](pos);
            }
            const b1 = bytes[pos + 1];
            const b2 = bytes[pos + 2];
            if (!isUtf8Cont(b1) || !isUtf8Cont(b2) || (b0 == 0xE0 && b1 < 0xA0) || (b0 == 0xED && b1 >= 0xA0)) {
                return optional[usize](pos);
            }
            pos += 3;
        } elif (b0 >= 0xF0 && b0 <= 0xF4) {
            if (n - pos < 4) {
                return optional[usize](pos);
            }
            const b1 = bytes[pos + 1];
            const b2 = bytes[pos + 2];
            const b3 = bytes[pos + 3];
            if (!isUtf8Cont(b1) || !isUtf8Cont(b2) || !isUtf8Cont(b3) || (b0 == 0xF0 && b1 < 0x90) || (b0 == 0xF4 && b1 >= 0x90)) {
                return optional[usize](pos);
            }
            pos += 4;
        } else {
            return optional[usize](pos);
        }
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

// Bitwise helper routines (O(1) / O(log W), comptime & runtime portable).
public func countOnesU64(v: u64) -> u32 {
    var x: u64 = v;
    x = x - ((x >> 1) & 0x5555555555555555);
    x = (x & 0x3333333333333333) + ((x >> 2) & 0x3333333333333333);
    x = (x + (x >> 4)) & 0x0F0F0F0F0F0F0F0F;
    return cast[u32]((x * 0x0101010101010101) >> 56);
}

public func leadingZerosU64(v: u64, bitWidth: u32) -> u32 {
    const w: u32 = if (bitWidth > 64) cast[u32](64) else bitWidth;
    if (v == 0) {
        return w;
    }
    var x: u64 = v;
    var n: u32 = 0;
    if ((x & 0xFFFFFFFF00000000) == 0) { n += 32; x = x << 32; }
    if ((x & 0xFFFF000000000000) == 0) { n += 16; x = x << 16; }
    if ((x & 0xFF00000000000000) == 0) { n += 8; x = x << 8; }
    if ((x & 0xF000000000000000) == 0) { n += 4; x = x << 4; }
    if ((x & 0xC000000000000000) == 0) { n += 2; x = x << 2; }
    if ((x & 0x8000000000000000) == 0) { n += 1; }
    const pad: u32 = 64 - w;
    return if (n >= pad) (n - pad) else cast[u32](0);
}

public func trailingZerosU64(v: u64, bitWidth: u32) -> u32 {
    if (v == 0) {
        return bitWidth;
    }
    var x: u64 = v;
    var n: u32 = 0;
    if ((x & 0x00000000FFFFFFFF) == 0) { n += 32; x = x >> 32; }
    if ((x & 0x000000000000FFFF) == 0) { n += 16; x = x >> 16; }
    if ((x & 0x00000000000000FF) == 0) { n += 8; x = x >> 8; }
    if ((x & 0x000000000000000F) == 0) { n += 4; x = x >> 4; }
    if ((x & 0x0000000000000003) == 0) { n += 2; x = x >> 2; }
    if ((x & 0x0000000000000001) == 0) { n += 1; }
    return if (n > bitWidth) bitWidth else n;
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
