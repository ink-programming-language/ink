// std.fmt — StringBuilder, Formatter, variadic format/formatTo, string splitting/joining/replacing, and strconv.

from std.core import Debug, Display, Result, TextSink, fromUtf8, fromUtf8Lossy;
from std.core.util import encodeUtf8Scalar, formatSignedDecimalBytes, formatSignedRadixBytes, formatUnsignedDecimalBytes, formatUnsignedRadixBytes;
from std.collections import List;
from .strconv import ParseBoolError, ParseFloatError, ParseIntError, ParseIntErrorKind, formatBinary, formatHex, formatHexUpper, formatIntRadix, formatOctal, formatUIntRadix, parseBool, parseF32, parseF64, parseI16, parseI32, parseI64, parseI8, parseIsize, parseU16, parseU32, parseU64, parseU8, parseUsize;

#[abi("C"), linkImport("__ink_mem_copy")]
private func rtMemCopy(dst: *u8, src: *const u8, len: usize) -> void;

// ============================================================================
// StringBuilder — Mutable amortised-O(1) UTF-8 string builder implementing TextSink
// ============================================================================

#[noncopyable]
public struct StringBuilder : TextSink {
    private var buf: mut_slice[u8];
    private var count: usize;

    public func __construct__(&self) -> void {
        self.buf = allocBuffer[u8](0);
        self.count = 0;
    }

    public static func withCapacity(capacity: usize) -> Self {
        var sb = Self();
        if (capacity > 0) {
            sb.buf = allocBuffer[u8](capacity);
        }
        return sb;
    }

    public func len(&const self) -> usize {
        return self.count;
    }

    public func isEmpty(&const self) -> bool {
        return self.count == 0;
    }

    public func capacity(&const self) -> usize {
        return self.buf.len();
    }

    public func reserve(&self, additional: usize) -> void {
        const needed = self.count + additional;
        if (needed <= self.buf.len()) {
            return;
        }
        var newCap = self.buf.len();
        if (newCap == 0) {
            newCap = 32;
        }
        while (newCap < needed) {
            if (newCap > (usize.MAX >> 1)) {
                newCap = needed;
                break;
            }
            newCap = newCap * 2;
        }
        const next = allocBuffer[u8](newCap);
        if (self.count > 0) {
            rtMemCopy(next.asMutPtr(), self.buf.asPtr(), self.count);
        }
        if (self.buf.len() > 0) {
            freeBuffer[u8](self.buf);
        }
        self.buf = next;
    }

    public func clear(&self) -> void {
        self.count = 0;
    }

    public func pushByte(&self, b: u8) -> void {
        self.reserve(1);
        _ = new[self.buf.asMutPtr().add(cast[isize](self.count))] u8(b);
        self.count += 1;
    }

    public func writeBytes(&self, bytes: slice[u8]) -> void {
        const n = bytes.len();
        if (n == 0) {
            return;
        }
        self.reserve(n);
        rtMemCopy(self.buf.asMutPtr().add(cast[isize](self.count)), bytes.asPtr(), n);
        self.count += n;
    }

    public func writeStr(&self, s: &const string) -> void {
        self.writeBytes(s.bytes());
    }

    public func pushStr(&self, s: &const string) -> void {
        self.writeBytes(s.bytes());
    }

    public func pushChar(&self, ch: char) -> void {
        var tmp: array[u8, 4] = [0; 4];
        const out: mut_slice[u8] = tmp;
        const len = encodeUtf8Scalar(ch, out);
        const view: slice[u8] = tmp;
        self.writeBytes(view[0..len]);
    }

    public func pushRepeat(&self, b: u8, count: usize) -> void {
        if (count == 0) {
            return;
        }
        self.reserve(count);
        const dst = self.buf.asMutPtr().add(cast[isize](self.count));
        for (var i: usize = 0; i < count; i += 1) {
            _ = new[dst.add(cast[isize](i))] u8(b);
        }
        self.count += count;
    }

    public func pushInt(&self, v: i64) -> void {
        var tmp: array[u8, 21] = [0; 21];
        const out: mut_slice[u8] = tmp;
        const start = formatSignedDecimalBytes(v, out);
        const view: slice[u8] = tmp;
        self.writeBytes(view[start..21]);
    }

    public func pushUInt(&self, v: u64) -> void {
        var tmp: array[u8, 21] = [0; 21];
        const out: mut_slice[u8] = tmp;
        const start = formatUnsignedDecimalBytes(v, out);
        const view: slice[u8] = tmp;
        self.writeBytes(view[start..21]);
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
        return slice[u8].fromRawParts(self.buf.asPtr(), self.count);
    }

    public func toString(&const self) -> string {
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
        other.buf = allocBuffer[u8](0);
        other.count = 0;
    }

    public func __deinit__(&self) -> void {
        if (self.buf.len() > 0) {
            freeBuffer[u8](self.buf);
            self.buf = allocBuffer[u8](0);
        }
        self.count = 0;
    }
}

// ============================================================================
// FormatSpec & Formatter
// ============================================================================

public enum FormatAlign {
    case Default, Left, Right, Center;
}

public struct FormatSpec {
    public var fill: u8;
    public var align: FormatAlign;
    public var signPlus: bool;
    public var alternate: bool;
    public var zeroPad: bool;
    public var width: usize;
    public var hasPrecision: bool;
    public var precision: usize;
    public var kind: u8; // 0=default, '?'=debug, 'x', 'X', 'b', 'o', 'f'

    public func __construct__(&self) -> void {
        self.fill = 32; // ' '
        self.align = FormatAlign.Default;
        self.signPlus = false;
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

public func parseFormatSpec(specBytes: slice[u8]) -> FormatSpec {
    var spec = FormatSpec();
    const n = specBytes.len();
    var pos: usize = 0;
    if (pos + 1 < n && isAlignChar(specBytes[pos + 1])) {
        spec.fill = specBytes[pos];
        spec.align = parseAlign(specBytes[pos + 1]);
        pos += 2;
    } elif (pos < n && isAlignChar(specBytes[pos])) {
        spec.align = parseAlign(specBytes[pos]);
        pos += 1;
    }
    if (pos < n && specBytes[pos] == 43) { // '+'
        spec.signPlus = true;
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
    while (pos < n && specBytes[pos] >= 48 && specBytes[pos] <= 57) {
        spec.width = spec.width * 10 + cast[usize](specBytes[pos] - 48);
        pos += 1;
    }
    if (pos < n && specBytes[pos] == 46) { // '.'
        spec.hasPrecision = true;
        pos += 1;
        while (pos < n && specBytes[pos] >= 48 && specBytes[pos] <= 57) {
            spec.precision = spec.precision * 10 + cast[usize](specBytes[pos] - 48);
            pos += 1;
        }
    }
    if (pos < n) {
        spec.kind = specBytes[pos];
    }
    return spec;
}

private func writePadded(sink: &TextSink, text: &const string, spec: &const FormatSpec, defaultRight: bool) -> void {
    const len = text.len();
    if (spec.width <= len) {
        sink.writeStr(text);
        return;
    }
    const pad = spec.width - len;
    const fillByte: u8 = if (spec.zeroPad && spec.align == FormatAlign.Default) cast[u8](48) else spec.fill;
    var align = spec.align;
    if (align == FormatAlign.Default) {
        align = if (defaultRight) FormatAlign.Right else FormatAlign.Left;
    }
    var fillArr: array[u8, 1] = [fillByte];
    const fillView: slice[u8] = fillArr;
    if (align == FormatAlign.Left) {
        sink.writeStr(text);
        for (var i: usize = 0; i < pad; i += 1) {
            sink.writeBytes(fillView);
        }
    } elif (align == FormatAlign.Center) {
        const left = pad / 2;
        const right = pad - left;
        for (var i: usize = 0; i < left; i += 1) {
            sink.writeBytes(fillView);
        }
        sink.writeStr(text);
        for (var i: usize = 0; i < right; i += 1) {
            sink.writeBytes(fillView);
        }
    } else {
        for (var i: usize = 0; i < pad; i += 1) {
            sink.writeBytes(fillView);
        }
        sink.writeStr(text);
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
    var tmp: array[u8, 65] = [0; 65];
    const out: mut_slice[u8] = tmp;
    const start = formatUnsignedRadixBytes(value, radix, upper, out);
    const view: slice[u8] = tmp;
    const digits = fromUtf8Lossy(view[start..65]);
    var body = prefix + digits;
    if (spec.zeroPad && spec.align == FormatAlign.Default && spec.width > body.len()) {
        var sb = StringBuilder.withCapacity(spec.width);
        sb.writeStr(prefix);
        sb.pushRepeat(48, spec.width - body.len());
        sb.writeStr(digits);
        sink.writeStr(sb.toString());
        return;
    }
    writePadded(sink, body, spec, true);
}

private func formatSignedWithSpec(sink: &TextSink, value: i64, spec: &const FormatSpec) -> void {
    if (spec.kind == 120 || spec.kind == 88 || spec.kind == 98 || spec.kind == 111) {
        formatUnsignedWithSpec(sink, cast[u64](value), spec);
        return;
    }
    var tmp: array[u8, 66] = [0; 66];
    const out: mut_slice[u8] = tmp;
    const start = formatSignedRadixBytes(value, 10, false, out);
    const view: slice[u8] = tmp;
    var rendered = fromUtf8Lossy(view[start..66]);
    if (value >= 0 && spec.signPlus) {
        rendered = "+" + rendered;
    }
    if (spec.zeroPad && spec.align == FormatAlign.Default && spec.width > rendered.len()) {
        var sb = StringBuilder.withCapacity(spec.width);
        const rb = rendered.bytes();
        if (rb.len() > 0 && (rb[0] == 45 || rb[0] == 43)) {
            sb.pushByte(rb[0]);
            sb.pushRepeat(48, spec.width - rendered.len());
            sb.writeBytes(rb[1..rb.len()]);
        } else {
            sb.pushRepeat(48, spec.width - rendered.len());
            sb.writeBytes(rb);
        }
        sink.writeStr(sb.toString());
        return;
    }
    writePadded(sink, rendered, spec, true);
}

private func formatFloatFixed(value: f64, precision: usize) -> string {
    if (value.isNan()) { return "NaN"; }
    if (value.isInfinite()) {
        return if (value.isSignNegative()) "-inf" else "inf";
    }
    var sb = StringBuilder.withCapacity(32);
    var v = value;
    if (v.isSignNegative()) {
        sb.pushByte(45); // '-'
        v = v.abs();
    }
    var scale: f64 = 1.0;
    for (var i: usize = 0; i < precision; i += 1) {
        scale = scale * 10.0;
    }
    const scaled = v * scale + 0.5;
    const intTotal: u64 = cast[u64](scaled);
    const scaleInt: u64 = cast[u64](scale);
    const whole: u64 = intTotal / scaleInt;
    const frac: u64 = intTotal % scaleInt;
    sb.pushUInt(whole);
    if (precision > 0) {
        sb.pushByte(46); // '.'
        const fracStr = formatUIntRadix(frac, 10, false);
        if (fracStr.len() < precision) {
            sb.pushRepeat(48, precision - fracStr.len());
        }
        sb.writeStr(fracStr);
    }
    return sb.toString();
}

private func writeDebugString(sink: &TextSink, s: &const string) -> void {
    sink.writeStr("\"");
    const bytes = s.bytes();
    const n = bytes.len();
    for (var i: usize = 0; i < n; i += 1) {
        const b = bytes[i];
        if (b == 34) {
            sink.writeStr("\\\"");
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
        } else {
            var one: array[u8, 1] = [b];
            const view: slice[u8] = one;
            sink.writeBytes(view);
        }
    }
    sink.writeStr("\"");
}

template[T: type]
public func formatValue(sink: &TextSink, value: &const T, spec: &const FormatSpec) -> void {
    comptime const kind = typeInfo(T).kind;
    comptime if (kind == TypeKind.Int) ${
        formatSignedWithSpec(sink, cast[i64](value), spec);
    } elif (kind == TypeKind.UInt) ${
        formatUnsignedWithSpec(sink, cast[u64](value), spec);
    } elif (kind == TypeKind.Float) ${
        const fv: f64 = cast[f64](value);
        var rendered: string = if (spec.hasPrecision) formatFloatFixed(fv, spec.precision) else value.toString();
        if (fv >= 0.0 && !fv.isNan() && spec.signPlus) {
            rendered = "+" + rendered;
        }
        writePadded(sink, rendered, spec, true);
    } elif (kind == TypeKind.Bool) ${
        const s: string = if (value) "true" else "false";
        writePadded(sink, s, spec, false);
    } elif (kind == TypeKind.Char) ${
        if (spec.kind == 63) { // '?'
            var sb = StringBuilder.withCapacity(8);
            sb.pushByte(39);
            sb.pushChar(value);
            sb.pushByte(39);
            writePadded(sink, sb.toString(), spec, false);
        } else {
            writePadded(sink, value.toString(), spec, false);
        }
    } elif (kind == TypeKind.String) ${
        if (spec.kind == 63) { // '?'
            var sb = StringBuilder.withCapacity(value.len() + 2);
            writeDebugString(sb, value);
            writePadded(sink, sb.toString(), spec, false);
        } else {
            writePadded(sink, value, spec, false);
        }
    } elif (kind == TypeKind.Ptr || kind == TypeKind.ConstPtr) ${
        const addr = ptrAddr(value);
        if (addr == 0) {
            writePadded(sink, "nullptr", spec, false);
        } else {
            const s = "0x" + formatHex(cast[u64](addr));
            writePadded(sink, s, spec, false);
        }
    } elif (T is Debug && T is Display) ${
        var sb = StringBuilder.withCapacity(32);
        if (spec.kind == 63) {
            value.debugTo(sb);
        } else {
            value.formatTo(sb);
        }
        writePadded(sink, sb.toString(), spec, false);
    } elif (T is Display) ${
        var sb = StringBuilder.withCapacity(32);
        value.formatTo(sb);
        writePadded(sink, sb.toString(), spec, false);
    } elif (T is Debug) ${
        var sb = StringBuilder.withCapacity(32);
        value.debugTo(sb);
        writePadded(sink, sb.toString(), spec, false);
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
        const b = bytes[pos];
        if (b == 123) { // '{'
            if (pos + 1 < n && bytes[pos + 1] == 123) {
                sink.writeStr("{");
                pos += 2;
                continue;
            }
            var end = pos + 1;
            while (end < n && bytes[end] != 125) {
                end += 1;
            }
            if (end >= n) {
                sink.writeBytes(bytes[pos..n]);
                return;
            }
            const inner = bytes[(pos + 1)..end];
            var colonPos: usize = inner.len();
            for (var k: usize = 0; k < inner.len(); k += 1) {
                if (inner[k] == 58) { // ':'
                    colonPos = k;
                    break;
                }
            }
            var argIdx: usize = nextAuto;
            if (colonPos > 0) {
                var parsed: usize = 0;
                var allDigits = true;
                for (var k: usize = 0; k < colonPos; k += 1) {
                    if (inner[k] >= 48 && inner[k] <= 57) {
                        parsed = parsed * 10 + cast[usize](inner[k] - 48);
                    } else {
                        allDigits = false;
                        break;
                    }
                }
                if (allDigits) {
                    argIdx = parsed;
                }
            } else {
                nextAuto += 1;
            }
            var spec = FormatSpec();
            if (colonPos < inner.len()) {
                spec = parseFormatSpec(inner[(colonPos + 1)..inner.len()]);
            }
            comptime for (var idx: usize = 0; idx < packLen(Ts); idx += 1) {
                if (idx == argIdx) {
                    formatValue(sink, args...[idx], spec);
                }
            }
            pos = end + 1;
        } elif (b == 125) { // '}'
            if (pos + 1 < n && bytes[pos + 1] == 125) {
                sink.writeStr("}");
                pos += 2;
            } else {
                sink.writeStr("}");
                pos += 1;
            }
        } else {
            var runEnd = pos + 1;
            while (runEnd < n && bytes[runEnd] != 123 && bytes[runEnd] != 125) {
                runEnd += 1;
            }
            sink.writeBytes(bytes[pos..runEnd]);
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
    var start: usize = 0;
    var i: usize = 0;
    while (i + sLen <= hLen) {
        var matched = true;
        for (var j: usize = 0; j < sLen; j += 1) {
            if (hay[i + j] != sep[j]) {
                matched = false;
                break;
            }
        }
        if (matched) {
            out.push(fromUtf8Lossy(hay[start..i]));
            i += sLen;
            start = i;
        } else {
            i += 1;
        }
    }
    out.push(fromUtf8Lossy(hay[start..hLen]));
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
        while (i < n && (bytes[i] == 32 || bytes[i] == 9 || bytes[i] == 10 || bytes[i] == 13 || bytes[i] == 12 || bytes[i] == 11)) {
            i += 1;
        }
        if (i >= n) {
            break;
        }
        const start = i;
        while (i < n && !(bytes[i] == 32 || bytes[i] == 9 || bytes[i] == 10 || bytes[i] == 13 || bytes[i] == 12 || bytes[i] == 11)) {
            i += 1;
        }
        out.push(fromUtf8Lossy(bytes[start..i]));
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
            out.push(fromUtf8Lossy(bytes[start..end]));
            i += 1;
            start = i;
        } else {
            i += 1;
        }
    }
    if (start < n) {
        out.push(fromUtf8Lossy(bytes[start..n]));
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
        totalLen += items.getUnchecked(i).len();
    }
    if (n > 1) {
        totalLen += sep.len() * (n - 1);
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
    var sb = StringBuilder.withCapacity(hLen);
    var i: usize = 0;
    var last: usize = 0;
    while (i + pLen <= hLen) {
        var matched = true;
        for (var j: usize = 0; j < pLen; j += 1) {
            if (hay[i + j] != pat[j]) {
                matched = false;
                break;
            }
        }
        if (matched) {
            sb.writeBytes(hay[last..i]);
            sb.writeStr(toStr);
            i += pLen;
            last = i;
        } else {
            i += 1;
        }
    }
    sb.writeBytes(hay[last..hLen]);
    return sb.toString();
}
