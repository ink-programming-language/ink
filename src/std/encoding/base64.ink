// std.encoding.base64 — Strict RFC 4648 Standard and URL-safe Base64 encoding/decoding.

from std.core import Error, Result;
from std.collections import List;
from std.fmt import StringBuilder;

public struct Base64Error : Error {
    public var msg: string;

    public func __construct__(&self, msg: string) -> void {
        self.msg = move(msg);
    }

    public func message(&const self) -> string { return self.msg; }
    public func code(&const self) -> i32 { return 1; }
}

private func encodeSextet(v: u8, urlSafe: bool) -> u8 {
    if (v < 26) { return 65 + v; }
    if (v < 52) { return 97 + (v - 26); }
    if (v < 62) { return 48 + (v - 52); }
    if (v == 62) { return if (urlSafe) cast[u8](45) else cast[u8](43); } // '-' or '+'
    return if (urlSafe) cast[u8](95) else cast[u8](47); // '_' or '/'
}

private func decodeSextet(b: u8, urlSafe: bool) -> i32 {
    if (b >= 65 && b <= 90) { return cast[i32](b - 65); }
    if (b >= 97 && b <= 122) { return cast[i32](b - 97 + 26); }
    if (b >= 48 && b <= 57) { return cast[i32](b - 48 + 52); }
    if (!urlSafe) {
        if (b == 43) { return 62; }
        if (b == 47) { return 63; }
    } else {
        if (b == 45) { return 62; }
        if (b == 95) { return 63; }
    }
    return -1;
}

private func encodeImpl(bytes: slice[u8], urlSafe: bool, pad: bool) -> string {
    const n = bytes.len();
    var sb = StringBuilder.withCapacity(((n + 2) / 3) * 4);
    var i: usize = 0;
    while (i + 3 <= n) {
        const b0 = cast[u32](bytes.getUnchecked(i));
        const b1 = cast[u32](bytes.getUnchecked(i + 1));
        const b2 = cast[u32](bytes.getUnchecked(i + 2));
        const triple = (b0 << 16) | (b1 << 8) | b2;
        sb.pushByte(encodeSextet(cast[u8]((triple >> 18) & 0x3F), urlSafe));
        sb.pushByte(encodeSextet(cast[u8]((triple >> 12) & 0x3F), urlSafe));
        sb.pushByte(encodeSextet(cast[u8]((triple >> 6) & 0x3F), urlSafe));
        sb.pushByte(encodeSextet(cast[u8](triple & 0x3F), urlSafe));
        i += 3;
    }
    const rem = n - i;
    if (rem == 1) {
        const b0 = cast[u32](bytes.getUnchecked(i));
        sb.pushByte(encodeSextet(cast[u8](b0 >> 2), urlSafe));
        sb.pushByte(encodeSextet(cast[u8]((b0 & 0x03) << 4), urlSafe));
        if (pad) {
            sb.pushByte(61); // '='
            sb.pushByte(61);
        }
    } elif (rem == 2) {
        const b0 = cast[u32](bytes.getUnchecked(i));
        const b1 = cast[u32](bytes.getUnchecked(i + 1));
        sb.pushByte(encodeSextet(cast[u8](b0 >> 2), urlSafe));
        sb.pushByte(encodeSextet(cast[u8](((b0 & 0x03) << 4) | (b1 >> 4)), urlSafe));
        sb.pushByte(encodeSextet(cast[u8]((b1 & 0x0F) << 2), urlSafe));
        if (pad) {
            sb.pushByte(61);
        }
    }
    return sb.toString();
}

private func decodeImpl(text: &const string, urlSafe: bool) -> Result[List[u8], Base64Error] {
    const raw = text.bytes();
    var end = raw.len();
    var padCount: usize = 0;
    while (end > 0 && raw[end - 1] == 61) {
        end -= 1;
        padCount += 1;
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
    var out = List[u8].withCapacity((end * 3) / 4);
    var i: usize = 0;
    while (i + 4 <= end) {
        const v0 = decodeSextet(raw[i], urlSafe);
        const v1 = decodeSextet(raw[i + 1], urlSafe);
        const v2 = decodeSextet(raw[i + 2], urlSafe);
        const v3 = decodeSextet(raw[i + 3], urlSafe);
        if (v0 < 0 || v1 < 0 || v2 < 0 || v3 < 0) {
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
        const v0 = decodeSextet(raw[i], urlSafe);
        const v1 = decodeSextet(raw[i + 1], urlSafe);
        if (v0 < 0 || v1 < 0) {
            return Result[List[u8], Base64Error].err(Base64Error("invalid base64 character"));
        }
        // RFC 4648 section 3.5: non-zero canonical trailing padding bits must be rejected.
        if ((v1 & 0x0F) != 0) {
            return Result[List[u8], Base64Error].err(Base64Error("non-zero trailing padding bits in base64"));
        }
        out.push(cast[u8]((cast[u32](v0) << 2) | (cast[u32](v1) >> 4)));
    } elif (rem == 3) {
        const v0 = decodeSextet(raw[i], urlSafe);
        const v1 = decodeSextet(raw[i + 1], urlSafe);
        const v2 = decodeSextet(raw[i + 2], urlSafe);
        if (v0 < 0 || v1 < 0 || v2 < 0) {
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
public func decode(text: &const string) -> Result[List[u8], Base64Error] { return decodeImpl(text, false); }
public func decodeUrl(text: &const string) -> Result[List[u8], Base64Error] { return decodeImpl(text, true); }
