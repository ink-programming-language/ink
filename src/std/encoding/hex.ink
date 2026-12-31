// std.encoding.hex — Hexadecimal encoding and decoding.

from std.core import Error, Result;
from std.collections import List;
from std.fmt import StringBuilder;

public struct HexError : Error {
    public var msg: string;

    public func __construct__(&self, msg: string) -> void {
        self.msg = move(msg);
    }

    public func message(&const self) -> string { return self.msg; }
    public func code(&const self) -> i32 { return 1; }
}

private func hexDigit(nibble: u8, upper: bool) -> u8 {
    if (nibble < 10) {
        return 48 + nibble;
    }
    const base: u8 = if (upper) 65 else 97;
    return base + (nibble - 10);
}

private func decodeNibble(b: u8) -> i32 {
    if (b >= 48 && b <= 57) { return cast[i32](b - 48); }
    if (b >= 65 && b <= 70) { return cast[i32](b - 55); }
    if (b >= 97 && b <= 102) { return cast[i32](b - 87); }
    return -1;
}

public func encode(bytes: slice[u8]) -> string {
    const n = bytes.len();
    var sb = StringBuilder.withCapacity(n * 2);
    for (var i: usize = 0; i < n; i += 1) {
        const b = bytes.getUnchecked(i);
        sb.pushByte(hexDigit(b >> 4, false));
        sb.pushByte(hexDigit(b & 0x0F, false));
    }
    return sb.toString();
}

public func encodeUpper(bytes: slice[u8]) -> string {
    const n = bytes.len();
    var sb = StringBuilder.withCapacity(n * 2);
    for (var i: usize = 0; i < n; i += 1) {
        const b = bytes.getUnchecked(i);
        sb.pushByte(hexDigit(b >> 4, true));
        sb.pushByte(hexDigit(b & 0x0F, true));
    }
    return sb.toString();
}

public func decode(text: &const string) -> Result[List[u8], HexError] {
    const bytes = text.bytes();
    const n = bytes.len();
    if ((n & 1) != 0) {
        return Result[List[u8], HexError].err(HexError("hex string must have even length"));
    }
    var out = List[u8].withCapacity(n / 2);
    var i: usize = 0;
    while (i < n) {
        const hi = decodeNibble(bytes[i]);
        const lo = decodeNibble(bytes[i + 1]);
        if (hi < 0 || lo < 0) {
            return Result[List[u8], HexError].err(HexError("invalid hex digit"));
        }
        out.push(cast[u8]((hi << 4) | lo));
        i += 2;
    }
    return Result[List[u8], HexError].ok(move(out));
}
