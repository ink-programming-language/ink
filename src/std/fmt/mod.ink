// std.fmt — StringBuilder, Formatter, variadic format/formatTo, string splitting/joining/replacing, and strconv re-exports.

from std.core import Debug, Display, Error, Result, TextSink, compareBytes, copyNonOverlapping, fromUtf8Lossy, fromUtf8Unchecked, trapCapacityOverflow, writeBytes as coreWriteBytes;
from std.core.util import StringMaxLen, decodeUtf8Scalar, encodeUtf8Scalar, formatSignedDecimalBytes, formatSignedRadixBytes, formatUnsignedDecimalBytes, formatUnsignedRadixBytes, hexDigit;
from std.collections import List;
from std.unicode import isWhitespace as isUnicodeWhitespace;
from .strconv import ParseBoolError as _ParseBoolError, ParseFloatError as _ParseFloatError, ParseFloatErrorKind as _ParseFloatErrorKind, ParseIntError as _ParseIntError, ParseIntErrorKind as _ParseIntErrorKind, formatBinary as _formatBinary, formatHex as _formatHex, formatHexUpper as _formatHexUpper, formatIntRadix as _formatIntRadix, formatOctal as _formatOctal, formatUIntRadix as _formatUIntRadix, parseBool as _parseBool, parseF32 as _parseF32, parseF32Bytes as _parseF32Bytes, parseF64 as _parseF64, parseF64Bytes as _parseF64Bytes, parseI16 as _parseI16, parseI32 as _parseI32, parseI64 as _parseI64, parseI64Bytes as _parseI64Bytes, parseI8 as _parseI8, parseInt as _parseInt, parseIsize as _parseIsize, parseU16 as _parseU16, parseU32 as _parseU32, parseU64 as _parseU64, parseU64Bytes as _parseU64Bytes, parseU8 as _parseU8, parseUsize as _parseUsize;

// Re-export std.fmt.strconv public surface directly from std.fmt.
public using ParseIntErrorKind = _ParseIntErrorKind;
public using ParseIntError = _ParseIntError;
public using ParseFloatErrorKind = _ParseFloatErrorKind;
public using ParseFloatError = _ParseFloatError;
public using ParseBoolError = _ParseBoolError;

public func parseU64Bytes(bytes: slice[u8], radix: u32 = 10) -> Result[u64, ParseIntError] { return _parseU64Bytes(bytes, radix); }
public func parseU64(s: &const string, radix: u32 = 10) -> Result[u64, ParseIntError] { return _parseU64(s, radix); }
public func parseI64Bytes(bytes: slice[u8], radix: u32 = 10) -> Result[i64, ParseIntError] { return _parseI64Bytes(bytes, radix); }
public func parseI64(s: &const string, radix: u32 = 10) -> Result[i64, ParseIntError] { return _parseI64(s, radix); }

template[T: type] where (typeInfo(T).kind == TypeKind.Int || typeInfo(T).kind == TypeKind.UInt)
public func parseInt(s: &const string, radix: u32 = 10) -> Result[T, ParseIntError] { return _parseInt[T](s, radix); }

public func parseI8(s: &const string, radix: u32 = 10) -> Result[i8, ParseIntError] { return _parseI8(s, radix); }
public func parseI16(s: &const string, radix: u32 = 10) -> Result[i16, ParseIntError] { return _parseI16(s, radix); }
public func parseI32(s: &const string, radix: u32 = 10) -> Result[i32, ParseIntError] { return _parseI32(s, radix); }
public func parseIsize(s: &const string, radix: u32 = 10) -> Result[isize, ParseIntError] { return _parseIsize(s, radix); }
public func parseU8(s: &const string, radix: u32 = 10) -> Result[u8, ParseIntError] { return _parseU8(s, radix); }
public func parseU16(s: &const string, radix: u32 = 10) -> Result[u16, ParseIntError] { return _parseU16(s, radix); }
public func parseU32(s: &const string, radix: u32 = 10) -> Result[u32, ParseIntError] { return _parseU32(s, radix); }
public func parseUsize(s: &const string, radix: u32 = 10) -> Result[usize, ParseIntError] { return _parseUsize(s, radix); }
public func parseF64Bytes(bytes: slice[u8]) -> Result[f64, ParseFloatError] { return _parseF64Bytes(bytes); }
public func parseF64(s: &const string) -> Result[f64, ParseFloatError] { return _parseF64(s); }
public func parseF32Bytes(bytes: slice[u8]) -> Result[f32, ParseFloatError] { return _parseF32Bytes(bytes); }
public func parseF32(s: &const string) -> Result[f32, ParseFloatError] { return _parseF32(s); }
public func parseBool(s: &const string) -> Result[bool, ParseBoolError] { return _parseBool(s); }
public func formatUIntRadix(value: u64, radix: u32, uppercase: bool = false) -> string { return _formatUIntRadix(value, radix, uppercase); }
public func formatIntRadix(value: i64, radix: u32, uppercase: bool = false) -> string { return _formatIntRadix(value, radix, uppercase); }
public func formatHex(value: u64) -> string { return _formatHex(value); }
public func formatHexUpper(value: u64) -> string { return _formatHexUpper(value); }
public func formatBinary(value: u64) -> string { return _formatBinary(value); }
public func formatOctal(value: u64) -> string { return _formatOctal(value); }

#[abi("C"), linkImport("__ink_f64_to_fixed_buf")]
private func rtF64ToFixedBuf(val: f64, precision: usize, outBuf: *u8, outCap: usize) -> usize;

private func rtF64ToFixedString(val: f64, precision: usize) -> string {
    var stackBuf: array[u8, 128] = [0; 128];
    const stackMut: mut_slice[u8] = stackBuf;
    const needed = rtF64ToFixedBuf(val, precision, stackMut.asMutPtr(), 128);
    if (needed <= 128) {
        const view: slice[u8] = stackBuf;
        return fromUtf8Unchecked(view[0..needed]);
    }
    const dynBuf = allocBuffer[u8](needed);
    const written = rtF64ToFixedBuf(val, precision, dynBuf.asMutPtr(), needed);
    const view: slice[u8] = dynBuf;
    const out = fromUtf8Unchecked(view[0..written]);
    freeBuffer[u8](dynBuf);
    return out;
}

// ============================================================================
// StringBuilder — Mutable amortised-O(1) UTF-8 string builder implementing TextSink
// ============================================================================

private comptime const SbInlineCap: usize = 64;

#[noncopyable]
public struct StringBuilder : TextSink {
    private var inlineBuf: array[u8, 64];
    private var buf: mut_slice[u8];
    private var count: usize;
    private var validUtf8: bool;

    public func __construct__(&self) -> void {
        self.inlineBuf = [0; 64];
        self.buf = mut_slice[u8].fromRawParts(nullptr, 0);
        self.count = 0;
        self.validUtf8 = true;
    }

    public static func withCapacity(capacity: usize) -> Self {
        var sb = Self();
        if (capacity > SbInlineCap) {
            if (capacity > StringMaxLen) {
                trapCapacityOverflow();
            }
            sb.buf = allocBuffer[u8](capacity);
        }
        return sb;
    }

    private func dataPtr(&const self) -> *const u8 {
        if (self.buf.len() > 0) {
            return self.buf.asPtr();
        }
        const view: slice[u8] = self.inlineBuf;
        return view.asPtr();
    }

    private func dataMutPtr(&self) -> *u8 {
        if (self.buf.len() > 0) {
            return self.buf.asMutPtr();
        }
        const view: mut_slice[u8] = self.inlineBuf;
        return view.asMutPtr();
    }

    private func appendTrustedBytes(&self, bytes: slice[u8]) -> void {
        const n = bytes.len();
        if (n == 0) {
            return;
        }
        self.reserve(n);
        copyNonOverlapping[u8](self.dataMutPtr().add(cast[isize](self.count)), bytes.asPtr(), n);
        self.count += n;
    }

    public func len(&const self) -> usize {
        return self.count;
    }

    public func isEmpty(&const self) -> bool {
        return self.count == 0;
    }

    public func capacity(&const self) -> usize {
        return if (self.buf.len() > 0) self.buf.len() else SbInlineCap;
    }

    public func reserve(&self, additional: usize) -> void {
        const neededOpt = self.count.checkedAdd(additional);
        if (!neededOpt.hasValue() || neededOpt.value() > StringMaxLen) {
            trapCapacityOverflow();
        }
        const needed = neededOpt.value();
        const curCap = self.capacity();
        if (needed <= curCap) {
            return;
        }
        const maxHalf = StringMaxLen >> 1;
        var newCap = curCap;
        while (newCap < needed) {
            if (newCap > maxHalf) {
                newCap = needed;
                break;
            }
            newCap = newCap * 2;
        }
        const next = allocBuffer[u8](newCap);
        if (self.count > 0) {
            copyNonOverlapping[u8](next.asMutPtr(), self.dataPtr(), self.count);
        }
        if (self.buf.len() > 0) {
            freeBuffer[u8](self.buf);
        }
        self.buf = next;
    }

    public func clear(&self) -> void {
        self.count = 0;
        self.validUtf8 = true;
    }

    public func truncate(&self, newLen: usize) -> void {
        if (newLen >= self.count) {
            return;
        }
        if (newLen == 0) {
            self.count = 0;
            self.validUtf8 = true;
            return;
        }
        if (self.validUtf8) {
            // If truncating at a UTF-8 continuation byte, the prefix is no longer valid UTF-8.
            const nextByte = *self.dataPtr().add(cast[isize](newLen));
            if ((nextByte & 0xC0) == 0x80) {
                self.validUtf8 = false;
            }
        }
        self.count = newLen;
    }

    public func shrinkToFit(&self) -> void {
        if (self.buf.len() == 0) {
            return;
        }
        if (self.count <= SbInlineCap) {
            if (self.count > 0) {
                const dst: mut_slice[u8] = self.inlineBuf;
                copyNonOverlapping[u8](dst.asMutPtr(), self.buf.asPtr(), self.count);
            }
            freeBuffer[u8](self.buf);
            self.buf = mut_slice[u8].fromRawParts(nullptr, 0);
            return;
        }
        if (self.count < self.buf.len()) {
            const next = allocBuffer[u8](self.count);
            copyNonOverlapping[u8](next.asMutPtr(), self.buf.asPtr(), self.count);
            freeBuffer[u8](self.buf);
            self.buf = next;
        }
    }

    public func pop(&self) -> optional[char] {
        if (self.count == 0) {
            return optional[char]();
        }
        const bytes = self.asBytes();
        var start = self.count - 1;
        while (start > 0 && (bytes.getUnchecked(start) & 0xC0) == 0x80 && (self.count - start) < 4) {
            start -= 1;
        }
        const dec = decodeUtf8Scalar(bytes, start);
        if (dec.hasValue()) {
            const (cp, step) = dec.value();
            if (start + step == self.count) {
                self.count = start;
                return char.fromU32(cp);
            }
        }
        self.count -= 1;
        self.validUtf8 = false;
        return char.fromU32(0xFFFD);
    }

    public func pushByte(&self, b: u8) -> void {
        if (b >= 0x80) {
            self.validUtf8 = false;
        }
        self.reserve(1);
        *self.dataMutPtr().add(cast[isize](self.count)) = b;
        self.count += 1;
    }

    public func writeBytes(&self, bytes: slice[u8]) -> void {
        const n = bytes.len();
        if (n == 0) {
            return;
        }
        if (self.validUtf8) {
            for (var i: usize = 0; i < n; i += 1) {
                if (bytes.getUnchecked(i) >= 0x80) {
                    self.validUtf8 = false;
                    break;
                }
            }
        }
        self.reserve(n);
        copyNonOverlapping[u8](self.dataMutPtr().add(cast[isize](self.count)), bytes.asPtr(), n);
        self.count += n;
    }

    public func writeStr(&self, s: &const string) -> void {
        self.appendTrustedBytes(s.bytes());
    }

    public func pushStr(&self, s: &const string) -> void {
        self.appendTrustedBytes(s.bytes());
    }

    public func pushChar(&self, ch: char) -> void {
        var tmp: array[u8, 4] = [0; 4];
        const out: mut_slice[u8] = tmp;
        const len = encodeUtf8Scalar(ch, out);
        const view: slice[u8] = tmp;
        self.appendTrustedBytes(view[0..len]);
    }

    public func pushRepeat(&self, b: u8, count: usize) -> void {
        if (count == 0) {
            return;
        }
        if (b >= 0x80) {
            self.validUtf8 = false;
        }
        self.reserve(count);
        coreWriteBytes(self.dataMutPtr().add(cast[isize](self.count)), b, count);
        self.count += count;
    }

    public func pushRepeatChar(&self, ch: char, count: usize) -> void {
        if (count == 0) {
            return;
        }
        const cp = cast[u32](ch);
        if (cp < 0x80) {
            self.pushRepeat(cast[u8](cp), count);
            return;
        }
        var tmp: array[u8, 4] = [0; 4];
        const out: mut_slice[u8] = tmp;
        const len = encodeUtf8Scalar(ch, out);
        const view: slice[u8] = tmp;
        const totalOpt = len.checkedMul(count);
        if (!totalOpt.hasValue()) {
            trapCapacityOverflow();
        }
        self.reserve(totalOpt.value());
        const dst = self.dataMutPtr().add(cast[isize](self.count));
        var offset: usize = 0;
        for (var i: usize = 0; i < count; i += 1) {
            copyNonOverlapping[u8](dst.add(cast[isize](offset)), view.asPtr(), len);
            offset += len;
        }
        self.count += offset;
    }

    public func pushInt(&self, v: i64) -> void {
        var tmp: array[u8, 21] = [0; 21];
        const out: mut_slice[u8] = tmp;
        const start = formatSignedDecimalBytes(v, out);
        const view: slice[u8] = tmp;
        self.appendTrustedBytes(view[start..21]);
    }

    public func pushUInt(&self, v: u64) -> void {
        var tmp: array[u8, 21] = [0; 21];
        const out: mut_slice[u8] = tmp;
        const start = formatUnsignedDecimalBytes(v, out);
        const view: slice[u8] = tmp;
        self.appendTrustedBytes(view[start..21]);
    }

    public func pushBool(&self, v: bool) -> void {
        if (v) {
            self.writeStr("true");
        } else {
            self.writeStr("false");
        }
    }

    public func pushFloat(&self, v: f64) -> void {
        const s = v.toString();
        self.writeStr(s);
    }

    public func asBytes(&const self) -> slice[u8] {
        if (self.count == 0) {
            return slice[u8].fromRawParts(nullptr, 0);
        }
        return slice[u8].fromRawParts(self.dataPtr(), self.count);
    }

    public func toString(&const self) -> string {
        if (self.count == 0) {
            return "";
        }
        if (self.validUtf8) {
            return fromUtf8Unchecked(self.asBytes());
        }
        return fromUtf8Lossy(self.asBytes());
    }

    public func intoString(self) -> string {
        return self.toString();
    }

    public func __move_assign__(&self, other: &Self) -> void {
        if (addrOf(self) == addrOf(other)) {
            return;
        }
        if (self.buf.len() > 0) {
            freeBuffer[u8](self.buf);
        }
        self.buf = other.buf;
        self.count = other.count;
        self.validUtf8 = other.validUtf8;
        if (other.buf.len() == 0 && other.count > 0) {
            const dst: mut_slice[u8] = self.inlineBuf;
            const src: slice[u8] = other.inlineBuf;
            copyNonOverlapping[u8](dst.asMutPtr(), src.asPtr(), other.count);
        }
        other.buf = mut_slice[u8].fromRawParts(nullptr, 0);
        other.count = 0;
        other.validUtf8 = true;
    }

    public func __deinit__(&self) -> void {
        if (self.buf.len() > 0) {
            freeBuffer[u8](self.buf);
            self.buf = mut_slice[u8].fromRawParts(nullptr, 0);
        }
        self.count = 0;
        self.validUtf8 = true;
    }
}

// ============================================================================
// FormatSpec & Formatter
// ============================================================================

public enum FormatAlign {
    case Default, Left, Right, Center;
}

public struct FormatSpec {
    public var fill: char;
    public var align: FormatAlign;
    public var signPlus: bool;
    public var signSpace: bool;
    public var alternate: bool;
    public var zeroPad: bool;
    public var width: usize;
    public var hasPrecision: bool;
    public var precision: usize;
    public var kind: u8; // 0=default, '?'=debug, 'x', 'X', 'b', 'o', 'f', 'e', 'E', 'p'

    public func __construct__(&self) -> void {
        self.fill = ' ';
        self.align = FormatAlign.Default;
        self.signPlus = false;
        self.signSpace = false;
        self.alternate = false;
        self.zeroPad = false;
        self.width = 0;
        self.hasPrecision = false;
        self.precision = 0;
        self.kind = 0;
    }
}

private func isAlignChar(b: u8) -> bool {
    return b == 60 || b == 62 || b == 94; // '<', '>', '^'
}

private func parseAlign(b: u8) -> FormatAlign {
    if (b == 60) { return FormatAlign.Left; }
    if (b == 62) { return FormatAlign.Right; }
    if (b == 94) { return FormatAlign.Center; }
    return FormatAlign.Default;
}

private func saturatingParseUsizeDigits(bytes: slice[u8], pos: &usize) -> usize {
    const n = bytes.len();
    var acc: usize = 0;
    while (pos < n && bytes[pos] >= 48 && bytes[pos] <= 57) {
        const d = cast[usize](bytes[pos] - 48);
        const mulOpt = acc.checkedMul(10);
        if (mulOpt.hasValue()) {
            acc = mulOpt.value().saturatingAdd(d);
        } else {
            acc = usize.MAX;
        }
        pos += 1;
    }
    return acc;
}

public func parseFormatSpec(specBytes: slice[u8]) -> FormatSpec {
    var spec = FormatSpec();
    const n = specBytes.len();
    var pos: usize = 0;
    if (pos < n) {
        const firstDec = decodeUtf8Scalar(specBytes, pos);
        if (firstDec.hasValue()) {
            const (cp, step) = firstDec.value();
            if (pos + step < n && isAlignChar(specBytes[pos + step])) {
                spec.fill = char.fromU32(cp).value();
                spec.align = parseAlign(specBytes[pos + step]);
                pos += step + 1;
            } elif (isAlignChar(specBytes[pos])) {
                spec.align = parseAlign(specBytes[pos]);
                pos += 1;
            }
        }
    }
    if (pos < n && specBytes[pos] == 43) { // '+'
        spec.signPlus = true;
        pos += 1;
    } elif (pos < n && specBytes[pos] == 45) { // '-' (explicit default negative-only sign)
        pos += 1;
    } elif (pos < n && specBytes[pos] == 32) { // ' ' (leading space for non-negative numbers)
        spec.signSpace = true;
        pos += 1;
    }
    if (pos < n && specBytes[pos] == 35) { // '#'
        spec.alternate = true;
        pos += 1;
    }
    if (pos < n && specBytes[pos] == 48) { // '0'
        spec.zeroPad = true;
        pos += 1;
    }
    if (pos < n && specBytes[pos] >= 48 && specBytes[pos] <= 57) {
        spec.width = saturatingParseUsizeDigits(specBytes, pos);
    }
    if (pos < n && specBytes[pos] == 46) { // '.'
        spec.hasPrecision = true;
        pos += 1;
        spec.precision = saturatingParseUsizeDigits(specBytes, pos);
    }
    if (pos < n) {
        spec.kind = specBytes[pos];
    }
    return spec;
}

private func writeRepeatedAscii(sink: &TextSink, b: u8, count: usize) -> void {
    var chunk: array[u8, 32] = [b; 32];
    const view: slice[u8] = chunk;
    var rem = count;
    while (rem >= 32) {
        sink.writeBytes(view);
        rem -= 32;
    }
    if (rem > 0) {
        sink.writeBytes(view[0..rem]);
    }
}

private func writeRepeatedChar(sink: &TextSink, ch: char, count: usize) -> void {
    const cp = cast[u32](ch);
    if (cp < 0x80) {
        writeRepeatedAscii(sink, cast[u8](cp), count);
        return;
    }
    var fillBuf: array[u8, 4] = [0; 4];
    const fillMut: mut_slice[u8] = fillBuf;
    const fillLen = encodeUtf8Scalar(ch, fillMut);
    const fillView: slice[u8] = fillBuf;
    const fillStr = fromUtf8Unchecked(fillView[0..fillLen]);
    for (var i: usize = 0; i < count; i += 1) {
        sink.writeStr(fillStr);
    }
}

private func writePadded(sink: &TextSink, text: &const string, spec: &const FormatSpec, defaultRight: bool) -> void {
    if (spec.width == 0) {
        sink.writeStr(text);
        return;
    }
    const len = text.charCount();
    if (spec.width <= len) {
        sink.writeStr(text);
        return;
    }
    const pad = spec.width - len;
    var align = spec.align;
    if (align == FormatAlign.Default) {
        align = if (defaultRight) FormatAlign.Right else FormatAlign.Left;
    }
    if (align == FormatAlign.Left) {
        sink.writeStr(text);
        writeRepeatedChar(sink, spec.fill, pad);
    } elif (align == FormatAlign.Center) {
        const left = pad / 2;
        const right = pad - left;
        writeRepeatedChar(sink, spec.fill, left);
        sink.writeStr(text);
        writeRepeatedChar(sink, spec.fill, right);
    } else {
        writeRepeatedChar(sink, spec.fill, pad);
        sink.writeStr(text);
    }
}

private func writePaddedAsciiBytes(sink: &TextSink, bytes: slice[u8], spec: &const FormatSpec, defaultRight: bool) -> void {
    if (spec.width <= bytes.len()) {
        sink.writeBytes(bytes);
        return;
    }
    const pad = spec.width - bytes.len();
    var align = spec.align;
    if (align == FormatAlign.Default) {
        align = if (defaultRight) FormatAlign.Right else FormatAlign.Left;
    }
    if (align == FormatAlign.Left) {
        sink.writeBytes(bytes);
        writeRepeatedChar(sink, spec.fill, pad);
    } elif (align == FormatAlign.Center) {
        const left = pad / 2;
        const right = pad - left;
        writeRepeatedChar(sink, spec.fill, left);
        sink.writeBytes(bytes);
        writeRepeatedChar(sink, spec.fill, right);
    } else {
        writeRepeatedChar(sink, spec.fill, pad);
        sink.writeBytes(bytes);
    }
}

private func writeSignAwareZeroPadded(sink: &TextSink, rendered: &const string, width: usize) -> void {
    const rb = rendered.bytes();
    const pad = width - rb.len();
    if (rb.len() > 0 && (rb.getUnchecked(0) == 45 || rb.getUnchecked(0) == 43 || rb.getUnchecked(0) == 32)) {
        sink.writeBytes(rb[0..1]);
        writeRepeatedAscii(sink, 48, pad);
        sink.writeBytes(rb[1..rb.len()]);
    } else {
        writeRepeatedAscii(sink, 48, pad);
        sink.writeBytes(rb);
    }
}

private func formatUnsignedWithSpec(sink: &TextSink, value: u64, spec: &const FormatSpec) -> void {
    var radix: u32 = 10;
    var upper = false;
    var prefix: string = "";
    if (spec.kind == 120) { // 'x'
        radix = 16;
        if (spec.alternate) { prefix = "0x"; }
    } elif (spec.kind == 88) { // 'X'
        radix = 16;
        upper = true;
        if (spec.alternate) { prefix = "0X"; }
    } elif (spec.kind == 98) { // 'b'
        radix = 2;
        if (spec.alternate) { prefix = "0b"; }
    } elif (spec.kind == 111) { // 'o'
        radix = 8;
        if (spec.alternate) { prefix = "0o"; }
    }
    var tmp: array[u8, 68] = [0; 68];
    const out: mut_slice[u8] = tmp;
    const start = formatUnsignedRadixBytes(value, radix, upper, out[3..68]) + 3;
    const digitsLen = 68 - start;
    const hasSign = spec.signPlus || spec.signSpace;
    const signLen: usize = if (hasSign) 1 else 0;
    const prefLen = prefix.len();
    const bodyLen = signLen + prefLen + digitsLen;
    if (spec.zeroPad && spec.align == FormatAlign.Default && spec.width > bodyLen) {
        if (spec.signPlus) { sink.writeStr("+"); }
        elif (spec.signSpace) { sink.writeStr(" "); }
        if (prefLen > 0) { sink.writeStr(prefix); }
        writeRepeatedAscii(sink, 48, spec.width - bodyLen);
        const view: slice[u8] = tmp;
        sink.writeBytes(view[start..68]);
        return;
    }
    var begin = start;
    if (prefLen > 0) {
        begin -= prefLen;
        const pb = prefix.bytes();
        for (var i: usize = 0; i < prefLen; i += 1) {
            out.getUnchecked(begin + i) = pb.getUnchecked(i);
        }
    }
    if (spec.signPlus) {
        begin -= 1;
        out.getUnchecked(begin) = 43; // '+'
    } elif (spec.signSpace) {
        begin -= 1;
        out.getUnchecked(begin) = 32; // ' '
    }
    const view: slice[u8] = tmp;
    writePaddedAsciiBytes(sink, view[begin..68], spec, true);
}

private func formatSignedWithSpec(sink: &TextSink, value: i64, bitWidth: u32, spec: &const FormatSpec) -> void {
    if (spec.kind == 120 || spec.kind == 88 || spec.kind == 98 || spec.kind == 111) {
        // Two's-complement radix formatting never emits '+' or ' ' signs (e.g. {:+x} on -1_i8 -> "ff").
        var radixSpec = spec;
        radixSpec.signPlus = false;
        radixSpec.signSpace = false;
        const mask: u64 = (~cast[u64](0)) >> (64 - bitWidth);
        formatUnsignedWithSpec(sink, cast[u64](value) & mask, radixSpec);
        return;
    }
    var tmp: array[u8, 67] = [0; 67];
    const out: mut_slice[u8] = tmp;
    var start = formatSignedRadixBytes(value, 10, false, out[1..67]) + 1;
    if (value >= 0) {
        if (spec.signPlus) {
            start -= 1;
            out.getUnchecked(start) = 43; // '+'
        } elif (spec.signSpace) {
            start -= 1;
            out.getUnchecked(start) = 32; // ' '
        }
    }
    const view: slice[u8] = tmp;
    const rendered = view[start..67];
    if (spec.zeroPad && spec.align == FormatAlign.Default && spec.width > rendered.len()) {
        const pad = spec.width - rendered.len();
        if (rendered.len() > 0 && (rendered.getUnchecked(0) == 45 || rendered.getUnchecked(0) == 43 || rendered.getUnchecked(0) == 32)) {
            sink.writeBytes(rendered[0..1]);
            writeRepeatedAscii(sink, 48, pad);
            sink.writeBytes(rendered[1..rendered.len()]);
        } else {
            writeRepeatedAscii(sink, 48, pad);
            sink.writeBytes(rendered);
        }
        return;
    }
    writePaddedAsciiBytes(sink, rendered, spec, true);
}

private func formatF64Scientific(val: f64, precision: usize, upper: bool) -> string {
    if (val.isNan()) {
        return "NaN";
    }
    const neg = val.isSignNegative();
    if (!val.isFinite()) {
        return if (neg) "-inf" else "inf";
    }
    const expChar: u8 = if (upper) 69 else 101; // 'E' or 'e'
    if (val == 0.0) {
        var sb = StringBuilder.withCapacity(precision + 8);
        if (neg) { sb.pushByte(45); }
        sb.pushByte(48);
        if (precision > 0) {
            sb.pushByte(46);
            sb.pushRepeat(48, precision);
        }
        sb.pushByte(expChar);
        sb.pushByte(48);
        return sb.toString();
    }
    var m: f64 = if (neg) -val else val;
    var exp: i32 = 0;
    if (m >= 10.0) {
        if (m >= 1e256) { m /= 1e256; exp += 256; }
        if (m >= 1e128) { m /= 1e128; exp += 128; }
        if (m >= 1e64) { m /= 1e64; exp += 64; }
        if (m >= 1e32) { m /= 1e32; exp += 32; }
        if (m >= 1e16) { m /= 1e16; exp += 16; }
        if (m >= 1e8) { m /= 1e8; exp += 8; }
        if (m >= 1e4) { m /= 1e4; exp += 4; }
        if (m >= 1e2) { m /= 1e2; exp += 2; }
        if (m >= 1e1) { m /= 1e1; exp += 1; }
    } elif (m < 1.0) {
        if (m < 1e-255) { m *= 1e256; exp -= 256; }
        if (m < 1e-127) { m *= 1e128; exp -= 128; }
        if (m < 1e-63) { m *= 1e64; exp -= 64; }
        if (m < 1e-31) { m *= 1e32; exp -= 32; }
        if (m < 1e-15) { m *= 1e16; exp -= 16; }
        if (m < 1e-7) { m *= 1e8; exp -= 8; }
        if (m < 1e-3) { m *= 1e4; exp -= 4; }
        if (m < 1e-1) { m *= 1e2; exp -= 2; }
        if (m < 1.0) { m *= 1e1; exp -= 1; }
    }
    var mantissa = rtF64ToFixedString(m, precision);
    const mb = mantissa.bytes();
    // Handle rounding carry (e.g. 9.999... rounding up to 10.000...).
    if (mb.len() >= 2 && mb.getUnchecked(0) == 49 && mb.getUnchecked(1) == 48) {
        exp += 1;
        var fix = StringBuilder.withCapacity(precision + 4);
        fix.pushByte(49);
        if (precision > 0) {
            fix.pushByte(46);
            fix.pushRepeat(48, precision);
        }
        mantissa = fix.toString();
    }
    var sb = StringBuilder.withCapacity(mantissa.len() + 8);
    if (neg) { sb.pushByte(45); }
    sb.writeStr(mantissa);
    sb.pushByte(expChar);
    sb.pushInt(cast[i64](exp));
    return sb.toString();
}

private func truncateStringByChars(s: &const string, maxChars: usize) -> string {
    const bytes = s.bytes();
    const n = bytes.len();
    var pos: usize = 0;
    var count: usize = 0;
    while (pos < n && count < maxChars) {
        const dec = decodeUtf8Scalar(bytes, pos);
        if (!dec.hasValue()) {
            pos += 1;
        } else {
            const (_, step) = dec.value();
            pos += step;
        }
        count += 1;
    }
    if (pos >= n) {
        return s;
    }
    return fromUtf8Unchecked(bytes[0..pos]);
}

private func writeEscapedByte(sink: &TextSink, b: u8, escapeQuote: u8) -> void {
    if (b == escapeQuote) {
        var seq: array[u8, 2] = [92, escapeQuote];
        const v: slice[u8] = seq;
        sink.writeBytes(v);
    } elif (b == 92) {
        sink.writeStr("\\\\");
    } elif (b == 10) {
        sink.writeStr("\\n");
    } elif (b == 13) {
        sink.writeStr("\\r");
    } elif (b == 9) {
        sink.writeStr("\\t");
    } elif (b == 0) {
        sink.writeStr("\\0");
    } elif (b < 0x20 || b == 0x7F) {
        var seq: array[u8, 4] = [92, 120, hexDigit(b >> 4, false), hexDigit(b & 0x0F, false)];
        const v: slice[u8] = seq;
        sink.writeBytes(v);
    } else {
        var one: array[u8, 1] = [b];
        const v: slice[u8] = one;
        sink.writeBytes(v);
    }
}

private func writeDebugString(sink: &TextSink, s: &const string) -> void {
    sink.writeStr("\"");
    const bytes = s.bytes();
    const n = bytes.len();
    var spanStart: usize = 0;
    for (var i: usize = 0; i < n; i += 1) {
        const b = bytes.getUnchecked(i);
        if (b == 34 || b == 92 || b < 0x20 || b == 0x7F) {
            if (i > spanStart) {
                sink.writeStr(fromUtf8Unchecked(bytes[spanStart..i]));
            }
            writeEscapedByte(sink, b, 34); // '"'
            spanStart = i + 1;
        }
    }
    if (n > spanStart) {
        sink.writeStr(fromUtf8Unchecked(bytes[spanStart..n]));
    }
    sink.writeStr("\"");
}

private func writeDebugChar(sink: &TextSink, ch: char) -> void {
    sink.writeStr("'");
    const cp = cast[u32](ch);
    if (cp <= 0x7F) {
        writeEscapedByte(sink, cast[u8](cp), 39); // '\''
    } else {
        var tmp: array[u8, 4] = [0; 4];
        const out: mut_slice[u8] = tmp;
        const n = encodeUtf8Scalar(ch, out);
        const view: slice[u8] = tmp;
        sink.writeStr(fromUtf8Unchecked(view[0..n]));
    }
    sink.writeStr("'");
}

private comptime func isFmtStorableType(T: type) -> bool {
    const info = typeInfo(T);
    return !info.isComptimeOnly && info.size.hasValue();
}

private comptime func isFmtOptionalType(T: type) -> bool {
    const info = typeInfo(T);
    if (info.kind != TypeKind.Struct) {
        return false;
    }
    const n = info.methods.len();
    for (var i: usize = 0; i < n; i += 1) {
        const m = info.methods[i];
        if (m.name == "asPtr" && m.retType.hasValue()) {
            const retInfo = typeInfo(m.retType.value());
            if (retInfo.kind == TypeKind.ConstPtr && retInfo.elemType.hasValue()) {
                const elemT = retInfo.elemType.value();
                if (isFmtStorableType(elemT) && T == optional[elemT]) {
                    return true;
                }
            }
        }
    }
    return false;
}

private comptime func isFmtResultType(T: type) -> bool {
    const info = typeInfo(T);
    if (info.kind != TypeKind.Struct) {
        return false;
    }
    var hasOk = false;
    var hasErr = false;
    var okT: type = void;
    var errT: type = void;
    const n = info.methods.len();
    for (var i: usize = 0; i < n; i += 1) {
        const m = info.methods[i];
        if (m.name == "asPtr" && m.retType.hasValue()) {
            const retInfo = typeInfo(m.retType.value());
            if (retInfo.kind == TypeKind.ConstPtr && retInfo.elemType.hasValue()) {
                okT = retInfo.elemType.value();
                hasOk = true;
            }
        } elif (m.name == "asErrPtr" && m.retType.hasValue()) {
            const retInfo = typeInfo(m.retType.value());
            if (retInfo.kind == TypeKind.ConstPtr && retInfo.elemType.hasValue()) {
                errT = retInfo.elemType.value();
                hasErr = true;
            }
        }
    }
    return hasOk && hasErr && isFmtStorableType(okT) && isFmtStorableType(errT) && T == Result[okT, errT];
}

private comptime func fmtRefIterElemType(T: type) -> optional[type] {
    const info = typeInfo(T);
    if (info.kind != TypeKind.Struct) {
        return optional[type]();
    }
    for (var i: usize = 0; i < info.methods.len(); i += 1) {
        const m = info.methods[i];
        if (m.name == "__iter_ref__" && m.isPublic && !m.isStatic && !m.isGeneric && m.params.len() == 0 && m.retType.hasValue()) {
            const iterInfo = typeInfo(m.retType.value());
            if (iterInfo.kind == TypeKind.Struct) {
                for (var j: usize = 0; j < iterInfo.methods.len(); j += 1) {
                    const nm = iterInfo.methods[j];
                    if (nm.name == "__next__" && nm.isPublic && !nm.isStatic && nm.params.len() == 0 && nm.retType.hasValue()) {
                        const retInfo = typeInfo(nm.retType.value());
                        if (retInfo.kind == TypeKind.ConstPtr && retInfo.elemType.hasValue()) {
                            return retInfo.elemType;
                        }
                    }
                }
            }
        }
    }
    return optional[type]();
}

private comptime func isFmtMapEntryType(Elem: type) -> bool {
    const info = typeInfo(Elem);
    if (info.kind != TypeKind.Struct) {
        return false;
    }
    var hasKeyField = false;
    for (var i: usize = 0; i < info.fields.len(); i += 1) {
        if (info.fields[i].name == "key" && info.fields[i].isPublic) {
            hasKeyField = true;
            break;
        }
    }
    if (!hasKeyField) {
        return false;
    }
    for (var i: usize = 0; i < info.methods.len(); i += 1) {
        const m = info.methods[i];
        if (m.name == "value" && m.isPublic && !m.isStatic && m.params.len() == 0) {
            return true;
        }
    }
    return false;
}

private comptime func isFmtSetType(T: type) -> bool {
    const info = typeInfo(T);
    if (info.kind != TypeKind.Struct) {
        return false;
    }
    for (var i: usize = 0; i < info.methods.len(); i += 1) {
        if (info.methods[i].name == "isSubsetOf" && info.methods[i].isPublic) {
            return true;
        }
    }
    return false;
}

private comptime func isFmtRefIterable(T: type) -> bool {
    return fmtRefIterElemType(T).hasValue();
}

private comptime func isFmtMapLike(T: type) -> bool {
    const elem = fmtRefIterElemType(T);
    return elem.hasValue() && isFmtMapEntryType(elem.value());
}

private func formatPrettyListPrefix(sink: &TextSink, pretty: bool, first: bool) -> void {
    if (pretty) {
        if (first) {
            sink.writeStr("\n    ");
        } else {
            sink.writeStr(",\n    ");
        }
    } elif (!first) {
        sink.writeStr(", ");
    }
}

template[T: type]
public func formatValue(sink: &TextSink, value: &const T, spec: &const FormatSpec) -> void {
    comptime const info = typeInfo(T);
    comptime const kind = info.kind;
    comptime if (kind == TypeKind.Int) ${
        formatSignedWithSpec(sink, cast[i64](value), T.BITS, spec);
    } elif (kind == TypeKind.UInt) ${
        formatUnsignedWithSpec(sink, cast[u64](value), spec);
    } elif (kind == TypeKind.Float) ${
        const fv: f64 = cast[f64](value);
        var rendered: string = "";
        if (spec.kind == 101 || spec.kind == 69) { // 'e' or 'E'
            const prec = if (spec.hasPrecision) spec.precision else cast[usize](6);
            rendered = formatF64Scientific(fv, prec, spec.kind == 69);
        } elif (spec.hasPrecision) {
            rendered = rtF64ToFixedString(fv, spec.precision);
        } elif (spec.kind == 102) { // 'f'
            rendered = rtF64ToFixedString(fv, 6);
        } else {
            rendered = value.toString();
        }
        if (!fv.isSignNegative() && !fv.isNan()) {
            if (spec.signPlus) {
                rendered = "+" + rendered;
            } elif (spec.signSpace) {
                rendered = " " + rendered;
            }
        }
        if (spec.zeroPad && spec.align == FormatAlign.Default && fv.isFinite() && spec.width > rendered.len()) {
            writeSignAwareZeroPadded(sink, rendered, spec.width);
            return;
        }
        writePadded(sink, rendered, spec, true);
    } elif (kind == TypeKind.Bool) ${
        const s: string = if (value) "true" else "false";
        writePadded(sink, s, spec, false);
    } elif (kind == TypeKind.Char) ${
        if (spec.kind == 63) { // '?'
            if (spec.width == 0) {
                writeDebugChar(sink, value);
            } else {
                var sb = StringBuilder();
                writeDebugChar(sb, value);
                writePadded(sink, sb.toString(), spec, false);
            }
        } elif (spec.width == 0) {
            var tmp: array[u8, 4] = [0; 4];
            const out: mut_slice[u8] = tmp;
            const n = encodeUtf8Scalar(value, out);
            const view: slice[u8] = tmp;
            sink.writeStr(fromUtf8Unchecked(view[0..n]));
        } else {
            writePadded(sink, value.toString(), spec, false);
        }
    } elif (kind == TypeKind.String) ${
        if (spec.kind == 63) { // '?'
            if (spec.hasPrecision) {
                const truncated = truncateStringByChars(value, spec.precision);
                if (spec.width == 0) {
                    writeDebugString(sink, truncated);
                } else {
                    var sb = StringBuilder.withCapacity(truncated.len() + 2);
                    writeDebugString(sb, truncated);
                    writePadded(sink, sb.toString(), spec, false);
                }
            } elif (spec.width == 0) {
                writeDebugString(sink, value);
            } else {
                var sb = StringBuilder.withCapacity(value.len() + 2);
                writeDebugString(sb, value);
                writePadded(sink, sb.toString(), spec, false);
            }
        } elif (spec.hasPrecision) {
            const truncated = truncateStringByChars(value, spec.precision);
            writePadded(sink, truncated, spec, false);
        } else {
            writePadded(sink, value, spec, false);
        }
    } elif (kind == TypeKind.Ptr || kind == TypeKind.ConstPtr) ${
        const addr = ptrAddr(value);
        if (addr == 0 && spec.kind != 112) { // non-'p' default preserves "nullptr"
            writePadded(sink, "nullptr", spec, false);
        } elif (addr == 0) {
            writePadded(sink, "0x0", spec, false);
        } else {
            var tmp: array[u8, 20] = [0; 20];
            const out: mut_slice[u8] = tmp;
            const start = formatUnsignedRadixBytes(cast[u64](addr), 16, false, out[2..20]) + 2;
            out.getUnchecked(start - 2) = 48;  // '0'
            out.getUnchecked(start - 1) = 120; // 'x'
            const view: slice[u8] = tmp;
            writePaddedAsciiBytes(sink, view[(start - 2)..20], spec, false);
        }
    } elif (kind == TypeKind.Enum) ${
        var matched: string = "";
        var found = false;
        comptime for (var i: usize = 0; i < info.variants.len(); i += 1) {
            comptime const v = info.variants[i];
            if (!found) {
                comptime if (v.discriminant.isSigned) ${
                    if (cast[i64](value) == comptime(v.discriminant.signedVal)) {
                        matched = comptime(v.name);
                        found = true;
                    }
                } else ${
                    if (cast[u64](value) == comptime(v.discriminant.unsignedVal)) {
                        matched = comptime(v.name);
                        found = true;
                    }
                }
            }
        }
        if (!found) {
            comptime if (info.variants.len() > 0 && !info.variants[0].discriminant.isSigned) ${
                matched = cast[u64](value).toString();
            } else ${
                matched = cast[i64](value).toString();
            }
        }
        writePadded(sink, matched, spec, false);
    } elif (kind == TypeKind.Array || kind == TypeKind.Slice || kind == TypeKind.MutSlice) ${
        var elemSpec = FormatSpec();
        elemSpec.kind = 63; // '?'
        const pretty = spec.kind == 63 && spec.alternate;
        if (spec.width == 0) {
            sink.writeStr("[");
            const n = value.len();
            for (var i: usize = 0; i < n; i += 1) {
                formatPrettyListPrefix(sink, pretty, i == 0);
                formatValue(sink, value.getUnchecked(i), elemSpec);
            }
            if (pretty && n > 0) { sink.writeStr(",\n"); }
            sink.writeStr("]");
        } else {
            var sb = StringBuilder.withCapacity(32);
            sb.writeStr("[");
            const n = value.len();
            for (var i: usize = 0; i < n; i += 1) {
                formatPrettyListPrefix(sb, pretty, i == 0);
                formatValue(sb, value.getUnchecked(i), elemSpec);
            }
            if (pretty && n > 0) { sb.writeStr(",\n"); }
            sb.writeStr("]");
            writePadded(sink, sb.toString(), spec, false);
        }
    } elif (kind == TypeKind.Tuple) ${
        var elemSpec = FormatSpec();
        elemSpec.kind = 63; // '?'
        if (spec.width == 0) {
            sink.writeStr("(");
            comptime for (var i: usize = 0; i < info.tupleElems.len(); i += 1) {
                comptime if (i > 0) ${
                    sink.writeStr(", ");
                }
                formatValue(sink, value[i], elemSpec);
            }
            comptime if (info.tupleElems.len() == 1) ${
                sink.writeStr(",");
            }
            sink.writeStr(")");
        } else {
            var sb = StringBuilder.withCapacity(32);
            sb.writeStr("(");
            comptime for (var i: usize = 0; i < info.tupleElems.len(); i += 1) {
                comptime if (i > 0) ${
                    sb.writeStr(", ");
                }
                formatValue(sb, value[i], elemSpec);
            }
            comptime if (info.tupleElems.len() == 1) ${
                sb.writeStr(",");
            }
            sb.writeStr(")");
            writePadded(sink, sb.toString(), spec, false);
        }
    } elif (T is Debug && T is Display) ${
        if (spec.width == 0) {
            if (spec.kind == 63) {
                value.debugTo(sink);
            } else {
                value.formatTo(sink);
            }
        } else {
            var sb = StringBuilder.withCapacity(32);
            if (spec.kind == 63) {
                value.debugTo(sb);
            } else {
                value.formatTo(sb);
            }
            writePadded(sink, sb.toString(), spec, false);
        }
    } elif (T is Display) ${
        if (spec.width == 0) {
            value.formatTo(sink);
        } else {
            var sb = StringBuilder.withCapacity(32);
            value.formatTo(sb);
            writePadded(sink, sb.toString(), spec, false);
        }
    } elif (T is Debug) ${
        if (spec.width == 0) {
            value.debugTo(sink);
        } else {
            var sb = StringBuilder.withCapacity(32);
            value.debugTo(sb);
            writePadded(sink, sb.toString(), spec, false);
        }
    } elif (isFmtOptionalType(T)) ${
        if (spec.width == 0) {
            if (value.hasValue()) {
                var elemSpec = FormatSpec();
                elemSpec.kind = 63;
                sink.writeStr("Some(");
                formatValue(sink, value.value(), elemSpec);
                sink.writeStr(")");
            } else {
                sink.writeStr("None");
            }
        } else {
            var sb = StringBuilder.withCapacity(24);
            if (value.hasValue()) {
                var elemSpec = FormatSpec();
                elemSpec.kind = 63;
                sb.writeStr("Some(");
                formatValue(sb, value.value(), elemSpec);
                sb.writeStr(")");
            } else {
                sb.writeStr("None");
            }
            writePadded(sink, sb.toString(), spec, false);
        }
    } elif (isFmtResultType(T)) ${
        var elemSpec = FormatSpec();
        elemSpec.kind = 63;
        if (spec.width == 0) {
            if (value.isOk()) {
                sink.writeStr("Ok(");
                formatValue(sink, value.value(), elemSpec);
                sink.writeStr(")");
            } elif (value.isErr()) {
                sink.writeStr("Err(");
                formatValue(sink, value.error(), elemSpec);
                sink.writeStr(")");
            } else {
                sink.writeStr("Empty");
            }
        } else {
            var sb = StringBuilder.withCapacity(24);
            if (value.isOk()) {
                sb.writeStr("Ok(");
                formatValue(sb, value.value(), elemSpec);
                sb.writeStr(")");
            } elif (value.isErr()) {
                sb.writeStr("Err(");
                formatValue(sb, value.error(), elemSpec);
                sb.writeStr(")");
            } else {
                sb.writeStr("Empty");
            }
            writePadded(sink, sb.toString(), spec, false);
        }
    } elif (isFmtMapLike(T)) ${
        var elemSpec = FormatSpec();
        elemSpec.kind = 63;
        const pretty = spec.kind == 63 && spec.alternate;
        if (spec.width == 0) {
            sink.writeStr("{");
            var it = value.__iter_ref__();
            var count: usize = 0;
            while (true) {
                const ep = it.__next__();
                if (ep == nullptr) { break; }
                formatPrettyListPrefix(sink, pretty, count == 0);
                formatValue(sink, ep->key, elemSpec);
                sink.writeStr(": ");
                formatValue(sink, ep->value(), elemSpec);
                count += 1;
            }
            if (pretty && count > 0) { sink.writeStr(",\n"); }
            sink.writeStr("}");
        } else {
            var sb = StringBuilder.withCapacity(32);
            sb.writeStr("{");
            var it = value.__iter_ref__();
            var count: usize = 0;
            while (true) {
                const ep = it.__next__();
                if (ep == nullptr) { break; }
                formatPrettyListPrefix(sb, pretty, count == 0);
                formatValue(sb, ep->key, elemSpec);
                sb.writeStr(": ");
                formatValue(sb, ep->value(), elemSpec);
                count += 1;
            }
            if (pretty && count > 0) { sb.writeStr(",\n"); }
            sb.writeStr("}");
            writePadded(sink, sb.toString(), spec, false);
        }
    } elif (isFmtRefIterable(T)) ${
        var elemSpec = FormatSpec();
        elemSpec.kind = 63;
        const pretty = spec.kind == 63 && spec.alternate;
        comptime const isSet = isFmtSetType(T);
        comptime const openDelim: string = if (isSet) "{" else "[";
        comptime const closeDelim: string = if (isSet) "}" else "]";
        if (spec.width == 0) {
            sink.writeStr(openDelim);
            var it = value.__iter_ref__();
            var count: usize = 0;
            while (true) {
                const ep = it.__next__();
                if (ep == nullptr) { break; }
                formatPrettyListPrefix(sink, pretty, count == 0);
                formatValue(sink, *ep, elemSpec);
                count += 1;
            }
            if (pretty && count > 0) { sink.writeStr(",\n"); }
            sink.writeStr(closeDelim);
        } else {
            var sb = StringBuilder.withCapacity(32);
            sb.writeStr(openDelim);
            var it = value.__iter_ref__();
            var count: usize = 0;
            while (true) {
                const ep = it.__next__();
                if (ep == nullptr) { break; }
                formatPrettyListPrefix(sb, pretty, count == 0);
                formatValue(sb, *ep, elemSpec);
                count += 1;
            }
            if (pretty && count > 0) { sb.writeStr(",\n"); }
            sb.writeStr(closeDelim);
            writePadded(sink, sb.toString(), spec, false);
        }
    } elif (T is Error) ${
        writePadded(sink, value.message(), spec, false);
    } else ${
        writePadded(sink, "<value>", spec, false);
    }
}

template[Ts: type...]
public func formatTo(sink: &TextSink, fmtStr: &const string, args: &const Ts...) -> void {
    const bytes = fmtStr.bytes();
    const n = bytes.len();
    var pos: usize = 0;
    var nextAuto: usize = 0;
    while (pos < n) {
        const b = bytes.getUnchecked(pos);
        if (b == 123) { // '{'
            if (pos + 1 < n && bytes.getUnchecked(pos + 1) == 123) {
                sink.writeStr("{");
                pos += 2;
                continue;
            }
            var end = pos + 1;
            var sawColon = false;
            var hitNestedOpen = false;
            while (end < n) {
                const c = bytes.getUnchecked(end);
                if (c == 58 && !sawColon) { // ':'
                    sawColon = true;
                    end += 1;
                    // Allow '{' or '}' as a fill character immediately after ':' when followed by an alignment indicator.
                    if (end < n) {
                        const dec = decodeUtf8Scalar(bytes, end);
                        if (dec.hasValue()) {
                            const (_, step) = dec.value();
                            if (end + step < n && isAlignChar(bytes.getUnchecked(end + step))) {
                                end += step + 1;
                            }
                        }
                    }
                    continue;
                }
                if (c == 125) { // '}'
                    break;
                }
                if (c == 123) { // unclosed '{' before another '{'
                    hitNestedOpen = true;
                    break;
                }
                end += 1;
            }
            if (hitNestedOpen) {
                sink.writeStr(fromUtf8Unchecked(bytes[pos..end]));
                pos = end;
                continue;
            }
            if (end >= n) {
                sink.writeStr(fromUtf8Unchecked(bytes[pos..n]));
                return;
            }
            const inner = bytes[(pos + 1)..end];
            var colonPos: usize = inner.len();
            for (var k: usize = 0; k < inner.len(); k += 1) {
                if (inner.getUnchecked(k) == 58) { // ':'
                    colonPos = k;
                    break;
                }
            }
            var argIdx: usize = nextAuto;
            var validPlaceholder = true;
            if (colonPos > 0) {
                var parsed: usize = 0;
                for (var k: usize = 0; k < colonPos; k += 1) {
                    const d = inner.getUnchecked(k);
                    if (d >= 48 && d <= 57) {
                        const mulOpt = parsed.checkedMul(10);
                        if (!mulOpt.hasValue()) {
                            validPlaceholder = false;
                            break;
                        }
                        const addOpt = mulOpt.value().checkedAdd(cast[usize](d - 48));
                        if (!addOpt.hasValue()) {
                            validPlaceholder = false;
                            break;
                        }
                        parsed = addOpt.value();
                    } else {
                        validPlaceholder = false;
                        break;
                    }
                }
                if (validPlaceholder) {
                    argIdx = parsed;
                }
            } else {
                nextAuto += 1;
            }
            if (!validPlaceholder) {
                sink.writeStr(fromUtf8Unchecked(bytes[pos..(end + 1)]));
                pos = end + 1;
                continue;
            }
            var spec = FormatSpec();
            if (colonPos < inner.len()) {
                spec = parseFormatSpec(inner[(colonPos + 1)..inner.len()]);
            }
            _ = argIdx;
            _ = &spec;
            comptime for (var idx: usize = 0; idx < packLen(Ts); idx += 1) {
                if (idx == argIdx) {
                    formatValue(sink, args...[idx], spec);
                }
            }
            pos = end + 1;
        } elif (b == 125) { // '}'
            if (pos + 1 < n && bytes.getUnchecked(pos + 1) == 125) {
                sink.writeStr("}");
                pos += 2;
            } else {
                sink.writeStr("}");
                pos += 1;
            }
        } else {
            var runEnd = pos + 1;
            while (runEnd < n && bytes.getUnchecked(runEnd) != 123 && bytes.getUnchecked(runEnd) != 125) {
                runEnd += 1;
            }
            sink.writeStr(fromUtf8Unchecked(bytes[pos..runEnd]));
            pos = runEnd;
        }
    }
}

template[Ts: type...]
public func format(fmtStr: &const string, args: &const Ts...) -> string {
    var sb = StringBuilder.withCapacity(fmtStr.len() + 32);
    formatTo[Ts...](sb, fmtStr, args...);
    return sb.toString();
}

// ============================================================================
// String splitting, joining, and replacing utilities
// ============================================================================

public func split(s: &const string, delim: &const string) -> List[string] {
    var out = List[string]();
    const hay = s.bytes();
    const sep = delim.bytes();
    const hLen = hay.len();
    const sLen = sep.len();
    if (sLen == 0) {
        for (ch in s.chars()) {
            out.push(ch.toString());
        }
        return out;
    }
    const first = sep.getUnchecked(0);
    const last = sep.getUnchecked(sLen - 1);
    const hayPtr = hay.asPtr();
    const sepPtr = sep.asPtr();
    var start: usize = 0;
    var i: usize = 0;
    if (sLen == 1) {
        while (i < hLen) {
            if (hay.getUnchecked(i) == first) {
                out.push(fromUtf8Unchecked(hay[start..i]));
                i += 1;
                start = i;
            } else {
                i += 1;
            }
        }
    } else {
        while (i + sLen <= hLen) {
            if (hay.getUnchecked(i) == first && hay.getUnchecked(i + sLen - 1) == last && compareBytes(hayPtr.add(cast[isize](i)), sepPtr, sLen) == 0) {
                var part = s.sliceUtf8(start, i);
                out.push(if (part.isOk()) part.take() else fromUtf8Lossy(hay[start..i]));
                i += sLen;
                start = i;
            } else {
                i += 1;
            }
        }
    }
    var tail = s.sliceUtf8(start, hLen);
    out.push(if (tail.isOk()) tail.take() else fromUtf8Lossy(hay[start..hLen]));
    return out;
}

public func splitChar(s: &const string, ch: char) -> List[string] {
    const sep = ch.toString();
    return split(s, sep);
}

public func splitWhitespace(s: &const string) -> List[string] {
    var out = List[string]();
    const bytes = s.bytes();
    const n = bytes.len();
    var i: usize = 0;
    while (i < n) {
        while (i < n) {
            const dec = decodeUtf8Scalar(bytes, i);
            if (!dec.hasValue()) { break; }
            const (cp, w) = dec.value();
            if (!isUnicodeWhitespace(char.fromU32(cp).value())) { break; }
            i += w;
        }
        if (i >= n) {
            break;
        }
        const start = i;
        while (i < n) {
            const dec = decodeUtf8Scalar(bytes, i);
            if (!dec.hasValue()) { i += 1; continue; }
            const (cp, w) = dec.value();
            if (isUnicodeWhitespace(char.fromU32(cp).value())) { break; }
            i += w;
        }
        var part = s.sliceUtf8(start, i);
        out.push(if (part.isOk()) part.take() else fromUtf8Lossy(bytes[start..i]));
    }
    return out;
}

public func lines(s: &const string) -> List[string] {
    var out = List[string]();
    const bytes = s.bytes();
    const n = bytes.len();
    if (n == 0) {
        return out;
    }
    var start: usize = 0;
    var i: usize = 0;
    while (i < n) {
        if (bytes[i] == 10) { // '\n'
            var end = i;
            if (end > start && bytes[end - 1] == 13) { // '\r'
                end -= 1;
            }
            var part = s.sliceUtf8(start, end);
            out.push(if (part.isOk()) part.take() else fromUtf8Lossy(bytes[start..end]));
            i += 1;
            start = i;
        } else {
            i += 1;
        }
    }
    if (start < n) {
        var part = s.sliceUtf8(start, n);
        out.push(if (part.isOk()) part.take() else fromUtf8Lossy(bytes[start..n]));
    }
    return out;
}

public func join(items: slice[string], sep: &const string) -> string {
    const n = items.len();
    if (n == 0) {
        return "";
    }
    var totalLen: usize = 0;
    for (var i: usize = 0; i < n; i += 1) {
        totalLen = totalLen.saturatingAdd(items.getUnchecked(i).len());
    }
    if (n > 1) {
        const sepTotal = sep.len().checkedMul(n - 1);
        if (sepTotal.hasValue()) {
            totalLen = totalLen.saturatingAdd(sepTotal.value());
        }
    }
    var sb = StringBuilder.withCapacity(totalLen);
    for (var i: usize = 0; i < n; i += 1) {
        if (i > 0) {
            sb.writeStr(sep);
        }
        sb.writeStr(items.getUnchecked(i));
    }
    return sb.toString();
}

public func replace(s: &const string, fromStr: &const string, toStr: &const string) -> string {
    const hay = s.bytes();
    const pat = fromStr.bytes();
    const hLen = hay.len();
    const pLen = pat.len();
    if (pLen == 0 || pLen > hLen) {
        return s;
    }
    const first = pat.getUnchecked(0);
    const lastB = pat.getUnchecked(pLen - 1);
    const hayPtr = hay.asPtr();
    const patPtr = pat.asPtr();
    var sb = StringBuilder.withCapacity(hLen);
    var i: usize = 0;
    var last: usize = 0;
    if (pLen == 1) {
        while (i < hLen) {
            if (hay.getUnchecked(i) == first) {
                if (i > last) { sb.writeBytes(hay[last..i]); }
                sb.writeStr(toStr);
                i += 1;
                last = i;
            } else {
                i += 1;
            }
        }
    } else {
        while (i + pLen <= hLen) {
            if (hay.getUnchecked(i) == first && hay.getUnchecked(i + pLen - 1) == lastB && compareBytes(hayPtr.add(cast[isize](i)), patPtr, pLen) == 0) {
                if (i > last) { sb.writeBytes(hay[last..i]); }
                sb.writeStr(toStr);
                i += pLen;
                last = i;
            } else {
                i += 1;
            }
        }
    }
    if (hLen > last) {
        sb.writeBytes(hay[last..hLen]);
    }
    return sb.toString();
}
