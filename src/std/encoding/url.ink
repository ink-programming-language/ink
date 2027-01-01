// std.encoding.url — RFC 3986 percent-encoding and x-www-form-urlencoded query string helpers.

from std.core import Error, Result, fromUtf8;
from std.core.util import decodeHexNibble, hexDigit;
from std.collections import List;
from std.fmt import StringBuilder, split;

public struct UrlError : Error {
    public var msg: string;

    public func __construct__(&self, msg: string) -> void {
        self.msg = move(msg);
    }

    public func message(&const self) -> string { return self.msg; }
    public func code(&const self) -> i32 { return 1; }
}

private func isUnreserved(b: u8) -> bool {
    if ((b >= 65 && b <= 90) || (b >= 97 && b <= 122) || (b >= 48 && b <= 57)) {
        return true;
    }
    return b == 45 || b == 46 || b == 95 || b == 126; // '-', '.', '_', '~'
}

private func encodeImpl(s: &const string, spaceAsPlus: bool) -> string {
    const bytes = s.bytes();
    var sb = StringBuilder.withCapacity(bytes.len());
    for (var i: usize = 0; i < bytes.len(); i += 1) {
        const b = bytes[i];
        if (spaceAsPlus && b == 32) {
            sb.pushByte(43); // '+'
        } elif (isUnreserved(b)) {
            sb.pushByte(b);
        } else {
            sb.pushByte(37); // '%'
            sb.pushByte(hexDigit(b >> 4, true));
            sb.pushByte(hexDigit(b & 0x0F, true));
        }
    }
    return sb.toString();
}

public func percentEncode(s: &const string) -> string {
    return encodeImpl(s, false);
}

public func percentDecode(s: &const string) -> Result[string, UrlError] {
    const bytes = s.bytes();
    const n = bytes.len();
    var out = List[u8].withCapacity(n);
    var i: usize = 0;
    while (i < n) {
        const b = bytes[i];
        if (b == 37) { // '%'
            if (i + 2 >= n) {
                return Result[string, UrlError].err(UrlError("incomplete percent-escape sequence"));
            }
            const hi = decodeHexNibble(bytes[i + 1]);
            const lo = decodeHexNibble(bytes[i + 2]);
            if (hi < 0 || lo < 0) {
                return Result[string, UrlError].err(UrlError("invalid hex digit in percent-escape"));
            }
            out.push(cast[u8]((hi << 4) | lo));
            i += 3;
        } else {
            out.push(b);
            i += 1;
        }
    }
    var utf = fromUtf8(out.asSlice());
    if (utf.isErr()) {
        return Result[string, UrlError].err(UrlError("decoded URL bytes are not valid UTF-8"));
    }
    return Result[string, UrlError].ok(utf.take());
}

public func encodeFormComponent(s: &const string) -> string {
    return encodeImpl(s, true);
}

public func decodeFormComponent(s: &const string) -> Result[string, UrlError] {
    const bytes = s.bytes();
    var replaced = StringBuilder.withCapacity(bytes.len());
    for (var i: usize = 0; i < bytes.len(); i += 1) {
        const b = bytes[i];
        replaced.pushByte(if (b == 43) cast[u8](32) else b);
    }
    return percentDecode(replaced.toString());
}

public func parseQuery(query: &const string) -> Result[List[tuple[string, string]], UrlError] {
    var out = List[tuple[string, string]]();
    if (query.isEmpty()) {
        return Result[List[tuple[string, string]], UrlError].ok(move(out));
    }
    const parts = split(query, "&");
    for (var i: usize = 0; i < parts.len(); i += 1) {
        const part = parts[i];
        if (part.isEmpty()) { continue; }
        const eqPos = part.find("=");
        if (eqPos.hasValue()) {
            const idx = eqPos.value();
            const kSlice = part.sliceUtf8(0, idx);
            const vSlice = part.sliceUtf8(idx + 1, part.len());
            if (kSlice.isErr() || vSlice.isErr()) {
                return Result[List[tuple[string, string]], UrlError].err(UrlError("invalid UTF-8 boundary in query"));
            }
            var k = decodeFormComponent(kSlice.value());
            if (k.isErr()) { return Result[List[tuple[string, string]], UrlError].err(k.takeError()); }
            var v = decodeFormComponent(vSlice.value());
            if (v.isErr()) { return Result[List[tuple[string, string]], UrlError].err(v.takeError()); }
            out.push((k.take(), v.take()));
        } else {
            var k = decodeFormComponent(part);
            if (k.isErr()) { return Result[List[tuple[string, string]], UrlError].err(k.takeError()); }
            out.push((k.take(), ""));
        }
    }
    return Result[List[tuple[string, string]], UrlError].ok(move(out));
}

public func encodeQuery(pairs: slice[tuple[string, string]]) -> string {
    var sb = StringBuilder();
    for (var i: usize = 0; i < pairs.len(); i += 1) {
        if (i > 0) {
            sb.pushByte(38); // '&'
        }
        const (k, v) = pairs.getUnchecked(i);
        sb.writeStr(encodeFormComponent(k));
        sb.pushByte(61); // '='
        sb.writeStr(encodeFormComponent(v));
    }
    return sb.toString();
}
