// std.fmt.strconv — Strict integer, floating-point, and boolean parsing and radix formatting.

from std.core import Debug, Display, Error, Result, TextSink, fromUtf8Unchecked;
from std.core.util import formatSignedRadixBytes, formatUnsignedRadixBytes;

#[abi("C"), linkImport("__ink_parse_f32")]
private func rtParseF32(ptr: *const u8, len: usize, outVal: *f32) -> bool;

#[abi("C"), linkImport("__ink_parse_f64")]
private func rtParseF64(ptr: *const u8, len: usize, outVal: *f64) -> bool;

public enum ParseIntErrorKind {
    case Empty, InvalidDigit, PosOverflow, NegOverflow, InvalidRadix;
}

public struct ParseIntError : Error, Display, Debug {
    public var kind: ParseIntErrorKind;

    public func __construct__(&self, kind: ParseIntErrorKind) -> void {
        self.kind = kind;
    }

    public func message(&const self) -> string {
        switch (self.kind) {
            case ParseIntErrorKind.Empty: { return "cannot parse integer from empty string"; }
            case ParseIntErrorKind.InvalidDigit: { return "invalid digit found in string"; }
            case ParseIntErrorKind.PosOverflow: { return "number too large to fit in target type"; }
            case ParseIntErrorKind.NegOverflow: { return "number too small to fit in target type"; }
            case ParseIntErrorKind.InvalidRadix: { return "radix must be in range 2..=36"; }
        }
    }

    public func code(&const self) -> i32 {
        return cast[i32](self.kind) + 1;
    }

    public func formatTo(&const self, out: &TextSink) -> void {
        out.writeStr(self.message());
    }

    public func debugTo(&const self, out: &TextSink) -> void {
        out.writeStr("ParseIntError(");
        out.writeStr(self.message());
        out.writeStr(")");
    }

    public func __eq__(&const self, other: &const Self) -> bool {
        return self.kind == other.kind;
    }
}

public enum ParseFloatErrorKind {
    case Empty, InvalidSyntax, Overflow;
}

public struct ParseFloatError : Error, Display, Debug {
    public var kind: ParseFloatErrorKind;
    public var msg: string;

    public func __construct__(&self, msg: string = "invalid floating-point literal", kind: ParseFloatErrorKind = ParseFloatErrorKind.InvalidSyntax) -> void {
        self.kind = kind;
        self.msg = move(msg);
    }

    public func message(&const self) -> string {
        return self.msg;
    }

    public func code(&const self) -> i32 {
        return cast[i32](self.kind) + 1;
    }

    public func formatTo(&const self, out: &TextSink) -> void {
        out.writeStr(self.msg);
    }

    public func debugTo(&const self, out: &TextSink) -> void {
        out.writeStr("ParseFloatError(");
        out.writeStr(self.msg);
        out.writeStr(")");
    }

    public func __eq__(&const self, other: &const Self) -> bool {
        return self.kind == other.kind && self.msg == other.msg;
    }
}

public struct ParseBoolError : Error, Display, Debug {
    public func __construct__(&self) -> void {}

    public func message(&const self) -> string {
        return "expected 'true' or 'false'";
    }

    public func code(&const self) -> i32 {
        return 1;
    }

    public func formatTo(&const self, out: &TextSink) -> void {
        out.writeStr(self.message());
    }

    public func debugTo(&const self, out: &TextSink) -> void {
        out.writeStr("ParseBoolError(expected 'true' or 'false')");
    }

    public func __eq__(&const self, _: &const Self) -> bool {
        return true;
    }
}

private func truncateFloatSnippet(s: &const string) -> string {
    const b = s.bytes();
    const n = b.len();
    if (n <= 64) {
        return s;
    }
    var cut: usize = 64;
    while (cut > 0 && (b.getUnchecked(cut) & 0xC0) == 0x80) {
        cut -= 1;
    }
    var sub = s.sliceUtf8(0, cut);
    if (sub.isOk()) {
        return sub.take() + "...";
    }
    return "...";
}

private func decodeDigit(b: u8, radix: u32) -> optional[u32] {
    var d: u32 = 99;
    if (b >= 48 && b <= 57) {
        d = cast[u32](b - 48);
    } elif (b >= 65 && b <= 90) {
        d = cast[u32](b - 55);
    } elif (b >= 97 && b <= 122) {
        d = cast[u32](b - 87);
    }
    if (d < radix) {
        return optional[u32](d);
    }
    return optional[u32]();
}

private func remainingDigitsValid(bytes: slice[u8], start: usize, radix: u32) -> bool {
    const n = bytes.len();
    for (var i = start; i < n; i += 1) {
        if (!decodeDigit(bytes[i], radix).hasValue()) {
            return false;
        }
    }
    return true;
}

public func parseU64Bytes(bytes: slice[u8], radix: u32 = 10) -> Result[u64, ParseIntError] {
    if (radix < 2 || radix > 36) {
        return Result[u64, ParseIntError].err(ParseIntError(ParseIntErrorKind.InvalidRadix));
    }
    const n = bytes.len();
    if (n == 0) {
        return Result[u64, ParseIntError].err(ParseIntError(ParseIntErrorKind.Empty));
    }
    var i: usize = 0;
    if (bytes.getUnchecked(0) == 43) { // '+'
        i = 1;
        if (i >= n) {
            return Result[u64, ParseIntError].err(ParseIntError(ParseIntErrorKind.InvalidDigit));
        }
    }
    const base: u64 = cast[u64](radix);
    const maxDiv = u64.MAX / base;
    const maxRem = u64.MAX % base;
    var acc: u64 = 0;
    while (i < n) {
        const dOpt = decodeDigit(bytes.getUnchecked(i), radix);
        if (!dOpt.hasValue()) {
            return Result[u64, ParseIntError].err(ParseIntError(ParseIntErrorKind.InvalidDigit));
        }
        const d: u64 = cast[u64](dOpt.value());
        if (acc > maxDiv || (acc == maxDiv && d > maxRem)) {
            // Ensure InvalidDigit takes precedence over PosOverflow if later bytes are invalid.
            if (!remainingDigitsValid(bytes, i + 1, radix)) {
                return Result[u64, ParseIntError].err(ParseIntError(ParseIntErrorKind.InvalidDigit));
            }
            return Result[u64, ParseIntError].err(ParseIntError(ParseIntErrorKind.PosOverflow));
        }
        acc = acc * base + d;
        i += 1;
    }
    return Result[u64, ParseIntError].ok(acc);
}

public func parseU64(s: &const string, radix: u32 = 10) -> Result[u64, ParseIntError] {
    return parseU64Bytes(s.bytes(), radix);
}

public func parseI64Bytes(bytes: slice[u8], radix: u32 = 10) -> Result[i64, ParseIntError] {
    if (radix < 2 || radix > 36) {
        return Result[i64, ParseIntError].err(ParseIntError(ParseIntErrorKind.InvalidRadix));
    }
    const n = bytes.len();
    if (n == 0) {
        return Result[i64, ParseIntError].err(ParseIntError(ParseIntErrorKind.Empty));
    }
    var i: usize = 0;
    var neg = false;
    if (bytes.getUnchecked(0) == 45) { // '-'
        neg = true;
        i = 1;
    } elif (bytes.getUnchecked(0) == 43) { // '+'
        i = 1;
    }
    if (i >= n) {
        return Result[i64, ParseIntError].err(ParseIntError(ParseIntErrorKind.InvalidDigit));
    }
    const limit: u64 = if (neg) (cast[u64](i64.MAX) + 1) else cast[u64](i64.MAX);
    const base: u64 = cast[u64](radix);
    const maxDiv = limit / base;
    const maxRem = limit % base;
    var acc: u64 = 0;
    while (i < n) {
        const dOpt = decodeDigit(bytes.getUnchecked(i), radix);
        if (!dOpt.hasValue()) {
            return Result[i64, ParseIntError].err(ParseIntError(ParseIntErrorKind.InvalidDigit));
        }
        const d: u64 = cast[u64](dOpt.value());
        if (acc > maxDiv || (acc == maxDiv && d > maxRem)) {
            if (!remainingDigitsValid(bytes, i + 1, radix)) {
                return Result[i64, ParseIntError].err(ParseIntError(ParseIntErrorKind.InvalidDigit));
            }
            if (neg) {
                return Result[i64, ParseIntError].err(ParseIntError(ParseIntErrorKind.NegOverflow));
            }
            return Result[i64, ParseIntError].err(ParseIntError(ParseIntErrorKind.PosOverflow));
        }
        acc = acc * base + d;
        i += 1;
    }
    if (neg) {
        if (acc == cast[u64](i64.MAX) + 1) {
            return Result[i64, ParseIntError].ok(i64.MIN);
        }
        return Result[i64, ParseIntError].ok(-cast[i64](acc));
    }
    return Result[i64, ParseIntError].ok(cast[i64](acc));
}

public func parseI64(s: &const string, radix: u32 = 10) -> Result[i64, ParseIntError] {
    return parseI64Bytes(s.bytes(), radix);
}

template[T: type] where (typeInfo(T).kind == TypeKind.Int || typeInfo(T).kind == TypeKind.UInt)
public func parseInt(s: &const string, radix: u32 = 10) -> Result[T, ParseIntError] {
    comptime if (typeInfo(T).kind == TypeKind.Int) ${
        var r = parseI64(s, radix);
        if (r.isErr()) { return Result[T, ParseIntError].err(r.takeError()); }
        const v = r.value();
        if (v > cast[i64](T.MAX)) { return Result[T, ParseIntError].err(ParseIntError(ParseIntErrorKind.PosOverflow)); }
        if (v < cast[i64](T.MIN)) { return Result[T, ParseIntError].err(ParseIntError(ParseIntErrorKind.NegOverflow)); }
        return Result[T, ParseIntError].ok(cast[T](v));
    } else ${
        var r = parseU64(s, radix);
        if (r.isErr()) { return Result[T, ParseIntError].err(r.takeError()); }
        const v = r.value();
        if (v > cast[u64](T.MAX)) { return Result[T, ParseIntError].err(ParseIntError(ParseIntErrorKind.PosOverflow)); }
        return Result[T, ParseIntError].ok(cast[T](v));
    }
}

public func parseI8(s: &const string, radix: u32 = 10) -> Result[i8, ParseIntError] { return parseInt[i8](s, radix); }
public func parseI16(s: &const string, radix: u32 = 10) -> Result[i16, ParseIntError] { return parseInt[i16](s, radix); }
public func parseI32(s: &const string, radix: u32 = 10) -> Result[i32, ParseIntError] { return parseInt[i32](s, radix); }
public func parseIsize(s: &const string, radix: u32 = 10) -> Result[isize, ParseIntError] { return parseInt[isize](s, radix); }
public func parseU8(s: &const string, radix: u32 = 10) -> Result[u8, ParseIntError] { return parseInt[u8](s, radix); }
public func parseU16(s: &const string, radix: u32 = 10) -> Result[u16, ParseIntError] { return parseInt[u16](s, radix); }
public func parseU32(s: &const string, radix: u32 = 10) -> Result[u32, ParseIntError] { return parseInt[u32](s, radix); }
public func parseUsize(s: &const string, radix: u32 = 10) -> Result[usize, ParseIntError] { return parseInt[usize](s, radix); }

public func parseF64Bytes(bytes: slice[u8]) -> Result[f64, ParseFloatError] {
    if (bytes.len() == 0) {
        return Result[f64, ParseFloatError].err(ParseFloatError("cannot parse f64 from empty input", ParseFloatErrorKind.Empty));
    }
    var out: f64 = 0.0;
    if (rtParseF64(bytes.asPtr(), bytes.len(), addrOf(out))) {
        return Result[f64, ParseFloatError].ok(out);
    }
    return Result[f64, ParseFloatError].err(ParseFloatError("invalid f64 literal", ParseFloatErrorKind.InvalidSyntax));
}

public func parseF64(s: &const string) -> Result[f64, ParseFloatError] {
    const b = s.bytes();
    if (b.len() == 0) {
        return Result[f64, ParseFloatError].err(ParseFloatError("cannot parse f64 from empty string", ParseFloatErrorKind.Empty));
    }
    var out: f64 = 0.0;
    if (rtParseF64(b.asPtr(), b.len(), addrOf(out))) {
        return Result[f64, ParseFloatError].ok(out);
    }
    return Result[f64, ParseFloatError].err(ParseFloatError("invalid f64 literal: " + truncateFloatSnippet(s), ParseFloatErrorKind.InvalidSyntax));
}

public func parseF32Bytes(bytes: slice[u8]) -> Result[f32, ParseFloatError] {
    if (bytes.len() == 0) {
        return Result[f32, ParseFloatError].err(ParseFloatError("cannot parse f32 from empty input", ParseFloatErrorKind.Empty));
    }
    var out: f32 = 0.0;
    if (rtParseF32(bytes.asPtr(), bytes.len(), addrOf(out))) {
        return Result[f32, ParseFloatError].ok(out);
    }
    return Result[f32, ParseFloatError].err(ParseFloatError("invalid f32 literal", ParseFloatErrorKind.InvalidSyntax));
}

public func parseF32(s: &const string) -> Result[f32, ParseFloatError] {
    const b = s.bytes();
    if (b.len() == 0) {
        return Result[f32, ParseFloatError].err(ParseFloatError("cannot parse f32 from empty string", ParseFloatErrorKind.Empty));
    }
    var out: f32 = 0.0;
    if (rtParseF32(b.asPtr(), b.len(), addrOf(out))) {
        return Result[f32, ParseFloatError].ok(out);
    }
    return Result[f32, ParseFloatError].err(ParseFloatError("invalid f32 literal: " + truncateFloatSnippet(s), ParseFloatErrorKind.InvalidSyntax));
}

public func parseBool(s: &const string) -> Result[bool, ParseBoolError] {
    if (s == "true") {
        return Result[bool, ParseBoolError].ok(true);
    }
    if (s == "false") {
        return Result[bool, ParseBoolError].ok(false);
    }
    return Result[bool, ParseBoolError].err(ParseBoolError());
}

public func formatUIntRadix(value: u64, radix: u32, uppercase: bool = false) -> string {
    if (radix < 2 || radix > 36) {
        return "";
    }
    var buf: array[u8, 65] = [0; 65];
    const out: mut_slice[u8] = buf;
    const start = formatUnsignedRadixBytes(value, radix, uppercase, out);
    const view: slice[u8] = buf;
    return fromUtf8Unchecked(view[start..65]);
}

public func formatIntRadix(value: i64, radix: u32, uppercase: bool = false) -> string {
    if (radix < 2 || radix > 36) {
        return "";
    }
    var buf: array[u8, 66] = [0; 66];
    const out: mut_slice[u8] = buf;
    const start = formatSignedRadixBytes(value, radix, uppercase, out);
    const view: slice[u8] = buf;
    return fromUtf8Unchecked(view[start..66]);
}

public func formatHex(value: u64) -> string {
    return formatUIntRadix(value, 16, false);
}

public func formatHexUpper(value: u64) -> string {
    return formatUIntRadix(value, 16, true);
}

public func formatBinary(value: u64) -> string {
    return formatUIntRadix(value, 2, false);
}

public func formatOctal(value: u64) -> string {
    return formatUIntRadix(value, 8, false);
}
