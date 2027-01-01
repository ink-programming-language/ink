// std.encoding.hex — Hexadecimal encoding and decoding.

from std.core import Error, Result;
from std.core.util import decodeHexNibble, hexDigit;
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

private func encodeImpl(bytes: slice[u8], uppercase: bool) -> string {
    const n = bytes.len();
    var sb = StringBuilder.withCapacity(n * 2);
    for (var i: usize = 0; i < n; i += 1) {
        const b = bytes.getUnchecked(i);
        sb.pushByte(hexDigit(b >> 4, uppercase));
        sb.pushByte(hexDigit(b & 0x0F, uppercase));
    }
    return sb.toString();
}

public func encode(bytes: slice[u8]) -> string {
    return encodeImpl(bytes, false);
}

public func encodeUpper(bytes: slice[u8]) -> string {
    return encodeImpl(bytes, true);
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
        const hi = decodeHexNibble(bytes[i]);
        const lo = decodeHexNibble(bytes[i + 1]);
        if (hi < 0 || lo < 0) {
            return Result[List[u8], HexError].err(HexError("invalid hex digit"));
        }
        out.push(cast[u8]((hi << 4) | lo));
        i += 2;
    }
    return Result[List[u8], HexError].ok(move(out));
}
