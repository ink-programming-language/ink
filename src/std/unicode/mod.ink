// std.unicode — Full Unicode 15.1 (via pinned utf8proc 2.9.0 PAL) properties, case mapping, normalization (NFC/NFD/NFKC/NFKD), UAX #29 graphemes, display width, and UTF-8/UTF-16/UTF-32 codecs.
// Zero dependency on std.fmt so std.fmt can depend on std.unicode.

from std.core import Debug, Display, Error, Result, TextSink, Utf8Error, fromUtf8Unchecked, isComptime, trapBoundsCheck;
from std.core.util import decodeUtf8Scalar, encodeUtf8Scalar, findInvalidUtf8Byte, utf8ScalarByteLen;
from std.collections import List;

public comptime const UNICODE_VERSION: string = "15.1.0";
public comptime const REPLACEMENT_CHAR: char = char.fromU32(0xFFFD).value();

#[abi("C"), linkImport("__ink_unicode_category")]
private func rtUnicodeCategory(cp: u32) -> u32;

#[abi("C"), linkImport("__ink_unicode_char_width")]
private func rtUnicodeCharWidth(cp: u32) -> i32;

#[abi("C"), linkImport("__ink_unicode_to_lower")]
private func rtUnicodeToLower(cp: u32) -> u32;

#[abi("C"), linkImport("__ink_unicode_to_upper")]
private func rtUnicodeToUpper(cp: u32) -> u32;

#[abi("C"), linkImport("__ink_unicode_to_title")]
private func rtUnicodeToTitle(cp: u32) -> u32;

#[abi("C"), linkImport("__ink_unicode_is_lower")]
private func rtUnicodeIsLower(cp: u32) -> bool;

#[abi("C"), linkImport("__ink_unicode_is_upper")]
private func rtUnicodeIsUpper(cp: u32) -> bool;

#[abi("C"), linkImport("__ink_unicode_grapheme_break")]
private func rtUnicodeGraphemeBreak(prev: u32, next: u32, state: *i32) -> bool;

#[abi("C"), linkImport("__ink_unicode_normalize")]
private func rtUnicodeNormalize(ptr: *const u8, len: usize, mode: u32, outBuf: *u8, outCap: usize, outLen: *usize) -> i32;

// ============================================================================
// GeneralCategory (Unicode 15.1, matching utf8proc_category_t values 0..29)
// ============================================================================

public enum GeneralCategory {
    case Unassigned = 0, UppercaseLetter = 1, LowercaseLetter = 2, TitlecaseLetter = 3, ModifierLetter = 4, OtherLetter = 5;
    case NonspacingMark = 6, SpacingMark = 7, EnclosingMark = 8;
    case DecimalNumber = 9, LetterNumber = 10, OtherNumber = 11;
    case ConnectorPunctuation = 12, DashPunctuation = 13, OpenPunctuation = 14, ClosePunctuation = 15, InitialPunctuation = 16, FinalPunctuation = 17, OtherPunctuation = 18;
    case MathSymbol = 19, CurrencySymbol = 20, ModifierSymbol = 21, OtherSymbol = 22;
    case SpaceSeparator = 23, LineSeparator = 24, ParagraphSeparator = 25;
    case Control = 26, Format = 27, Surrogate = 28, PrivateUse = 29;
}

private func generalCategoryFromCode(code: u32) -> GeneralCategory {
    switch (code) {
        case 1: { return GeneralCategory.UppercaseLetter; }
        case 2: { return GeneralCategory.LowercaseLetter; }
        case 3: { return GeneralCategory.TitlecaseLetter; }
        case 4: { return GeneralCategory.ModifierLetter; }
        case 5: { return GeneralCategory.OtherLetter; }
        case 6: { return GeneralCategory.NonspacingMark; }
        case 7: { return GeneralCategory.SpacingMark; }
        case 8: { return GeneralCategory.EnclosingMark; }
        case 9: { return GeneralCategory.DecimalNumber; }
        case 10: { return GeneralCategory.LetterNumber; }
        case 11: { return GeneralCategory.OtherNumber; }
        case 12: { return GeneralCategory.ConnectorPunctuation; }
        case 13: { return GeneralCategory.DashPunctuation; }
        case 14: { return GeneralCategory.OpenPunctuation; }
        case 15: { return GeneralCategory.ClosePunctuation; }
        case 16: { return GeneralCategory.InitialPunctuation; }
        case 17: { return GeneralCategory.FinalPunctuation; }
        case 18: { return GeneralCategory.OtherPunctuation; }
        case 19: { return GeneralCategory.MathSymbol; }
        case 20: { return GeneralCategory.CurrencySymbol; }
        case 21: { return GeneralCategory.ModifierSymbol; }
        case 22: { return GeneralCategory.OtherSymbol; }
        case 23: { return GeneralCategory.SpaceSeparator; }
        case 24: { return GeneralCategory.LineSeparator; }
        case 25: { return GeneralCategory.ParagraphSeparator; }
        case 26: { return GeneralCategory.Control; }
        case 27: { return GeneralCategory.Format; }
        case 28: { return GeneralCategory.Surrogate; }
        case 29: { return GeneralCategory.PrivateUse; }
        default: { return GeneralCategory.Unassigned; }
    }
}

// ============================================================================
// Codec error types
// ============================================================================

public struct Utf16Error : Error, Display, Debug {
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

    public func formatTo(&const self, out: &TextSink) -> void {
        out.writeStr(self.message());
    }

    public func debugTo(&const self, out: &TextSink) -> void {
        out.writeStr("Utf16Error(index=");
        out.writeStr(self.index.toString());
        out.writeStr(")");
    }

    public func __eq__(&const self, other: &const Self) -> bool {
        return self.index == other.index;
    }
}

public struct Utf32Error : Error, Display, Debug {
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

    public func formatTo(&const self, out: &TextSink) -> void {
        out.writeStr(self.message());
    }

    public func debugTo(&const self, out: &TextSink) -> void {
        out.writeStr("Utf32Error(index=");
        out.writeStr(self.index.toString());
        out.writeStr(")");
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
// UTF-16 & UTF-32 codecs (native + LE/BE byte encoders/decoders + lossy)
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
        const u = units[i];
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

public func decodeUtf16Lossy(units: slice[u16]) -> string {
    var buf = List[u8].withCapacity(units.len());
    var i: usize = 0;
    const n = units.len();
    while (i < n) {
        const u = units[i];
        if (isHighSurrogate(u)) {
            if (i + 1 < n && isLowSurrogate(units.getUnchecked(i + 1))) {
                const lo = units.getUnchecked(i + 1);
                const cp = 0x10000 + ((cast[u32](u - 0xD800) << 10) | cast[u32](lo - 0xDC00));
                appendScalarUtf8(buf, char.fromU32(cp).value());
                i += 2;
            } else {
                appendScalarUtf8(buf, REPLACEMENT_CHAR);
                i += 1;
            }
        } elif (isLowSurrogate(u)) {
            appendScalarUtf8(buf, REPLACEMENT_CHAR);
            i += 1;
        } else {
            appendScalarUtf8(buf, char.fromU32(cast[u32](u)).value());
            i += 1;
        }
    }
    return fromUtf8Unchecked(buf.asSlice());
}

public func encodeUtf16Le(s: &const string) -> List[u8] {
    const units = encodeUtf16(s);
    var out = List[u8].withCapacity(units.len() * 2);
    for (var i: usize = 0; i < units.len(); i += 1) {
        const u = units[i];
        out.push(cast[u8](u & 0xFF));
        out.push(cast[u8]((u >> 8) & 0xFF));
    }
    return out;
}

public func encodeUtf16Be(s: &const string) -> List[u8] {
    const units = encodeUtf16(s);
    var out = List[u8].withCapacity(units.len() * 2);
    for (var i: usize = 0; i < units.len(); i += 1) {
        const u = units[i];
        out.push(cast[u8]((u >> 8) & 0xFF));
        out.push(cast[u8](u & 0xFF));
    }
    return out;
}

public func decodeUtf16Le(bytes: slice[u8]) -> Result[string, Utf16Error] {
    const n = bytes.len();
    if ((n & 1) != 0) {
        return Result[string, Utf16Error].err(Utf16Error(n / 2));
    }
    var units = List[u16].withCapacity(n / 2);
    var i: usize = 0;
    while (i < n) {
        units.push(cast[u16](bytes.getUnchecked(i)) | (cast[u16](bytes.getUnchecked(i + 1)) << 8));
        i += 2;
    }
    return decodeUtf16(units.asSlice());
}

public func decodeUtf16Be(bytes: slice[u8]) -> Result[string, Utf16Error] {
    const n = bytes.len();
    if ((n & 1) != 0) {
        return Result[string, Utf16Error].err(Utf16Error(n / 2));
    }
    var units = List[u16].withCapacity(n / 2);
    var i: usize = 0;
    while (i < n) {
        units.push((cast[u16](bytes.getUnchecked(i)) << 8) | cast[u16](bytes.getUnchecked(i + 1)));
        i += 2;
    }
    return decodeUtf16(units.asSlice());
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

public func encodeUtf32Le(s: &const string) -> List[u8] {
    const cps = encodeUtf32(s);
    var out = List[u8].withCapacity(cps.len() * 4);
    for (var i: usize = 0; i < cps.len(); i += 1) {
        const cp = cps[i];
        out.push(cast[u8](cp & 0xFF));
        out.push(cast[u8]((cp >> 8) & 0xFF));
        out.push(cast[u8]((cp >> 16) & 0xFF));
        out.push(cast[u8]((cp >> 24) & 0xFF));
    }
    return out;
}

public func encodeUtf32Be(s: &const string) -> List[u8] {
    const cps = encodeUtf32(s);
    var out = List[u8].withCapacity(cps.len() * 4);
    for (var i: usize = 0; i < cps.len(); i += 1) {
        const cp = cps[i];
        out.push(cast[u8]((cp >> 24) & 0xFF));
        out.push(cast[u8]((cp >> 16) & 0xFF));
        out.push(cast[u8]((cp >> 8) & 0xFF));
        out.push(cast[u8](cp & 0xFF));
    }
    return out;
}

public func decodeUtf32Le(bytes: slice[u8]) -> Result[string, Utf32Error] {
    const n = bytes.len();
    if ((n & 3) != 0) {
        return Result[string, Utf32Error].err(Utf32Error(n / 4));
    }
    var cps = List[u32].withCapacity(n / 4);
    var i: usize = 0;
    while (i < n) {
        const cp = cast[u32](bytes.getUnchecked(i)) | (cast[u32](bytes.getUnchecked(i + 1)) << 8) | (cast[u32](bytes.getUnchecked(i + 2)) << 16) | (cast[u32](bytes.getUnchecked(i + 3)) << 24);
        cps.push(cp);
        i += 4;
    }
    return decodeUtf32(cps.asSlice());
}

public func decodeUtf32Be(bytes: slice[u8]) -> Result[string, Utf32Error] {
    const n = bytes.len();
    if ((n & 3) != 0) {
        return Result[string, Utf32Error].err(Utf32Error(n / 4));
    }
    var cps = List[u32].withCapacity(n / 4);
    var i: usize = 0;
    while (i < n) {
        const cp = (cast[u32](bytes.getUnchecked(i)) << 24) | (cast[u32](bytes.getUnchecked(i + 1)) << 16) | (cast[u32](bytes.getUnchecked(i + 2)) << 8) | cast[u32](bytes.getUnchecked(i + 3));
        cps.push(cp);
        i += 4;
    }
    return decodeUtf32(cps.asSlice());
}

// ============================================================================
// Unicode 15.1 scalar properties, display width, and case mapping (utf8proc 2.9.0)
// ============================================================================

public func generalCategory(ch: char) -> GeneralCategory {
    const cp = cast[u32](ch);
    if (isComptime()) {
        if (cp >= 0x41 && cp <= 0x5A) { return GeneralCategory.UppercaseLetter; }
        if (cp >= 0x61 && cp <= 0x7A) { return GeneralCategory.LowercaseLetter; }
        if (cp >= 0x30 && cp <= 0x39) { return GeneralCategory.DecimalNumber; }
        if (cp == 0x20) { return GeneralCategory.SpaceSeparator; }
        if (cp <= 0x1F || (cp >= 0x7F && cp <= 0x9F)) { return GeneralCategory.Control; }
        return GeneralCategory.OtherSymbol;
    }
    return generalCategoryFromCode(rtUnicodeCategory(cp));
}

public func charWidth(ch: char) -> i32 {
    const cp = cast[u32](ch);
    if (cp < 0x80) {
        if (cp < 0x20 || cp == 0x7F) { return 0; }
        return 1;
    }
    if (isComptime()) {
        return 1;
    }
    return rtUnicodeCharWidth(cp);
}

public func strWidth(s: &const string) -> usize {
    var total: usize = 0;
    for (ch in s.chars()) {
        const w = charWidth(ch);
        if (w > 0) {
            total += cast[usize](w);
        }
    }
    return total;
}

public func isWhitespace(ch: char) -> bool {
    const cp = cast[u32](ch);
    if (cp < 0x80) {
        return cp == 0x20 || (cp >= 0x09 && cp <= 0x0D);
    }
    if (cp == 0x85 || cp == 0xA0 || cp == 0x1680 || cp == 0x2028 || cp == 0x2029 || cp == 0x202F || cp == 0x205F || cp == 0x3000) {
        return true;
    }
    if (cp >= 0x2000 && cp <= 0x200A) {
        return true;
    }
    if (isComptime()) {
        return false;
    }
    const cat = rtUnicodeCategory(cp);
    return cat == 23 || cat == 24 || cat == 25; // Zs, Zl, Zp
}

public func isControl(ch: char) -> bool {
    const cp = cast[u32](ch);
    return cp <= 0x1F || (cp >= 0x7F && cp <= 0x9F);
}

public func isDecimalDigit(ch: char) -> bool {
    const cp = cast[u32](ch);
    if (cp < 0x80) {
        return cp >= 0x30 && cp <= 0x39;
    }
    if (isComptime()) {
        return false;
    }
    return rtUnicodeCategory(cp) == 9; // Nd (Decimal_Number across all Unicode scripts)
}

public func isUppercase(ch: char) -> bool {
    const cp = cast[u32](ch);
    if (cp < 0x80) {
        return cp >= 0x41 && cp <= 0x5A;
    }
    if (isComptime()) {
        return (cp >= 0xC0 && cp <= 0xD6) || (cp >= 0xD8 && cp <= 0xDE);
    }
    return rtUnicodeIsUpper(cp);
}

public func isLowercase(ch: char) -> bool {
    const cp = cast[u32](ch);
    if (cp < 0x80) {
        return cp >= 0x61 && cp <= 0x7A;
    }
    if (isComptime()) {
        return (cp >= 0xDF && cp <= 0xF6) || (cp >= 0xF8 && cp <= 0xFF);
    }
    return rtUnicodeIsLower(cp);
}

public func isAlphabetic(ch: char) -> bool {
    const cp = cast[u32](ch);
    if (cp < 0x80) {
        return (cp >= 0x41 && cp <= 0x5A) || (cp >= 0x61 && cp <= 0x7A);
    }
    if (isComptime()) {
        return isUppercase(ch) || isLowercase(ch);
    }
    const cat = rtUnicodeCategory(cp);
    // Lu, Ll, Lt, Lm, Lo, Nl
    if ((cat >= 1 && cat <= 5) || cat == 10) {
        return true;
    }
    return rtUnicodeIsUpper(cp) || rtUnicodeIsLower(cp);
}

public func isAlphanumeric(ch: char) -> bool {
    return isAlphabetic(ch) || isDecimalDigit(ch);
}

public func toLowercaseChar(ch: char) -> char {
    const cp = cast[u32](ch);
    if (cp < 0x80) {
        if (cp >= 0x41 && cp <= 0x5A) { return char.fromU32(cp + 0x20).value(); }
        return ch;
    }
    if (isComptime()) {
        if ((cp >= 0xC0 && cp <= 0xD6) || (cp >= 0xD8 && cp <= 0xDE)) { return char.fromU32(cp + 0x20).value(); }
        return ch;
    }
    const mapped = rtUnicodeToLower(cp);
    const out = char.fromU32(mapped);
    return if (out.hasValue()) out.value() else ch;
}

public func toUppercaseChar(ch: char) -> char {
    const cp = cast[u32](ch);
    if (cp < 0x80) {
        if (cp >= 0x61 && cp <= 0x7A) { return char.fromU32(cp - 0x20).value(); }
        return ch;
    }
    if (isComptime()) {
        if ((cp >= 0xE0 && cp <= 0xF6) || (cp >= 0xF8 && cp <= 0xFE)) { return char.fromU32(cp - 0x20).value(); }
        return ch;
    }
    const mapped = rtUnicodeToUpper(cp);
    const out = char.fromU32(mapped);
    return if (out.hasValue()) out.value() else ch;
}

public func toTitlecaseChar(ch: char) -> char {
    const cp = cast[u32](ch);
    if (cp < 0x80) {
        if (cp >= 0x61 && cp <= 0x7A) { return char.fromU32(cp - 0x20).value(); }
        return ch;
    }
    if (isComptime()) {
        return toUppercaseChar(ch);
    }
    const mapped = rtUnicodeToTitle(cp);
    const out = char.fromU32(mapped);
    return if (out.hasValue()) out.value() else ch;
}

private func isCaseIgnorableChar(ch: char) -> bool {
    const cp = cast[u32](ch);
    if (cp == 0x27 || cp == 0x2E || cp == 0x3A || cp == 0x00AD || cp == 0x2019 || cp == 0x200C || cp == 0x200D) {
        return true;
    }
    if (!isComptime()) {
        const cat = rtUnicodeCategory(cp);
        // Mn, Me, Cf, Lm, Sk are Case_Ignorable per Unicode D136.
        if (cat == 6 || cat == 8 || cat == 27 || cat == 4 || cat == 21) {
            return true;
        }
    } elif (cp >= 0x0300 && cp <= 0x036F) {
        return true;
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
            buf.push(105);
            buf.push(0xCC);
            buf.push(0x87);
        } elif (cp == 0x03A3) {
            // Unicode SpecialCasing Final_Sigma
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
        const cp = cast[u32](ch);
        if (cp == 0x00DF) {
            // Unicode SpecialCasing: ß -> SS
            buf.push(cast[u8]('S'));
            buf.push(cast[u8]('S'));
        } elif (cp == 0xFB00) {
            buf.extendFromSlice("FF".bytes());
        } elif (cp == 0xFB01) {
            buf.extendFromSlice("FI".bytes());
        } elif (cp == 0xFB02) {
            buf.extendFromSlice("FL".bytes());
        } elif (cp == 0xFB03) {
            buf.extendFromSlice("FFI".bytes());
        } elif (cp == 0xFB04) {
            buf.extendFromSlice("FFL".bytes());
        } elif (cp == 0xFB05 || cp == 0xFB06) {
            buf.extendFromSlice("ST".bytes());
        } else {
            appendScalarUtf8(buf, toUppercaseChar(ch));
        }
    }
    return fromUtf8Unchecked(buf.asSlice());
}

// ============================================================================
// Unicode Normalization (NFC, NFD, NFKC, NFKD), Case Folding, and Graphemes
// ============================================================================

private func normalizeWithMode(s: &const string, mode: u32) -> string {
    const bytes = s.bytes();
    const n = bytes.len();
    if (n == 0) {
        return "";
    }
    if (mode != 4 && isPureAscii(bytes)) {
        return s;
    }
    if (isComptime()) {
        return if (mode == 4) toLowercase(s) else s;
    }
    var stackBuf: array[u8, 256] = [0; 256];
    const stackMut: mut_slice[u8] = stackBuf;
    var outLen: usize = 0;
    const fastStatus = rtUnicodeNormalize(bytes.asPtr(), n, mode, stackMut.asMutPtr(), 256, addrOf(outLen));
    if (fastStatus == 1) {
        const view: slice[u8] = stackBuf;
        return fromUtf8Unchecked(view[0..outLen]);
    }
    if (fastStatus == -1 && outLen > 256) {
        const cap = outLen;
        const dynBuf = allocBuffer[u8](cap);
        var outLen2: usize = 0;
        const status = rtUnicodeNormalize(bytes.asPtr(), n, mode, dynBuf.asMutPtr(), cap, addrOf(outLen2));
        if (status == 1) {
            const view: slice[u8] = dynBuf;
            const out = fromUtf8Unchecked(view[0..outLen2]);
            freeBuffer[u8](dynBuf);
            return out;
        }
        freeBuffer[u8](dynBuf);
    }
    return s;
}

public func normalizeNfc(s: &const string) -> string { return normalizeWithMode(s, 0); }
public func normalizeNfd(s: &const string) -> string { return normalizeWithMode(s, 1); }
public func normalizeNfkc(s: &const string) -> string { return normalizeWithMode(s, 2); }
public func normalizeNfkd(s: &const string) -> string { return normalizeWithMode(s, 3); }

public func isNfc(s: &const string) -> bool {
    const bytes = s.bytes();
    if (isPureAscii(bytes)) {
        return true;
    }
    return normalizeNfc(s) == s;
}

// Canonical Unicode case folding (suitable for locale-independent case-insensitive matching).
public func caseFold(s: &const string) -> string {
    const bytes = s.bytes();
    if (isPureAscii(bytes)) {
        return s.toAsciiLower();
    }
    return normalizeWithMode(s, 4);
}

public func eqIgnoreCase(a: &const string, b: &const string) -> bool {
    return caseFold(a) == caseFold(b);
}

// UAX #29 Extended Grapheme Cluster segmentation.
public func graphemes(s: &const string) -> List[string] {
    var out = List[string]();
    const bytes = s.bytes();
    const n = bytes.len();
    if (n == 0) {
        return out;
    }
    if (isComptime()) {
        for (ch in s.chars()) {
            out.push(ch.toString());
        }
        return out;
    }
    var clusterStart: usize = 0;
    var pos: usize = 0;
    var hasPrev = false;
    var prevCp: u32 = 0;
    var state: i32 = 0;
    while (pos < n) {
        const dec = decodeUtf8Scalar(bytes, pos);
        if (!dec.hasValue()) {
            pos += 1;
            continue;
        }
        const (cp, step) = dec.value();
        if (hasPrev) {
            if (rtUnicodeGraphemeBreak(prevCp, cp, addrOf(state))) {
                out.push(fromUtf8Unchecked(bytes[clusterStart..pos]));
                clusterStart = pos;
            }
        } else {
            hasPrev = true;
        }
        prevCp = cp;
        pos += step;
    }
    if (clusterStart < n) {
        out.push(fromUtf8Unchecked(bytes[clusterStart..n]));
    }
    return out;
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
