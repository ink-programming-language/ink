// std.unicode — UTF-8/UTF-16/UTF-32 codecs, Unicode scalar classification, and case mapping.

from std.core import Result, Utf8Error, fromUtf8;
from std.core.util import decodeUtf8Scalar, encodeUtf8Scalar, findInvalidUtf8Byte;
from std.collections import List;
from std.fmt import StringBuilder;

// ============================================================================
// UTF-8 helpers
// ============================================================================

public func validateUtf8(bytes: slice[u8]) -> Result[tuple[], Utf8Error] {
    const bad = findInvalidUtf8Byte(bytes);
    if (bad.hasValue()) {
        return Result[tuple[], Utf8Error].err(Utf8Error(bad.value()));
    }
    return Result[tuple[], Utf8Error].ok(());
}

public func encodeUtf8(ch: char, dst: mut_slice[u8]) -> usize {
    return encodeUtf8Scalar(ch, dst);
}

public func decodeUtf8At(bytes: slice[u8], offset: usize) -> optional[tuple[char, usize]] {
    const decoded = decodeUtf8Scalar(bytes, offset);
    if (!decoded.hasValue()) {
        return optional[tuple[char, usize]]();
    }
    const (cp, width) = decoded.value();
    return optional[tuple[char, usize]]((char.fromU32(cp).value(), width));
}

// ============================================================================
// UTF-16 & UTF-32 codecs
// ============================================================================

public func isHighSurrogate(unit: u16) -> bool {
    return unit >= 0xD800 && unit <= 0xDBFF;
}

public func isLowSurrogate(unit: u16) -> bool {
    return unit >= 0xDC00 && unit <= 0xDFFF;
}

public func encodeUtf16(s: &const string) -> List[u16] {
    var out = List[u16].withCapacity(s.len());
    for (ch in s.chars()) {
        const cp = cast[u32](ch);
        if (cp <= 0xFFFF) {
            out.push(cast[u16](cp));
        } else {
            const adj = cp - 0x10000;
            out.push(cast[u16](0xD800 | (adj >> 10)));
            out.push(cast[u16](0xDC00 | (adj & 0x3FF)));
        }
    }
    return out;
}

public func decodeUtf16(units: slice[u16]) -> Result[string, Utf8Error] {
    var sb = StringBuilder.withCapacity(units.len());
    var i: usize = 0;
    const n = units.len();
    while (i < n) {
        const u = units.getUnchecked(i);
        if (isHighSurrogate(u)) {
            if (i + 1 >= n || !isLowSurrogate(units.getUnchecked(i + 1))) {
                return Result[string, Utf8Error].err(Utf8Error(i));
            }
            const lo = units.getUnchecked(i + 1);
            const cp = 0x10000 + ((cast[u32](u - 0xD800) << 10) | cast[u32](lo - 0xDC00));
            sb.pushChar(char.fromU32(cp).value());
            i += 2;
        } elif (isLowSurrogate(u)) {
            return Result[string, Utf8Error].err(Utf8Error(i));
        } else {
            sb.pushChar(char.fromU32(cast[u32](u)).value());
            i += 1;
        }
    }
    return Result[string, Utf8Error].ok(sb.toString());
}

public func encodeUtf32(s: &const string) -> List[u32] {
    var out = List[u32]();
    for (ch in s.chars()) {
        out.push(cast[u32](ch));
    }
    return out;
}

public func decodeUtf32(codePoints: slice[u32]) -> Result[string, Utf8Error] {
    var sb = StringBuilder.withCapacity(codePoints.len());
    const n = codePoints.len();
    for (var i: usize = 0; i < n; i += 1) {
        const cp = codePoints.getUnchecked(i);
        if (cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) {
            return Result[string, Utf8Error].err(Utf8Error(i));
        }
        sb.pushChar(char.fromU32(cp).value());
    }
    return Result[string, Utf8Error].ok(sb.toString());
}

// ============================================================================
// Unicode scalar properties & case mapping (ASCII + Latin-1 + General Whitespace)
// ============================================================================

public func isWhitespace(ch: char) -> bool {
    const cp = cast[u32](ch);
    if (cp == 0x20 || (cp >= 0x09 && cp <= 0x0D)) { return true; }
    if (cp == 0x85 || cp == 0xA0 || cp == 0x1680) { return true; }
    if (cp >= 0x2000 && cp <= 0x200A) { return true; }
    if (cp == 0x2028 || cp == 0x2029 || cp == 0x202F || cp == 0x205F || cp == 0x3000) { return true; }
    return false;
}

public func isControl(ch: char) -> bool {
    const cp = cast[u32](ch);
    return cp <= 0x1F || (cp >= 0x7F && cp <= 0x9F);
}

public func isDecimalDigit(ch: char) -> bool {
    const cp = cast[u32](ch);
    return cp >= 0x30 && cp <= 0x39;
}

public func isUppercase(ch: char) -> bool {
    const cp = cast[u32](ch);
    if (cp >= 0x41 && cp <= 0x5A) { return true; }
    if (cp >= 0xC0 && cp <= 0xD6) { return true; }
    if (cp >= 0xD8 && cp <= 0xDE) { return true; }
    if (cp >= 0x0391 && cp <= 0x03A1) { return true; } // Greek A-Rho
    if (cp >= 0x03A3 && cp <= 0x03AB) { return true; } // Greek Sigma-Upsilon
    if (cp >= 0x0410 && cp <= 0x042F) { return true; } // Cyrillic
    return false;
}

public func isLowercase(ch: char) -> bool {
    const cp = cast[u32](ch);
    if (cp >= 0x61 && cp <= 0x7A) { return true; }
    if (cp >= 0xDF && cp <= 0xF6) { return true; }
    if (cp >= 0xF8 && cp <= 0xFF) { return true; }
    if (cp >= 0x03B1 && cp <= 0x03C1) { return true; }
    if (cp >= 0x03C3 && cp <= 0x03CB) { return true; }
    if (cp >= 0x0430 && cp <= 0x044F) { return true; }
    return false;
}

public func isAlphabetic(ch: char) -> bool {
    const cp = cast[u32](ch);
    if (isUppercase(ch) || isLowercase(ch)) { return true; }
    // CJK Unified Ideographs, Hiragana, Katakana, Hangul Syllables
    if (cp >= 0x3040 && cp <= 0x30FF) { return true; }
    if (cp >= 0x4E00 && cp <= 0x9FFF) { return true; }
    if (cp >= 0xAC00 && cp <= 0xD7AF) { return true; }
    return false;
}

public func isAlphanumeric(ch: char) -> bool {
    return isAlphabetic(ch) || isDecimalDigit(ch);
}

public func toLowercaseChar(ch: char) -> char {
    const cp = cast[u32](ch);
    if ((cp >= 0x41 && cp <= 0x5A) || (cp >= 0xC0 && cp <= 0xD6) || (cp >= 0xD8 && cp <= 0xDE)) {
        return char.fromU32(cp + 0x20).value();
    }
    if ((cp >= 0x0391 && cp <= 0x03A1) || (cp >= 0x03A3 && cp <= 0x03AB) || (cp >= 0x0410 && cp <= 0x042F)) {
        return char.fromU32(cp + 0x20).value();
    }
    return ch;
}

public func toUppercaseChar(ch: char) -> char {
    const cp = cast[u32](ch);
    if ((cp >= 0x61 && cp <= 0x7A) || (cp >= 0xE0 && cp <= 0xF6) || (cp >= 0xF8 && cp <= 0xFE)) {
        return char.fromU32(cp - 0x20).value();
    }
    if ((cp >= 0x03B1 && cp <= 0x03C1) || (cp >= 0x03C3 && cp <= 0x03CB) || (cp >= 0x0430 && cp <= 0x044F)) {
        return char.fromU32(cp - 0x20).value();
    }
    return ch;
}

public func toLowercase(s: &const string) -> string {
    var sb = StringBuilder.withCapacity(s.len());
    for (ch in s.chars()) {
        sb.pushChar(toLowercaseChar(ch));
    }
    return sb.toString();
}

public func toUppercase(s: &const string) -> string {
    var sb = StringBuilder.withCapacity(s.len());
    for (ch in s.chars()) {
        sb.pushChar(toUppercaseChar(ch));
    }
    return sb.toString();
}

public func trimWhitespace(s: &const string) -> string {
    const bytes = s.bytes();
    const n = bytes.len();
    var start: usize = 0;
    while (start < n) {
        const dec = decodeUtf8Scalar(bytes, start);
        if (!dec.hasValue()) {
            break;
        }
        const (cp, w) = dec.value();
        if (!isWhitespace(char.fromU32(cp).value())) {
            break;
        }
        start += w;
    }
    var end = start;
    var pos = start;
    while (pos < n) {
        const dec = decodeUtf8Scalar(bytes, pos);
        if (!dec.hasValue()) {
            break;
        }
        const (cp, w) = dec.value();
        pos += w;
        if (!isWhitespace(char.fromU32(cp).value())) {
            end = pos;
        }
    }
    var parsed = fromUtf8(bytes[start..end]);
    if (parsed.isOk()) {
        return parsed.take();
    }
    return "";
}
