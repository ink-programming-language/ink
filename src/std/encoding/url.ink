// std.encoding.url — RFC 3986 URL parser/serializer, percent-encoding, and WHATWG application/x-www-form-urlencoded helpers.

from std.core import Debug, Display, Error, Result, TextSink, fromUtf8, fromUtf8Unchecked;
from std.core.util import decodeHexNibble, hexDigit;
from std.collections import List;
from std.fmt import StringBuilder;

public struct UrlError : Error, Display, Debug {
    public var msg: string;

    public func __construct__(&self, msg: string) -> void {
        self.msg = move(msg);
    }

    public func message(&const self) -> string { return self.msg; }
    public func code(&const self) -> i32 { return 1; }
    public func formatTo(&const self, out: &TextSink) -> void { out.writeStr(self.msg); }
    public func debugTo(&const self, out: &TextSink) -> void {
        out.writeStr("UrlError(\"");
        out.writeStr(self.msg);
        out.writeStr("\")");
    }
    public func __eq__(&const self, other: &const Self) -> bool { return self.msg == other.msg; }
}

private func isUnreserved(b: u8) -> bool {
    if ((b >= 65 && b <= 90) || (b >= 97 && b <= 122) || (b >= 48 && b <= 57)) {
        return true;
    }
    return b == 45 || b == 46 || b == 95 || b == 126; // '-', '.', '_', '~'
}

// WHATWG application/x-www-form-urlencoded byte set: ASCII alnum plus '*', '-', '.', '_'.
private func isFormUnencoded(b: u8) -> bool {
    if ((b >= 65 && b <= 90) || (b >= 97 && b <= 122) || (b >= 48 && b <= 57)) {
        return true;
    }
    return b == 42 || b == 45 || b == 46 || b == 95; // '*', '-', '.', '_'
}

private func encodeInto(sb: &StringBuilder, bytes: slice[u8], spaceAsPlus: bool) -> void {
    const n = bytes.len();
    for (var i: usize = 0; i < n; i += 1) {
        const b = bytes.getUnchecked(i);
        if (spaceAsPlus && b == 32) {
            sb.pushByte(43); // '+'
        } elif (if (spaceAsPlus) isFormUnencoded(b) else isUnreserved(b)) {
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

private func decodeRawBytesImpl(bytes: slice[u8], plusAsSpace: bool) -> Result[List[u8], UrlError] {
    const n = bytes.len();
    var out = List[u8].withCapacity(n);
    var i: usize = 0;
    while (i < n) {
        const b = bytes.getUnchecked(i);
        if (b == 37) { // '%'
            if (i + 2 >= n) {
                return Result[List[u8], UrlError].err(UrlError("incomplete percent-escape sequence"));
            }
            const hi = decodeHexNibble(bytes.getUnchecked(i + 1));
            const lo = decodeHexNibble(bytes.getUnchecked(i + 2));
            if ((hi | lo) < 0) {
                return Result[List[u8], UrlError].err(UrlError("invalid hex digit in percent-escape"));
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
    return Result[List[u8], UrlError].ok(move(out));
}

private func decodeBytes(bytes: slice[u8], plusAsSpace: bool) -> Result[string, UrlError] {
    var raw = decodeRawBytesImpl(bytes, plusAsSpace);
    if (raw.isErr()) {
        return Result[string, UrlError].err(raw.takeError());
    }
    const decoded = raw.take();
    var utf = fromUtf8(decoded.asSlice());
    if (utf.isErr()) {
        return Result[string, UrlError].err(UrlError("decoded URL bytes are not valid UTF-8"));
    }
    return Result[string, UrlError].ok(utf.take());
}

public func percentEncode(s: &const string) -> string {
    return encodeImpl(s, false);
}

public func percentDecodeBytes(bytes: slice[u8]) -> Result[List[u8], UrlError] {
    return decodeRawBytesImpl(bytes, false);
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

// ============================================================================
// Url — Structured RFC 3986 URI/URL parser and formatter
// ============================================================================

private func isSchemeStart(b: u8) -> bool {
    return (b >= 65 && b <= 90) || (b >= 97 && b <= 122);
}

private func isSchemeChar(b: u8) -> bool {
    return isSchemeStart(b) || (b >= 48 && b <= 57) || b == 43 || b == 45 || b == 46; // '+' '-' '.'
}

private func parseUrlPort(bytes: slice[u8]) -> Result[u16, UrlError] {
    const n = bytes.len();
    if (n == 0 || n > 5) {
        return Result[u16, UrlError].err(UrlError("invalid port in URL"));
    }
    var acc: u32 = 0;
    for (var i: usize = 0; i < n; i += 1) {
        const b = bytes.getUnchecked(i);
        if (b < 48 || b > 57) {
            return Result[u16, UrlError].err(UrlError("non-digit character in URL port"));
        }
        acc = acc * 10 + cast[u32](b - 48);
        if (acc > 65535) {
            return Result[u16, UrlError].err(UrlError("URL port out of u16 range"));
        }
    }
    return Result[u16, UrlError].ok(cast[u16](acc));
}

public struct Url : Display, Debug {
    public var scheme: string;
    public var username: string;
    public var password: optional[string];
    public var host: string;
    public var port: optional[u16];
    public var path: string;
    public var query: optional[string];
    public var fragment: optional[string];
    private var hasAuthority: bool;

    public func __construct__(&self, scheme: string = "", host: string = "", port: optional[u16] = optional[u16](), path: string = "", query: optional[string] = optional[string](), fragment: optional[string] = optional[string](), username: string = "", password: optional[string] = optional[string]()) -> void {
        self.scheme = move(scheme);
        self.username = move(username);
        self.password = move(password);
        self.host = move(host);
        self.port = port;
        self.path = move(path);
        self.query = move(query);
        self.fragment = move(fragment);
        self.hasAuthority = !self.host.isEmpty() || !self.username.isEmpty() || self.password.hasValue() || self.port.hasValue();
    }

    public static func parse(input: &const string) -> Result[Url, UrlError] {
        const bytes = input.bytes();
        const n = bytes.len();
        if (n == 0 || !isSchemeStart(bytes.getUnchecked(0))) {
            return Result[Url, UrlError].err(UrlError("URL must start with a valid scheme"));
        }
        var colonPos: usize = n;
        for (var i: usize = 1; i < n; i += 1) {
            const b = bytes.getUnchecked(i);
            if (b == 58) { // ':'
                colonPos = i;
                break;
            }
            if (!isSchemeChar(b)) {
                return Result[Url, UrlError].err(UrlError("invalid character in URL scheme"));
            }
        }
        if (colonPos == n) {
            return Result[Url, UrlError].err(UrlError("missing ':' after URL scheme"));
        }
        const scheme = fromUtf8Unchecked(bytes[0..colonPos]).toAsciiLower();
        var pos = colonPos + 1;
        var limit = n;

        // Extract #fragment
        var fragment = optional[string]();
        for (var i = pos; i < limit; i += 1) {
            if (bytes.getUnchecked(i) == 35) { // '#'
                fragment = optional[string](fromUtf8Unchecked(bytes[(i + 1)..limit]));
                limit = i;
                break;
            }
        }
        // Extract ?query
        var query = optional[string]();
        for (var i = pos; i < limit; i += 1) {
            if (bytes.getUnchecked(i) == 63) { // '?'
                query = optional[string](fromUtf8Unchecked(bytes[(i + 1)..limit]));
                limit = i;
                break;
            }
        }

        var username: string = "";
        var password = optional[string]();
        var host: string = "";
        var port = optional[u16]();
        var hasAuth = false;

        if (pos + 2 <= limit && bytes.getUnchecked(pos) == 47 && bytes.getUnchecked(pos + 1) == 47) {
            hasAuth = true;
            pos += 2;
            var authEnd = pos;
            while (authEnd < limit && bytes.getUnchecked(authEnd) != 47) {
                authEnd += 1;
            }
            // Split userinfo@hostport
            var hostStart = pos;
            for (var i = pos; i < authEnd; i += 1) {
                if (bytes.getUnchecked(i) == 64) { // '@'
                    var colonUi = i;
                    for (var j = pos; j < i; j += 1) {
                        if (bytes.getUnchecked(j) == 58) {
                            colonUi = j;
                            break;
                        }
                    }
                    username = fromUtf8Unchecked(bytes[pos..colonUi]);
                    if (colonUi < i) {
                        password = optional[string](fromUtf8Unchecked(bytes[(colonUi + 1)..i]));
                    }
                    hostStart = i + 1;
                    break;
                }
            }
            if (hostStart < authEnd && bytes.getUnchecked(hostStart) == 91) { // IPv6 literal '[...]'
                var closeIdx = hostStart + 1;
                while (closeIdx < authEnd && bytes.getUnchecked(closeIdx) != 93) {
                    closeIdx += 1;
                }
                if (closeIdx >= authEnd) {
                    return Result[Url, UrlError].err(UrlError("unclosed '[' in IPv6 URL host"));
                }
                host = fromUtf8Unchecked(bytes[hostStart..(closeIdx + 1)]);
                if (closeIdx + 1 < authEnd) {
                    if (bytes.getUnchecked(closeIdx + 1) != 58) {
                        return Result[Url, UrlError].err(UrlError("expected ':' after IPv6 literal in URL"));
                    }
                    var pRes = parseUrlPort(bytes[(closeIdx + 2)..authEnd]);
                    if (pRes.isErr()) { return Result[Url, UrlError].err(pRes.takeError()); }
                    port = optional[u16](pRes.value());
                }
            } else {
                var portColon = authEnd;
                for (var i = hostStart; i < authEnd; i += 1) {
                    if (bytes.getUnchecked(i) == 58) {
                        portColon = i;
                        break;
                    }
                }
                host = fromUtf8Unchecked(bytes[hostStart..portColon]);
                if (portColon < authEnd) {
                    var pRes = parseUrlPort(bytes[(portColon + 1)..authEnd]);
                    if (pRes.isErr()) { return Result[Url, UrlError].err(pRes.takeError()); }
                    port = optional[u16](pRes.value());
                }
            }
            pos = authEnd;
        }

        const path = fromUtf8Unchecked(bytes[pos..limit]);
        var out = Url(move(scheme), move(host), port, move(path), move(query), move(fragment), move(username), move(password));
        out.hasAuthority = hasAuth;
        return Result[Url, UrlError].ok(move(out));
    }

    public func toString(&const self) -> string {
        var sb = StringBuilder.withCapacity(64);
        self.formatTo(sb);
        return sb.toString();
    }

    public func formatTo(&const self, out: &TextSink) -> void {
        out.writeStr(self.scheme);
        out.writeStr(":");
        if (self.hasAuthority || !self.host.isEmpty() || !self.username.isEmpty() || self.password.hasValue() || self.port.hasValue()) {
            out.writeStr("//");
            if (!self.username.isEmpty() || self.password.hasValue()) {
                out.writeStr(self.username);
                if (self.password.hasValue()) {
                    out.writeStr(":");
                    out.writeStr(self.password.value());
                }
                out.writeStr("@");
            }
            out.writeStr(self.host);
            if (self.port.hasValue()) {
                out.writeStr(":");
                out.writeStr(self.port.value().toString());
            }
        }
        out.writeStr(self.path);
        if (self.query.hasValue()) {
            out.writeStr("?");
            out.writeStr(self.query.value());
        }
        if (self.fragment.hasValue()) {
            out.writeStr("#");
            out.writeStr(self.fragment.value());
        }
    }

    public func debugTo(&const self, out: &TextSink) -> void {
        out.writeStr("Url(\"");
        self.formatTo(out);
        out.writeStr("\")");
    }

    public func __eq__(&const self, other: &const Self) -> bool {
        return self.scheme == other.scheme && self.username == other.username && self.password == other.password && self.host == other.host && self.port == other.port && self.path == other.path && self.query == other.query && self.fragment == other.fragment && self.hasAuthority == other.hasAuthority;
    }
}
