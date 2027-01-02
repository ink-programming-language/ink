// std.encoding.hex — Hexadecimal encoding and decoding.

from std.core import Debug, Display, Error, Result, TextSink, fromUtf8Unchecked, trapCapacityOverflow;
from std.core.util import StringMaxLen, decodeHexNibble, hexDigit;
from std.collections import List;

public struct HexError : Error, Display, Debug {
    public var msg: string;

    public func __construct__(&self, msg: string) -> void {
        self.msg = move(msg);
    }

    public func message(&const self) -> string { return self.msg; }
    public func code(&const self) -> i32 { return 1; }
    public func formatTo(&const self, out: &TextSink) -> void { out.writeStr(self.msg); }
    public func debugTo(&const self, out: &TextSink) -> void {
        out.writeStr("HexError(\"");
        out.writeStr(self.msg);
        out.writeStr("\")");
    }
    public func __eq__(&const self, other: &const Self) -> bool { return self.msg == other.msg; }
}

private func encodeInto(bytes: slice[u8], dst: mut_slice[u8], uppercase: bool) -> void {
    const n = bytes.len();
    for (var i: usize = 0; i < n; i += 1) {
        const b = bytes.getUnchecked(i);
        dst.getUnchecked(i * 2) = hexDigit(b >> 4, uppercase);
        dst.getUnchecked(i * 2 + 1) = hexDigit(b & 0x0F, uppercase);
    }
}

private func encodeImpl(bytes: slice[u8], uppercase: bool) -> string {
    const n = bytes.len();
    if (n == 0) {
        return "";
    }
    const outLenOpt = n.checkedMul(2);
    if (!outLenOpt.hasValue() || outLenOpt.value() > StringMaxLen) {
        trapCapacityOverflow();
    }
    const outLen = outLenOpt.value();
    if (outLen <= 128) {
        var stackBuf: array[u8, 128] = [0; 128];
        const m: mut_slice[u8] = stackBuf;
        encodeInto(bytes, m, uppercase);
        const view: slice[u8] = stackBuf;
        return fromUtf8Unchecked(view[0..outLen]);
    }
    const heapBuf = allocBuffer[u8](outLen);
    encodeInto(bytes, heapBuf, uppercase);
    const view: slice[u8] = heapBuf;
    const out = fromUtf8Unchecked(view[0..outLen]);
    freeBuffer[u8](heapBuf);
    return out;
}

public func encode(bytes: slice[u8]) -> string {
    return encodeImpl(bytes, false);
}

public func encodeUpper(bytes: slice[u8]) -> string {
    return encodeImpl(bytes, true);
}

public func decodeBytes(bytes: slice[u8]) -> Result[List[u8], HexError] {
    const n = bytes.len();
    if ((n & 1) != 0) {
        return Result[List[u8], HexError].err(HexError("hex string must have even length"));
    }
    var out = List[u8].withCapacity(n / 2);
    var i: usize = 0;
    while (i < n) {
        const hi = decodeHexNibble(bytes.getUnchecked(i));
        const lo = decodeHexNibble(bytes.getUnchecked(i + 1));
        if ((hi | lo) < 0) {
            return Result[List[u8], HexError].err(HexError("invalid hex digit"));
        }
        out.push(cast[u8]((hi << 4) | lo));
        i += 2;
    }
    return Result[List[u8], HexError].ok(move(out));
}

public func decode(text: &const string) -> Result[List[u8], HexError] {
    return decodeBytes(text.bytes());
}
