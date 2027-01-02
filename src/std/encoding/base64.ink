// std.encoding.base64 — Strict RFC 4648 Standard and URL-safe Base64 encoding/decoding.

from std.core import Debug, Display, Error, Result, TextSink, fromUtf8Unchecked, trapCapacityOverflow;
from std.core.util import StringMaxLen;
from std.collections import List;

public struct Base64Error : Error, Display, Debug {
    public var msg: string;

    public func __construct__(&self, msg: string) -> void {
        self.msg = move(msg);
    }

    public func message(&const self) -> string { return self.msg; }
    public func code(&const self) -> i32 { return 1; }
    public func formatTo(&const self, out: &TextSink) -> void { out.writeStr(self.msg); }
    public func debugTo(&const self, out: &TextSink) -> void {
        out.writeStr("Base64Error(\"");
        out.writeStr(self.msg);
        out.writeStr("\")");
    }
    public func __eq__(&const self, other: &const Self) -> bool { return self.msg == other.msg; }
}

private comptime const StdEncodeTable: array[u8, 64] = [
    65, 66, 67, 68, 69, 70, 71, 72, 73, 74, 75, 76, 77, 78, 79, 80,
    81, 82, 83, 84, 85, 86, 87, 88, 89, 90, 97, 98, 99, 100, 101, 102,
    103, 104, 105, 106, 107, 108, 109, 110, 111, 112, 113, 114, 115, 116, 117, 118,
    119, 120, 121, 122, 48, 49, 50, 51, 52, 53, 54, 55, 56, 57, 43, 47,
];

private comptime const UrlEncodeTable: array[u8, 64] = [
    65, 66, 67, 68, 69, 70, 71, 72, 73, 74, 75, 76, 77, 78, 79, 80,
    81, 82, 83, 84, 85, 86, 87, 88, 89, 90, 97, 98, 99, 100, 101, 102,
    103, 104, 105, 106, 107, 108, 109, 110, 111, 112, 113, 114, 115, 116, 117, 118,
    119, 120, 121, 122, 48, 49, 50, 51, 52, 53, 54, 55, 56, 57, 45, 95,
];

private comptime const StdDecodeTable: array[i8, 128] = [
    -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1,
    -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1,
    -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, 62, -1, -1, -1, 63,
    52, 53, 54, 55, 56, 57, 58, 59, 60, 61, -1, -1, -1, -1, -1, -1,
    -1,  0,  1,  2,  3,  4,  5,  6,  7,  8,  9, 10, 11, 12, 13, 14,
    15, 16, 17, 18, 19, 20, 21, 22, 23, 24, 25, -1, -1, -1, -1, -1,
    -1, 26, 27, 28, 29, 30, 31, 32, 33, 34, 35, 36, 37, 38, 39, 40,
    41, 42, 43, 44, 45, 46, 47, 48, 49, 50, 51, -1, -1, -1, -1, -1,
];

private comptime const UrlDecodeTable: array[i8, 128] = [
    -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1,
    -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1,
    -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, 62, -1, -1,
    52, 53, 54, 55, 56, 57, 58, 59, 60, 61, -1, -1, -1, -1, -1, -1,
    -1,  0,  1,  2,  3,  4,  5,  6,  7,  8,  9, 10, 11, 12, 13, 14,
    15, 16, 17, 18, 19, 20, 21, 22, 23, 24, 25, -1, -1, -1, -1, 63,
    -1, 26, 27, 28, 29, 30, 31, 32, 33, 34, 35, 36, 37, 38, 39, 40,
    41, 42, 43, 44, 45, 46, 47, 48, 49, 50, 51, -1, -1, -1, -1, -1,
];

private func encodeSextet(v: u8, urlSafe: bool) -> u8 {
    if (urlSafe) {
        return UrlEncodeTable[cast[usize](v)];
    }
    return StdEncodeTable[cast[usize](v)];
}

private func decodeSextet(b: u8, urlSafe: bool) -> i32 {
    if (b >= 128) {
        return -1;
    }
    if (urlSafe) {
        return cast[i32](UrlDecodeTable[cast[usize](b)]);
    }
    return cast[i32](StdDecodeTable[cast[usize](b)]);
}

private func encodeInto(bytes: slice[u8], dst: mut_slice[u8], urlSafe: bool, pad: bool) -> usize {
    const n = bytes.len();
    var i: usize = 0;
    var o: usize = 0;
    while (i + 3 <= n) {
        const b0 = cast[u32](bytes.getUnchecked(i));
        const b1 = cast[u32](bytes.getUnchecked(i + 1));
        const b2 = cast[u32](bytes.getUnchecked(i + 2));
        const triple = (b0 << 16) | (b1 << 8) | b2;
        dst.getUnchecked(o) = encodeSextet(cast[u8]((triple >> 18) & 0x3F), urlSafe);
        dst.getUnchecked(o + 1) = encodeSextet(cast[u8]((triple >> 12) & 0x3F), urlSafe);
        dst.getUnchecked(o + 2) = encodeSextet(cast[u8]((triple >> 6) & 0x3F), urlSafe);
        dst.getUnchecked(o + 3) = encodeSextet(cast[u8](triple & 0x3F), urlSafe);
        i += 3;
        o += 4;
    }
    const rem = n - i;
    if (rem == 1) {
        const b0 = cast[u32](bytes.getUnchecked(i));
        dst.getUnchecked(o) = encodeSextet(cast[u8](b0 >> 2), urlSafe);
        dst.getUnchecked(o + 1) = encodeSextet(cast[u8]((b0 & 0x03) << 4), urlSafe);
        o += 2;
        if (pad) {
            dst.getUnchecked(o) = 61; // '='
            dst.getUnchecked(o + 1) = 61;
            o += 2;
        }
    } elif (rem == 2) {
        const b0 = cast[u32](bytes.getUnchecked(i));
        const b1 = cast[u32](bytes.getUnchecked(i + 1));
        dst.getUnchecked(o) = encodeSextet(cast[u8](b0 >> 2), urlSafe);
        dst.getUnchecked(o + 1) = encodeSextet(cast[u8](((b0 & 0x03) << 4) | (b1 >> 4)), urlSafe);
        dst.getUnchecked(o + 2) = encodeSextet(cast[u8]((b1 & 0x0F) << 2), urlSafe);
        o += 3;
        if (pad) {
            dst.getUnchecked(o) = 61;
            o += 1;
        }
    }
    return o;
}

private func encodeImpl(bytes: slice[u8], urlSafe: bool, pad: bool) -> string {
    const n = bytes.len();
    if (n == 0) {
        return "";
    }
    const groups = (n / 3) + (if ((n % 3) != 0) cast[usize](1) else cast[usize](0));
    const outCapOpt = groups.checkedMul(4);
    if (!outCapOpt.hasValue() || outCapOpt.value() > StringMaxLen) {
        trapCapacityOverflow();
    }
    const outCap = outCapOpt.value();
    if (outCap <= 128) {
        var stackBuf: array[u8, 128] = [0; 128];
        const m: mut_slice[u8] = stackBuf;
        const written = encodeInto(bytes, m, urlSafe, pad);
        const view: slice[u8] = stackBuf;
        return fromUtf8Unchecked(view[0..written]);
    }
    const heapBuf = allocBuffer[u8](outCap);
    const written = encodeInto(bytes, heapBuf, urlSafe, pad);
    const view: slice[u8] = heapBuf;
    const out = fromUtf8Unchecked(view[0..written]);
    freeBuffer[u8](heapBuf);
    return out;
}

// padMode: 0 = flexible (accepts canonical padded or unpadded), 1 = strict (requires '=' padding), 2 = no-pad (forbids '=' padding)
private func decodeBytesImpl(raw: slice[u8], urlSafe: bool, padMode: u8) -> Result[List[u8], Base64Error] {
    var end = raw.len();
    var padCount: usize = 0;
    while (end > 0 && raw.getUnchecked(end - 1) == 61) {
        end -= 1;
        padCount += 1;
    }
    if (padMode == 2 && padCount > 0) {
        return Result[List[u8], Base64Error].err(Base64Error("unexpected '=' padding in unpadded base64"));
    }
    if (padMode == 1 && (raw.len() % 4) != 0) {
        return Result[List[u8], Base64Error].err(Base64Error("strict base64 length must be a multiple of 4"));
    }
    if (padCount > 2) {
        return Result[List[u8], Base64Error].err(Base64Error("invalid base64 padding"));
    }
    if (padCount > 0 && (raw.len() % 4) != 0) {
        return Result[List[u8], Base64Error].err(Base64Error("padded base64 length must be a multiple of 4"));
    }
    if ((end % 4) == 1) {
        return Result[List[u8], Base64Error].err(Base64Error("invalid base64 length"));
    }
    const remCap: usize = if ((end % 4) == 2) 1 elif ((end % 4) == 3) 2 else 0;
    const cap = (end / 4) * 3 + remCap;
    var out = List[u8].withCapacity(cap);
    var i: usize = 0;
    while (i + 4 <= end) {
        const v0 = decodeSextet(raw.getUnchecked(i), urlSafe);
        const v1 = decodeSextet(raw.getUnchecked(i + 1), urlSafe);
        const v2 = decodeSextet(raw.getUnchecked(i + 2), urlSafe);
        const v3 = decodeSextet(raw.getUnchecked(i + 3), urlSafe);
        if ((v0 | v1 | v2 | v3) < 0) {
            return Result[List[u8], Base64Error].err(Base64Error("invalid base64 character"));
        }
        const triple = (cast[u32](v0) << 18) | (cast[u32](v1) << 12) | (cast[u32](v2) << 6) | cast[u32](v3);
        out.push(cast[u8]((triple >> 16) & 0xFF));
        out.push(cast[u8]((triple >> 8) & 0xFF));
        out.push(cast[u8](triple & 0xFF));
        i += 4;
    }
    const rem = end - i;
    if (rem == 2) {
        const v0 = decodeSextet(raw.getUnchecked(i), urlSafe);
        const v1 = decodeSextet(raw.getUnchecked(i + 1), urlSafe);
        if ((v0 | v1) < 0) {
            return Result[List[u8], Base64Error].err(Base64Error("invalid base64 character"));
        }
        // RFC 4648 section 3.5: non-zero canonical trailing padding bits must be rejected.
        if ((v1 & 0x0F) != 0) {
            return Result[List[u8], Base64Error].err(Base64Error("non-zero trailing padding bits in base64"));
        }
        out.push(cast[u8]((cast[u32](v0) << 2) | (cast[u32](v1) >> 4)));
    } elif (rem == 3) {
        const v0 = decodeSextet(raw.getUnchecked(i), urlSafe);
        const v1 = decodeSextet(raw.getUnchecked(i + 1), urlSafe);
        const v2 = decodeSextet(raw.getUnchecked(i + 2), urlSafe);
        if ((v0 | v1 | v2) < 0) {
            return Result[List[u8], Base64Error].err(Base64Error("invalid base64 character"));
        }
        if ((v2 & 0x03) != 0) {
            return Result[List[u8], Base64Error].err(Base64Error("non-zero trailing padding bits in base64"));
        }
        out.push(cast[u8]((cast[u32](v0) << 2) | (cast[u32](v1) >> 4)));
        out.push(cast[u8](((cast[u32](v1) & 0x0F) << 4) | (cast[u32](v2) >> 2)));
    }
    return Result[List[u8], Base64Error].ok(move(out));
}

public func encode(bytes: slice[u8]) -> string { return encodeImpl(bytes, false, true); }
public func encodeNoPad(bytes: slice[u8]) -> string { return encodeImpl(bytes, false, false); }
public func encodeUrl(bytes: slice[u8]) -> string { return encodeImpl(bytes, true, true); }
public func encodeUrlNoPad(bytes: slice[u8]) -> string { return encodeImpl(bytes, true, false); }
public func decode(text: &const string) -> Result[List[u8], Base64Error] { return decodeBytesImpl(text.bytes(), false, 0); }
public func decodeBytes(bytes: slice[u8]) -> Result[List[u8], Base64Error] { return decodeBytesImpl(bytes, false, 0); }
public func decodeStrict(text: &const string) -> Result[List[u8], Base64Error] { return decodeBytesImpl(text.bytes(), false, 1); }
public func decodeNoPad(text: &const string) -> Result[List[u8], Base64Error] { return decodeBytesImpl(text.bytes(), false, 2); }
public func decodeUrl(text: &const string) -> Result[List[u8], Base64Error] { return decodeBytesImpl(text.bytes(), true, 0); }
public func decodeUrlBytes(bytes: slice[u8]) -> Result[List[u8], Base64Error] { return decodeBytesImpl(bytes, true, 0); }
public func decodeUrlStrict(text: &const string) -> Result[List[u8], Base64Error] { return decodeBytesImpl(text.bytes(), true, 1); }
public func decodeUrlNoPad(text: &const string) -> Result[List[u8], Base64Error] { return decodeBytesImpl(text.bytes(), true, 2); }
