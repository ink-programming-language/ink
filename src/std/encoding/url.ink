// std.encoding.url — RFC 3986 percent-encoding and x-www-form-urlencoded query string helpers.

from std.core import Error, Result, fromUtf8;
from std.core.util import decodeHexNibble, hexDigit;
from std.collections import List;
from std.fmt import StringBuilder;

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

private func encodeInto(sb: &StringBuilder, bytes: slice[u8], spaceAsPlus: bool) -> void {
    const n = bytes.len();
    for (var i: usize = 0; i < n; i += 1) {
        const b = bytes.getUnchecked(i);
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
}

private func encodeImpl(s: &const string, spaceAsPlus: bool) -> string {
    const bytes = s.bytes();
    var sb = StringBuilder.withCapacity(bytes.len());
    encodeInto(sb, bytes, spaceAsPlus);
    return sb.toString();
}

private func decodeBytes(bytes: slice[u8], plusAsSpace: bool) -> Result[string, UrlError] {
    const n = bytes.len();
    var out = List[u8].withCapacity(n);
    var i: usize = 0;
    while (i < n) {
        const b = bytes.getUnchecked(i);
        if (b == 37) { // '%'
            if (i + 2 >= n) {
                return Result[string, UrlError].err(UrlError("incomplete percent-escape sequence"));
            }
            const hi = decodeHexNibble(bytes.getUnchecked(i + 1));
            const lo = decodeHexNibble(bytes.getUnchecked(i + 2));
            if ((hi | lo) < 0) {
                return Result[string, UrlError].err(UrlError("invalid hex digit in percent-escape"));
            }
            out.push(cast[u8]((hi << 4) | lo));
            i += 3;
        } elif (plusAsSpace && b == 43) { // '+'
            out.push(32);
            i += 1;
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

public func percentEncode(s: &const string) -> string {
    return encodeImpl(s, false);
}

public func percentDecode(s: &const string) -> Result[string, UrlError] {
    return decodeBytes(s.bytes(), false);
}

public func encodeFormComponent(s: &const string) -> string {
    return encodeImpl(s, true);
}

public func decodeFormComponent(s: &const string) -> Result[string, UrlError] {
    return decodeBytes(s.bytes(), true);
}

public func parseQuery(query: &const string) -> Result[List[tuple[string, string]], UrlError] {
    var out = List[tuple[string, string]]();
    const bytes = query.bytes();
    const n = bytes.len();
    var pos: usize = 0;
    while (pos < n) {
        var segEnd = pos;
        var eqPos: usize = n;
        while (segEnd < n && bytes.getUnchecked(segEnd) != 38) { // '&'
            if (eqPos == n && bytes.getUnchecked(segEnd) == 61) { // '='
                eqPos = segEnd;
            }
            segEnd += 1;
        }
        if (segEnd > pos) {
            if (eqPos < segEnd) {
                var k = decodeBytes(bytes[pos..eqPos], true);
                if (k.isErr()) { return Result[List[tuple[string, string]], UrlError].err(k.takeError()); }
                var v = decodeBytes(bytes[(eqPos + 1)..segEnd], true);
                if (v.isErr()) { return Result[List[tuple[string, string]], UrlError].err(v.takeError()); }
                out.push((k.take(), v.take()));
            } else {
                var k = decodeBytes(bytes[pos..segEnd], true);
                if (k.isErr()) { return Result[List[tuple[string, string]], UrlError].err(k.takeError()); }
                out.push((k.take(), ""));
            }
        }
        pos = segEnd + 1;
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
        encodeInto(sb, k.bytes(), true);
        sb.pushByte(61); // '='
        encodeInto(sb, v.bytes(), true);
    }
    return sb.toString();
}
