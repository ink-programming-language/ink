// Internal helper utilities for std.core (multi-module std.core.util).

func digitToString(d: u64) -> string {
    switch (d) {
        case 0: { return "0"; }
        case 1: { return "1"; }
        case 2: { return "2"; }
        case 3: { return "3"; }
        case 4: { return "4"; }
        case 5: { return "5"; }
        case 6: { return "6"; }
        case 7: { return "7"; }
        case 8: { return "8"; }
        default: { return "9"; }
    }
}

func formatDigitsSlice(digits: slice[u8]) -> string {
    const n = digits.len();
    if (n == 1) {
        return digitToString(cast[u64](digits[0]));
    }
    const mid = n >> 1;
    return formatDigitsSlice(digits[0..mid]) + formatDigitsSlice(digits[mid..n]);
}

public func formatUnsignedDecimal(value: u64) -> string {
    if (value == 0) {
        return "0";
    }
    var digits: array[u8, 20] = [0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0];
    var pos: usize = 20;
    var cur: u64 = value;
    while (cur > 0) {
        pos -= 1;
        digits[pos] = cast[u8](cur % 10);
        cur = cur / 10;
    }
    const view: slice[u8] = digits;
    return formatDigitsSlice(view[pos..20]);
}

public func formatSignedDecimal(value: i64) -> string {
    if (value == 0) {
        return "0";
    }
    if (value > 0) {
        return formatUnsignedDecimal(cast[u64](value));
    }
    // Avoid overflow on i64.MIN (-9223372036854775808) by splitting the last digit.
    const lastNeg: i64 = value % 10;
    const headNeg: i64 = value / 10;
    const lastDigit: u64 = cast[u64](-lastNeg);
    if (headNeg == 0) {
        return "-" + digitToString(lastDigit);
    }
    const prefix: string = formatUnsignedDecimal(cast[u64](-headNeg));
    return "-" + prefix + digitToString(lastDigit);
}

public func encodeUtf8ScalarLen(code: u32) -> usize {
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

public func decodeUtf8LeadLen(lead: u8) -> usize {
    if (lead < 0x80) {
        return 1;
    }
    if ((lead & 0xE0) == 0xC0) {
        return 2;
    }
    if ((lead & 0xF0) == 0xE0) {
        return 3;
    }
    return 4;
}

public func decodeUtf8Scalar(bytes: slice[u8], offset: usize) -> tuple[u32, usize] {
    const b0: u8 = bytes[offset];
    if (b0 < 0x80) {
        return (cast[u32](b0), 1);
    }
    if ((b0 & 0xE0) == 0xC0) {
        const b1: u8 = bytes[offset + 1];
        const cp: u32 = ((cast[u32](b0) & 0x1F) << 6) | (cast[u32](b1) & 0x3F);
        return (cp, 2);
    }
    if ((b0 & 0xF0) == 0xE0) {
        const b1: u8 = bytes[offset + 1];
        const b2: u8 = bytes[offset + 2];
        const cp: u32 = ((cast[u32](b0) & 0x0F) << 12) | ((cast[u32](b1) & 0x3F) << 6) | (cast[u32](b2) & 0x3F);
        return (cp, 3);
    }
    const b1: u8 = bytes[offset + 1];
    const b2: u8 = bytes[offset + 2];
    const b3: u8 = bytes[offset + 3];
    const cp: u32 = ((cast[u32](b0) & 0x07) << 18) | ((cast[u32](b1) & 0x3F) << 12) | ((cast[u32](b2) & 0x3F) << 6) | (cast[u32](b3) & 0x3F);
    return (cp, 4);
}

public func nextUnicodeScalarCode(code: u32) -> u32 {
    if (code == 0xD7FF) {
        return 0xE000;
    }
    return code + 1;
}
