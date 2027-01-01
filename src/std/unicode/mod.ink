// std.unicode — UTF-8/UTF-16/UTF-32 codecs, Unicode scalar classification, and case mapping.
// Zero dependency on std.fmt so std.fmt can depend on std.unicode.

from std.core import Error, Result, Utf8Error, fromUtf8Unchecked, trapBoundsCheck;
from std.core.util import decodeUtf8Scalar, encodeUtf8Scalar, findInvalidUtf8Byte, utf8ScalarByteLen;
from std.collections import List;

// ============================================================================
// Codec error types
// ============================================================================

public struct Utf16Error : Error {
    public const index: usize;

    public func __construct__(&self, index: usize) -> void {
        self.index = index;
    }

    public func message(&const self) -> string {
        return "invalid UTF-16 code unit sequence at index " + self.index.toString();
    }

    public func code(&const self) -> i32 {
        return 1;
    }

    public func __eq__(&const self, other: &const Self) -> bool {
        return self.index == other.index;
    }
}

public struct Utf32Error : Error {
    public const index: usize;

    public func __construct__(&self, index: usize) -> void {
        self.index = index;
    }

    public func message(&const self) -> string {
        return "invalid Unicode scalar value at index " + self.index.toString();
    }

    public func code(&const self) -> i32 {
        return 1;
    }

    public func __eq__(&const self, other: &const Self) -> bool {
        return self.index == other.index;
    }
}

private func appendScalarUtf8(out: &List[u8], ch: char) -> void {
    var tmp: array[u8, 4] = [0; 4];
    const dst: mut_slice[u8] = tmp;
    const n = encodeUtf8Scalar(ch, dst);
    const view: slice[u8] = tmp;
    out.extendFromSlice(view[0..n]);
}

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
    const needed = utf8ScalarByteLen(ch);
    if (dst.len() < needed) {
        trapBoundsCheck();
    }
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

public func decodeUtf16(units: slice[u16]) -> Result[string, Utf16Error] {
    var buf = List[u8].withCapacity(units.len());
    var i: usize = 0;
    const n = units.len();
    while (i < n) {
        const u = units.getUnchecked(i);
        if (isHighSurrogate(u)) {
            if (i + 1 >= n || !isLowSurrogate(units.getUnchecked(i + 1))) {
                return Result[string, Utf16Error].err(Utf16Error(i));
            }
            const lo = units.getUnchecked(i + 1);
            const cp = 0x10000 + ((cast[u32](u - 0xD800) << 10) | cast[u32](lo - 0xDC00));
            appendScalarUtf8(buf, char.fromU32(cp).value());
            i += 2;
        } elif (isLowSurrogate(u)) {
            return Result[string, Utf16Error].err(Utf16Error(i));
        } else {
            appendScalarUtf8(buf, char.fromU32(cast[u32](u)).value());
            i += 1;
        }
    }
    return Result[string, Utf16Error].ok(fromUtf8Unchecked(buf.asSlice()));
}

public func encodeUtf32(s: &const string) -> List[u32] {
    var out = List[u32].withCapacity(s.len());
    for (ch in s.chars()) {
        out.push(cast[u32](ch));
    }
    return out;
}

public func decodeUtf32(codePoints: slice[u32]) -> Result[string, Utf32Error] {
    var buf = List[u8].withCapacity(codePoints.len());
    const n = codePoints.len();
    for (var i: usize = 0; i < n; i += 1) {
        const cp = codePoints.getUnchecked(i);
        if (cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) {
            return Result[string, Utf32Error].err(Utf32Error(i));
        }
        appendScalarUtf8(buf, char.fromU32(cp).value());
    }
    return Result[string, Utf32Error].ok(fromUtf8Unchecked(buf.asSlice()));
}

// ============================================================================
// Unicode scalar properties & case mapping (ASCII + Latin-1 + Latin Ext-A + Greek + Cyrillic + CJK/Kana/Hangul)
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

private func isLatinExtAUpper(cp: u32) -> bool {
    if (cp >= 0x0100 && cp <= 0x0136) { return (cp & 1) == 0; }
    if (cp >= 0x0139 && cp <= 0x0147) { return (cp & 1) == 1; }
    if (cp >= 0x014A && cp <= 0x0176) { return (cp & 1) == 0; }
    if (cp == 0x0178) { return true; } // Ÿ
    if (cp >= 0x0179 && cp <= 0x017D) { return (cp & 1) == 1; }
    return false;
}

private func isLatinExtALower(cp: u32) -> bool {
    if (cp >= 0x0101 && cp <= 0x0137) { return (cp & 1) == 1; }
    if (cp == 0x0138) { return true; } // ĸ
    if (cp >= 0x013A && cp <= 0x0148) { return (cp & 1) == 0; }
    if (cp == 0x0149) { return true; } // ŉ
    if (cp >= 0x014B && cp <= 0x0177) { return (cp & 1) == 1; }
    if (cp >= 0x017A && cp <= 0x017E) { return (cp & 1) == 0; }
    if (cp == 0x017F) { return true; } // ſ (long s)
    return false;
}

public func isUppercase(ch: char) -> bool {
    const cp = cast[u32](ch);
    if (cp >= 0x41 && cp <= 0x5A) { return true; }
    if (cp >= 0xC0 && cp <= 0xD6) { return true; }
    if (cp >= 0xD8 && cp <= 0xDE) { return true; }
    if (isLatinExtAUpper(cp)) { return true; }
    if (cp == 0x0386 || (cp >= 0x0388 && cp <= 0x038A) || cp == 0x038C || (cp >= 0x038E && cp <= 0x038F)) { return true; } // Accented Greek uppercase (Ά, Έ..Ί, Ό, Ύ..Ώ)
    if (cp >= 0x0391 && cp <= 0x03A1) { return true; } // Greek Alpha-Rho
    if (cp >= 0x03A3 && cp <= 0x03AB) { return true; } // Greek Sigma-Upsilon (incl. Ϊ, Ϋ)
    if (cp >= 0x0400 && cp <= 0x042F) { return true; } // Cyrillic (incl. Ё U+0401)
    return false;
}

public func isLowercase(ch: char) -> bool {
    const cp = cast[u32](ch);
    if (cp >= 0x61 && cp <= 0x7A) { return true; }
    if (cp >= 0xDF && cp <= 0xF6) { return true; }
    if (cp >= 0xF8 && cp <= 0xFF) { return true; }
    if (isLatinExtALower(cp)) { return true; }
    if (cp == 0x0390 || (cp >= 0x03AC && cp <= 0x03CE)) { return true; } // Greek lowercase (incl. ΐ, ά..ώ, ς, ϊ, ϋ)
    if (cp >= 0x0430 && cp <= 0x045F) { return true; } // Cyrillic lowercase (incl. ё U+0451)
    return false;
}

public func isAlphabetic(ch: char) -> bool {
    const cp = cast[u32](ch);
    if (isUppercase(ch) || isLowercase(ch)) { return true; }
    // Hiragana letters (excluding unassigned U+3040, U+3097..U+309C)
    if ((cp >= 0x3041 && cp <= 0x3096) || (cp >= 0x309D && cp <= 0x309F)) { return true; }
    // Katakana letters (excluding punctuation U+30A0, U+30FB)
    if ((cp >= 0x30A1 && cp <= 0x30FA) || (cp >= 0x30FC && cp <= 0x30FF)) { return true; }
    // CJK Unified Ideographs and Hangul Syllables (U+AC00..U+D7A3)
    if (cp >= 0x4E00 && cp <= 0x9FFF) { return true; }
    if (cp >= 0xAC00 && cp <= 0xD7A3) { return true; }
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
    if (cp == 0x0130) {
        return 'i'; // İ -> i (single-char simple lowercase)
    }
    if (cp == 0x0178) {
        return char.fromU32(0x00FF).value(); // Ÿ -> ÿ
    }
    if (isLatinExtAUpper(cp)) {
        return char.fromU32(cp + 1).value();
    }
    if (cp == 0x0386) { return char.fromU32(0x03AC).value(); } // Ά -> ά
    if (cp >= 0x0388 && cp <= 0x038A) { return char.fromU32(cp + 0x25).value(); } // Έ..Ί -> έ..ί
    if (cp == 0x038C) { return char.fromU32(0x03CC).value(); } // Ό -> ό
    if (cp >= 0x038E && cp <= 0x038F) { return char.fromU32(cp + 0x3F).value(); } // Ύ..Ώ -> ύ..ώ
    if ((cp >= 0x0391 && cp <= 0x03A1) || (cp >= 0x03A3 && cp <= 0x03AB) || (cp >= 0x0410 && cp <= 0x042F)) {
        return char.fromU32(cp + 0x20).value();
    }
    if (cp >= 0x0400 && cp <= 0x040F) {
        return char.fromU32(cp + 0x50).value(); // Cyrillic Ѐ..Џ -> ѐ..џ (incl. Ё -> ё)
    }
    return ch;
}

public func toUppercaseChar(ch: char) -> char {
    const cp = cast[u32](ch);
    if ((cp >= 0x61 && cp <= 0x7A) || (cp >= 0xE0 && cp <= 0xF6) || (cp >= 0xF8 && cp <= 0xFE)) {
        return char.fromU32(cp - 0x20).value();
    }
    if (cp == 0x00FF) {
        return char.fromU32(0x0178).value(); // ÿ -> Ÿ
    }
    if (cp == 0x0131) {
        return 'I'; // ı (dotless i) -> I
    }
    if (cp == 0x017F) {
        return 'S'; // long s -> S
    }
    if (isLatinExtALower(cp) && cp != 0x0138 && cp != 0x0149) {
        return char.fromU32(cp - 1).value();
    }
    if (cp == 0x03AC) { return char.fromU32(0x0386).value(); } // ά -> Ά
    if (cp >= 0x03AD && cp <= 0x03AF) { return char.fromU32(cp - 0x25).value(); } // έ..ί -> Έ..Ί
    if (cp == 0x03C2) {
        return char.fromU32(0x03A3).value(); // final sigma ς -> Σ
    }
    if (cp == 0x03CC) { return char.fromU32(0x038C).value(); } // ό -> Ό
    if (cp >= 0x03CD && cp <= 0x03CE) { return char.fromU32(cp - 0x3F).value(); } // ύ..ώ -> Ύ..Ώ
    if ((cp >= 0x03B1 && cp <= 0x03C1) || (cp >= 0x03C3 && cp <= 0x03CB) || (cp >= 0x0430 && cp <= 0x044F)) {
        return char.fromU32(cp - 0x20).value();
    }
    if (cp >= 0x0450 && cp <= 0x045F) {
        return char.fromU32(cp - 0x50).value(); // Cyrillic ѐ..џ -> Ѐ..Џ (incl. ё -> Ё)
    }
    return ch;
}

private func isCaseIgnorableChar(ch: char) -> bool {
    const cp = cast[u32](ch);
    if (cp == 0x27 || cp == 0x2E || cp == 0x3A || cp == 0x00AD || cp == 0x2019 || cp == 0x200C || cp == 0x200D) {
        return true;
    }
    if (cp >= 0x0300 && cp <= 0x036F) {
        return true; // Combining Diacritical Marks
    }
    return false;
}

private func isPureAscii(bytes: slice[u8]) -> bool {
    const n = bytes.len();
    for (var i: usize = 0; i < n; i += 1) {
        if (bytes.getUnchecked(i) >= 0x80) {
            return false;
        }
    }
    return true;
}

public func toLowercase(s: &const string) -> string {
    const bytes = s.bytes();
    if (isPureAscii(bytes)) {
        return s.toAsciiLower();
    }
    var chars = List[char].withCapacity(bytes.len());
    for (ch in s.chars()) {
        chars.push(ch);
    }
    var buf = List[u8].withCapacity(bytes.len());
    const n = chars.len();
    for (var i: usize = 0; i < n; i += 1) {
        const ch = chars[i];
        const cp = cast[u32](ch);
        if (cp == 0x0130) {
            // Unicode SpecialCasing: İ (U+0130) -> 'i' + U+0307 (COMBINING DOT ABOVE)
            buf.push(105); // 'i'
            buf.push(0xCC);
            buf.push(0x87);
        } elif (cp == 0x03A3) {
            // Unicode SpecialCasing Final_Sigma: preceded by cased and not followed by cased (ignoring case-ignorable chars).
            var hasBefore = false;
            var j = i;
            while (j > 0) {
                j -= 1;
                const prev = chars[j];
                if (isCaseIgnorableChar(prev)) {
                    continue;
                }
                hasBefore = isUppercase(prev) || isLowercase(prev);
                break;
            }
            var hasAfter = false;
            var k = i + 1;
            while (k < n) {
                const next = chars[k];
                if (isCaseIgnorableChar(next)) {
                    k += 1;
                    continue;
                }
                hasAfter = isUppercase(next) || isLowercase(next);
                break;
            }
            const sigma = if (hasBefore && !hasAfter) char.fromU32(0x03C2).value() else char.fromU32(0x03C3).value();
            appendScalarUtf8(buf, sigma);
        } else {
            appendScalarUtf8(buf, toLowercaseChar(ch));
        }
    }
    return fromUtf8Unchecked(buf.asSlice());
}

public func toUppercase(s: &const string) -> string {
    const bytes = s.bytes();
    if (isPureAscii(bytes)) {
        return s.toAsciiUpper();
    }
    var buf = List[u8].withCapacity(bytes.len());
    for (ch in s.chars()) {
        if (cast[u32](ch) == 0x00DF) {
            // Unicode SpecialCasing: ß -> SS
            buf.push(cast[u8]('S'));
            buf.push(cast[u8]('S'));
        } else {
            appendScalarUtf8(buf, toUppercaseChar(ch));
        }
    }
    return fromUtf8Unchecked(buf.asSlice());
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
    // Scan backwards from the end along UTF-8 scalar boundaries (O(trailing whitespace)).
    var end: usize = n;
    while (end > start) {
        var prev = end - 1;
        while (prev > start && (bytes[prev] & 0xC0) == 0x80) {
            prev -= 1;
        }
        const dec = decodeUtf8Scalar(bytes, prev);
        if (!dec.hasValue()) {
            break;
        }
        const (cp, _) = dec.value();
        if (!isWhitespace(char.fromU32(cp).value())) {
            break;
        }
        end = prev;
    }
    if (start == 0 && end == n) {
        return s;
    }
    var sliced = s.sliceUtf8(start, end);
    if (sliced.isOk()) {
        return sliced.take();
    }
    return "";
}
