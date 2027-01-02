// std.time — Duration, Instant, SystemTime, and UTC DateTime (RFC 3339).
// Blocking thread sleep lives in std.concurrency.Thread.sleep(Duration).

from std.core import Debug, Display, Error, Hashable, Hasher, Result, TextSink, fromUtf8Unchecked, trapWithCode;
from std.core.util import formatUnsignedDecimalBytes;

private func satMulU64(a: u64, b: u64) -> u64 {
    if (b == 0) {
        return 0;
    }
    if (a > u64.MAX / b) {
        return u64.MAX;
    }
    return a * b;
}

private func parseAsciiDigits(bytes: slice[u8], start: usize, len: usize) -> optional[u32] {
    var acc: u32 = 0;
    for (var i: usize = 0; i < len; i += 1) {
        const b = bytes[start + i];
        if (b < 48 || b > 57) {
            return optional[u32]();
        }
        acc = acc * 10 + cast[u32](b - 48);
    }
    return optional[u32](acc);
}

private func appendByteChecked(dst: mut_slice[u8], pos: &usize, b: u8) -> void {
    if (pos < dst.len()) {
        dst.getUnchecked(pos) = b;
        pos += 1;
    }
}

private func appendFractionDigits(dst: mut_slice[u8], pos: &usize, val: u32, width: usize) -> void {
    if (val == 0) {
        return;
    }
    appendByteChecked(dst, pos, 46); // '.'
    var digits: array[u8, 9] = [48; 9];
    var v = val;
    var i = width;
    while (i > 0) {
        i -= 1;
        digits[i] = cast[u8](48 + (v % 10));
        v = v / 10;
    }
    var end = width;
    while (end > 1 && digits[end - 1] == 48) {
        end -= 1;
    }
    for (var k: usize = 0; k < end; k += 1) {
        appendByteChecked(dst, pos, digits[k]);
    }
}

private func appendU64Dec(dst: mut_slice[u8], pos: &usize, val: u64) -> void {
    var tmp: array[u8, 21] = [0; 21];
    const tmpMut: mut_slice[u8] = tmp;
    const start = formatUnsignedDecimalBytes(val, tmpMut);
    for (var i = start; i < 21; i += 1) {
        appendByteChecked(dst, pos, tmp[i]);
    }
}

private func appendZeroPaddedU32(dst: mut_slice[u8], pos: &usize, value: u32, width: usize) -> void {
    var tmp: array[u8, 12] = [48; 12];
    var v = value;
    var n: usize = 0;
    while (true) {
        tmp[n] = cast[u8](48 + (v % 10));
        v = v / 10;
        n += 1;
        if (v == 0) { break; }
    }
    if (n < width) {
        for (var z: usize = 0; z < width - n; z += 1) {
            appendByteChecked(dst, pos, 48);
        }
    }
    while (n > 0) {
        n -= 1;
        appendByteChecked(dst, pos, tmp[n]);
    }
}

#[abi("C"), linkImport("__ink_time_monotonic_ns")]
private func rtMonotonicNs() -> u64;

#[abi("C"), linkImport("__ink_time_system_now")]
private func rtSystemNow(outSecs: *i64, outNanos: *u32) -> void;

private comptime const NanosPerSec: u64 = 1000000000;
private comptime const NanosPerMilli: u64 = 1000000;
private comptime const NanosPerMicro: u64 = 1000;
private comptime const MillisPerSec: u64 = 1000;
private comptime const MicrosPerSec: u64 = 1000000;
private comptime const TrapDivideByZero: u32 = 1;

// ============================================================================
// Duration — Non-negative time span with nanosecond precision
// ============================================================================

public struct Duration : Display, Debug, Hashable {
    private var secs: u64;
    private var nanos: u32;

    public static comptime const ZERO: Duration = Duration(secs = 0, nanos = 0);
    public static comptime const MAX: Duration = Duration(secs = u64.MAX, nanos = 999999999);

    public func __construct__(&self, secs: u64 = 0, nanos: u32 = 0) -> void {
        const extra = cast[u64](nanos) / NanosPerSec;
        if (extra > u64.MAX - secs) {
            self.secs = u64.MAX;
            self.nanos = 999999999;
        } else {
            self.secs = secs + extra;
            self.nanos = cast[u32](cast[u64](nanos) % NanosPerSec);
        }
    }

    public static func fromSecs(secs: u64) -> Self {
        return Self(secs = secs, nanos = 0);
    }

    public static func fromMins(mins: u64) -> Self {
        return Self(secs = satMulU64(mins, 60), nanos = 0);
    }

    public static func fromHours(hours: u64) -> Self {
        return Self(secs = satMulU64(hours, 3600), nanos = 0);
    }

    public static func fromDays(days: u64) -> Self {
        return Self(secs = satMulU64(days, 86400), nanos = 0);
    }

    public static func fromMillis(millis: u64) -> Self {
        return Self(secs = millis / MillisPerSec, nanos = cast[u32]((millis % MillisPerSec) * NanosPerMilli));
    }

    public static func fromMicros(micros: u64) -> Self {
        return Self(secs = micros / MicrosPerSec, nanos = cast[u32]((micros % MicrosPerSec) * NanosPerMicro));
    }

    public static func fromNanos(nanos: u64) -> Self {
        return Self(secs = nanos / NanosPerSec, nanos = cast[u32](nanos % NanosPerSec));
    }

    public static func tryFromSecsF64(secs: f64) -> optional[Self] {
        if (secs.isNan() || !secs.isFinite() || secs < 0.0 || secs >= 18446744073709551616.0) {
            return optional[Self]();
        }
        var whole = cast[u64](secs);
        const frac = secs - cast[f64](whole);
        const nsF = frac * 1000000000.0 + 0.5;
        var ns: u32 = 0;
        if (nsF >= 1000000000.0) {
            if (whole == u64.MAX) {
                return optional[Self]();
            }
            whole += 1;
            ns = 0;
        } elif (nsF > 0.0) {
            ns = cast[u32](nsF);
        }
        return optional[Self](Self(secs = whole, nanos = ns));
    }

    public static func fromSecsF64(secs: f64) -> Self {
        if (secs <= 0.0 || secs.isNan()) {
            return Self.ZERO;
        }
        if (!secs.isFinite() || secs >= 18446744073709551616.0) {
            return Self.MAX;
        }
        const parsed = Self.tryFromSecsF64(secs);
        if (parsed.hasValue()) {
            return parsed.value();
        }
        return Self.MAX;
    }

    public func isZero(&const self) -> bool {
        return self.secs == 0 && self.nanos == 0;
    }

    public func asSecs(&const self) -> u64 { return self.secs; }
    public func subsecMillis(&const self) -> u32 { return self.nanos / 1000000; }
    public func subsecMicros(&const self) -> u32 { return self.nanos / 1000; }
    public func subsecNanos(&const self) -> u32 { return self.nanos; }

    public func asMillis(&const self) -> u64 {
        return satMulU64(self.secs, MillisPerSec).saturatingAdd(cast[u64](self.nanos / 1000000));
    }

    public func asMicros(&const self) -> u64 {
        return satMulU64(self.secs, MicrosPerSec).saturatingAdd(cast[u64](self.nanos / 1000));
    }

    public func asNanos(&const self) -> u64 {
        return satMulU64(self.secs, NanosPerSec).saturatingAdd(cast[u64](self.nanos));
    }

    public func asSecsF64(&const self) -> f64 {
        return cast[f64](self.secs) + cast[f64](self.nanos) / 1000000000.0;
    }

    public func checkedAdd(&const self, rhs: Duration) -> optional[Duration] {
        var totalNanos = cast[u64](self.nanos) + cast[u64](rhs.nanos);
        var carry: u64 = 0;
        if (totalNanos >= NanosPerSec) {
            totalNanos -= NanosPerSec;
            carry = 1;
        }
        const s1 = self.secs.checkedAdd(rhs.secs);
        if (!s1.hasValue()) {
            return optional[Duration]();
        }
        const s2 = s1.value().checkedAdd(carry);
        if (!s2.hasValue()) {
            return optional[Duration]();
        }
        return optional[Duration](Duration(secs = s2.value(), nanos = cast[u32](totalNanos)));
    }

    public func checkedSub(&const self, rhs: Duration) -> optional[Duration] {
        if (self.secs < rhs.secs || (self.secs == rhs.secs && self.nanos < rhs.nanos)) {
            return optional[Duration]();
        }
        if (self.nanos >= rhs.nanos) {
            return optional[Duration](Duration(secs = self.secs - rhs.secs, nanos = self.nanos - rhs.nanos));
        }
        return optional[Duration](Duration(secs = self.secs - rhs.secs - 1, nanos = cast[u32](cast[u64](self.nanos) + NanosPerSec - cast[u64](rhs.nanos))));
    }

    public func saturatingAdd(&const self, rhs: Duration) -> Duration {
        const res = self.checkedAdd(rhs);
        if (res.hasValue()) {
            return res.value();
        }
        return Self.MAX;
    }

    public func saturatingSub(&const self, rhs: Duration) -> Duration {
        const res = self.checkedSub(rhs);
        if (res.hasValue()) {
            return res.value();
        }
        return Self.ZERO;
    }

    public func checkedMul(&const self, factor: u32) -> optional[Duration] {
        const f = cast[u64](factor);
        const totalNanos = cast[u64](self.nanos) * f;
        const carry = totalNanos / NanosPerSec;
        const remNanos = cast[u32](totalNanos % NanosPerSec);
        const prodOpt = self.secs.checkedMul(f);
        if (!prodOpt.hasValue()) {
            return optional[Duration]();
        }
        const secsOpt = prodOpt.value().checkedAdd(carry);
        if (!secsOpt.hasValue()) {
            return optional[Duration]();
        }
        return optional[Duration](Duration(secs = secsOpt.value(), nanos = remNanos));
    }

    public func mul(&const self, factor: u32) -> Duration {
        const res = self.checkedMul(factor);
        return if (res.hasValue()) res.value() else Self.MAX;
    }

    public func mulF64(&const self, factor: f64) -> Duration {
        return Self.fromSecsF64(self.asSecsF64() * factor);
    }

    public func divF64(&const self, divisor: f64) -> Duration {
        if (divisor <= 0.0 || divisor.isNan()) {
            return Self.ZERO;
        }
        return Self.fromSecsF64(self.asSecsF64() / divisor);
    }

    public func checkedDiv(&const self, divisor: u32) -> optional[Duration] {
        if (divisor == 0) {
            return optional[Duration]();
        }
        const d = cast[u64](divisor);
        const s = self.secs / d;
        const remSecs = self.secs % d;
        const ns = (remSecs * NanosPerSec + cast[u64](self.nanos)) / d;
        return optional[Duration](Duration(secs = s, nanos = cast[u32](ns)));
    }

    public func div(&const self, divisor: u32) -> Duration {
        const r = self.checkedDiv(divisor);
        if (!r.hasValue()) {
            trapWithCode(TrapDivideByZero);
        }
        return r.value();
    }

    public func __add__(&const self, rhs: Duration) -> Duration { return self.saturatingAdd(rhs); }
    public func __sub__(&const self, rhs: Duration) -> Duration { return self.saturatingSub(rhs); }

    public func __eq__(&const self, other: &const Self) -> bool {
        return self.secs == other.secs && self.nanos == other.nanos;
    }

    public func __lt__(&const self, other: &const Self) -> bool {
        if (self.secs != other.secs) {
            return self.secs < other.secs;
        }
        return self.nanos < other.nanos;
    }

    public func __le__(&const self, other: &const Self) -> bool { return !(other < self); }
    public func __gt__(&const self, other: &const Self) -> bool { return other < self; }
    public func __ge__(&const self, other: &const Self) -> bool { return !(self < other); }

    public func formatTo(&const self, out: &TextSink) -> void {
        var buf: array[u8, 36] = [0; 36];
        const m: mut_slice[u8] = buf;
        var pos: usize = 0;
        if (self.secs > 0) {
            appendU64Dec(m, pos, self.secs);
            appendFractionDigits(m, pos, self.nanos, 9);
            m.getUnchecked(pos) = 115; // 's'
            pos += 1;
        } elif (self.nanos >= 1000000) {
            appendU64Dec(m, pos, cast[u64](self.nanos / 1000000));
            appendFractionDigits(m, pos, self.nanos % 1000000, 6);
            m.getUnchecked(pos) = 109; // 'm'
            m.getUnchecked(pos + 1) = 115; // 's'
            pos += 2;
        } elif (self.nanos >= 1000) {
            appendU64Dec(m, pos, cast[u64](self.nanos / 1000));
            appendFractionDigits(m, pos, self.nanos % 1000, 3);
            m.getUnchecked(pos) = 117; // 'u'
            m.getUnchecked(pos + 1) = 115; // 's'
            pos += 2;
        } else {
            appendU64Dec(m, pos, cast[u64](self.nanos));
            m.getUnchecked(pos) = 110; // 'n'
            m.getUnchecked(pos + 1) = 115; // 's'
            pos += 2;
        }
        const view: slice[u8] = buf;
        out.writeBytes(view[0..pos]);
    }

    public func debugTo(&const self, out: &TextSink) -> void {
        out.writeStr("Duration(");
        self.formatTo(out);
        out.writeStr(")");
    }

    public func hash(&const self, hasher: &Hasher) -> void {
        hasher.writeU64(self.secs);
        hasher.writeU64(cast[u64](self.nanos));
    }
}

// ============================================================================
// Instant — Monotonic non-decreasing clock for measuring elapsed time
// ============================================================================

public struct Instant : Display, Debug, Hashable {
    private var ticksNs: u64;

    private func __construct__(&self, ticksNs: u64) -> void {
        self.ticksNs = ticksNs;
    }

    public static func now() -> Self {
        return Self(rtMonotonicNs());
    }

    public func asRawNanos(&const self) -> u64 {
        return self.ticksNs;
    }

    public func checkedDurationSince(&const self, earlier: Instant) -> optional[Duration] {
        if (self.ticksNs < earlier.ticksNs) {
            return optional[Duration]();
        }
        return optional[Duration](Duration.fromNanos(self.ticksNs - earlier.ticksNs));
    }

    public func durationSince(&const self, earlier: Instant) -> Duration {
        const d = self.checkedDurationSince(earlier);
        if (d.hasValue()) {
            return d.value();
        }
        return Duration.ZERO;
    }

    public func elapsed(&const self) -> Duration {
        return Self.now().durationSince(self);
    }

    public func addDuration(&const self, d: Duration) -> Instant {
        return Instant(self.ticksNs.saturatingAdd(d.asNanos()));
    }

    public func subDuration(&const self, d: Duration) -> Instant {
        return Instant(self.ticksNs.saturatingSub(d.asNanos()));
    }

    public func formatTo(&const self, out: &TextSink) -> void {
        out.writeStr("Instant(");
        out.writeStr(self.ticksNs.toString());
        out.writeStr("ns)");
    }

    public func debugTo(&const self, out: &TextSink) -> void {
        self.formatTo(out);
    }

    public func hash(&const self, hasher: &Hasher) -> void {
        hasher.writeU64(self.ticksNs);
    }

    public func __eq__(&const self, other: &const Self) -> bool { return self.ticksNs == other.ticksNs; }
    public func __lt__(&const self, other: &const Self) -> bool { return self.ticksNs < other.ticksNs; }
    public func __le__(&const self, other: &const Self) -> bool { return self.ticksNs <= other.ticksNs; }
    public func __gt__(&const self, other: &const Self) -> bool { return self.ticksNs > other.ticksNs; }
    public func __ge__(&const self, other: &const Self) -> bool { return self.ticksNs >= other.ticksNs; }
}

// ============================================================================
// DateTime (UTC) & ParseTimeError — Gregorian calendar & RFC 3339
// ============================================================================

public enum Weekday {
    case Sunday = 0, Monday = 1, Tuesday = 2, Wednesday = 3, Thursday = 4, Friday = 5, Saturday = 6;
}

private func weekdayFromIndex(idx: i64) -> Weekday {
    switch (idx) {
        case 0: { return Weekday.Sunday; }
        case 1: { return Weekday.Monday; }
        case 2: { return Weekday.Tuesday; }
        case 3: { return Weekday.Wednesday; }
        case 4: { return Weekday.Thursday; }
        case 5: { return Weekday.Friday; }
        default: { return Weekday.Saturday; }
    }
}

public struct ParseTimeError : Error, Display, Debug {
    public var msg: string;

    public func __construct__(&self, msg: string) -> void {
        self.msg = move(msg);
    }

    public func message(&const self) -> string { return self.msg; }
    public func code(&const self) -> i32 { return 1; }
    public func formatTo(&const self, out: &TextSink) -> void { out.writeStr(self.msg); }
    public func debugTo(&const self, out: &TextSink) -> void {
        out.writeStr("ParseTimeError(\"");
        out.writeStr(self.msg);
        out.writeStr("\")");
    }
    public func __eq__(&const self, other: &const Self) -> bool { return self.msg == other.msg; }
}

public func isLeapYear(year: i32) -> bool {
    return (year % 4 == 0 && year % 100 != 0) || (year % 400 == 0);
}

public func daysInMonth(year: i32, month: u32) -> u32 {
    switch (month) {
        case 1, 3, 5, 7, 8, 10, 12: { return 31; }
        case 4, 6, 9, 11: { return 30; }
        case 2: { return if (isLeapYear(year)) cast[u32](29) else cast[u32](28); }
        default: { return 0; }
    }
}

private func floorDivI64(a: i64, b: i64) -> i64 {
    var q = a / b;
    const r = a % b;
    if (r != 0 && ((r < 0) != (b < 0))) {
        q -= 1;
    }
    return q;
}

public struct DateTime : Display, Debug, Hashable {
    public var year: i32;
    public var month: u32;
    public var day: u32;
    public var hour: u32;
    public var minute: u32;
    public var second: u32;
    public var nanosecond: u32;

    public func __construct__(&self, year: i32, month: u32, day: u32, hour: u32 = 0, minute: u32 = 0, second: u32 = 0, nanosecond: u32 = 0) -> void {
        self.year = year;
        self.month = month;
        self.day = day;
        self.hour = hour;
        self.minute = minute;
        self.second = second;
        self.nanosecond = nanosecond % 1000000000;
    }

    public static func tryNew(year: i32, month: u32, day: u32, hour: u32 = 0, minute: u32 = 0, second: u32 = 0, nanosecond: u32 = 0) -> Result[Self, ParseTimeError] {
        if (month < 1 || month > 12) {
            return Result[Self, ParseTimeError].err(ParseTimeError("month must be in range 1..=12"));
        }
        const maxDay = daysInMonth(year, month);
        if (day < 1 || day > maxDay) {
            return Result[Self, ParseTimeError].err(ParseTimeError("day out of range for month"));
        }
        if (hour > 23 || minute > 59 || second > 59 || nanosecond >= 1000000000) {
            return Result[Self, ParseTimeError].err(ParseTimeError("time field out of range"));
        }
        return Result[Self, ParseTimeError].ok(Self(year = year, month = month, day = day, hour = hour, minute = minute, second = second, nanosecond = nanosecond));
    }

    public func isValid(&const self) -> bool {
        if (self.month < 1 || self.month > 12) { return false; }
        if (self.day < 1 || self.day > daysInMonth(self.year, self.month)) { return false; }
        return self.hour <= 23 && self.minute <= 59 && self.second <= 59 && self.nanosecond < 1000000000;
    }

    // 1-indexed day of year (1..=366); returns 0 if calendar fields are invalid.
    public func dayOfYear(&const self) -> u32 {
        if (self.month < 1 || self.month > 12 || self.day < 1 || self.day > daysInMonth(self.year, self.month)) {
            return 0;
        }
        var total: u32 = 0;
        for (var m: u32 = 1; m < self.month; m += 1) {
            total += daysInMonth(self.year, m);
        }
        return total + self.day;
    }

    // Day of week for the Gregorian date (1970-01-01 was Thursday = 4).
    public func weekday(&const self) -> Weekday {
        const days = floorDivI64(self.toUnixSeconds(), 86400);
        var w = (days + 4) % 7;
        if (w < 0) {
            w += 7;
        }
        return weekdayFromIndex(w);
    }

    public func addDuration(&const self, d: Duration) -> optional[DateTime] {
        const st = SystemTime.fromUnixTimestamp(self.toUnixSeconds(), self.nanosecond % 1000000000);
        const next = st.addDuration(d);
        if (!next.hasValue()) {
            return optional[DateTime]();
        }
        return optional[DateTime](next.value().toUtcDateTime());
    }

    public func subDuration(&const self, d: Duration) -> optional[DateTime] {
        const st = SystemTime.fromUnixTimestamp(self.toUnixSeconds(), self.nanosecond % 1000000000);
        const prev = st.subDuration(d);
        if (!prev.hasValue()) {
            return optional[DateTime]();
        }
        return optional[DateTime](prev.value().toUtcDateTime());
    }

    // Howard Hinnant civil-from-days algorithm (carries nanos >= 1e9 into unixSecs, saturating safely).
    public static func fromUnixTimestamp(unixSecs: i64, nanos: u32 = 0) -> Self {
        const carrySecs = cast[i64](nanos / 1000000000);
        const sumOpt = unixSecs.checkedAdd(carrySecs);
        const normSecs = if (sumOpt.hasValue()) sumOpt.value() else i64.MAX;
        const normNanos = if (sumOpt.hasValue()) (nanos % 1000000000) else cast[u32](999999999);
        const days = floorDivI64(normSecs, 86400);
        const rem = normSecs - days * 86400;
        const z = days + 719468;
        const era = floorDivI64(z, 146097);
        const doe = cast[u64](z - era * 146097);
        const yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
        const y = cast[i64](yoe) + era * 400;
        const doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
        const mp = (5 * doy + 2) / 153;
        const d = doy - (153 * mp + 2) / 5 + 1;
        const m = if (mp < 10) (mp + 3) else (mp - 9);
        const fullYear = y + (if (m <= 2) cast[i64](1) else cast[i64](0));
        const year: i32 = if (fullYear > cast[i64](i32.MAX)) i32.MAX elif (fullYear < cast[i64](i32.MIN)) i32.MIN else cast[i32](fullYear);
        const hour = cast[u32](rem / 3600);
        const minute = cast[u32]((rem % 3600) / 60);
        const second = cast[u32](rem % 60);
        return Self(year = year, month = cast[u32](m), day = cast[u32](d), hour = hour, minute = minute, second = second, nanosecond = normNanos);
    }

    // Howard Hinnant days-from-civil algorithm.
    public func toUnixSeconds(&const self) -> i64 {
        var y = cast[i64](self.year);
        if (self.month <= 2) {
            y -= 1;
        }
        const era = floorDivI64(y, 400);
        const yoe = cast[u64](y - era * 400);
        const m = if (self.month < 1) cast[u64](1) else cast[u64](self.month);
        const d = if (self.day < 1) cast[u64](1) else cast[u64](self.day);
        const mp = if (m > 2) (m - 3) else (m + 9);
        const doy = (153 * mp + 2) / 5 + d - 1;
        const doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
        const days = era * 146097 + cast[i64](doe) - 719468;
        return days * 86400 + cast[i64](self.hour) * 3600 + cast[i64](self.minute) * 60 + cast[i64](self.second);
    }

    // Bounds-checked RFC 3339 formatter: safe even if public fields hold out-of-range values.
    private func formatRfc3339Into(&const self, dst: mut_slice[u8]) -> usize {
        var pos: usize = 0;
        if (self.year < 0) {
            appendByteChecked(dst, pos, 45); // '-'
            const absYear: u32 = cast[u32](0 - cast[i64](self.year));
            appendZeroPaddedU32(dst, pos, absYear, 4);
        } else {
            appendZeroPaddedU32(dst, pos, cast[u32](self.year), 4);
        }
        appendByteChecked(dst, pos, 45); // '-'
        appendZeroPaddedU32(dst, pos, self.month, 2);
        appendByteChecked(dst, pos, 45);
        appendZeroPaddedU32(dst, pos, self.day, 2);
        appendByteChecked(dst, pos, 84); // 'T'
        appendZeroPaddedU32(dst, pos, self.hour, 2);
        appendByteChecked(dst, pos, 58); // ':'
        appendZeroPaddedU32(dst, pos, self.minute, 2);
        appendByteChecked(dst, pos, 58);
        appendZeroPaddedU32(dst, pos, self.second, 2);
        appendFractionDigits(dst, pos, self.nanosecond % 1000000000, 9);
        appendByteChecked(dst, pos, 90); // 'Z'
        return pos;
    }

    public func toRfc3339(&const self) -> string {
        var buf: array[u8, 80] = [0; 80];
        const m: mut_slice[u8] = buf;
        const len = self.formatRfc3339Into(m);
        const view: slice[u8] = buf;
        return fromUtf8Unchecked(view[0..len]);
    }

    public static func parseRfc3339(text: &const string) -> Result[DateTime, ParseTimeError] {
        const bytes = text.bytes();
        const n = bytes.len();
        if (n < 20) {
            return Result[DateTime, ParseTimeError].err(ParseTimeError("RFC 3339 timestamp too short"));
        }
        if (bytes[4] != 45 || bytes[7] != 45 || (bytes[10] != 84 && bytes[10] != 116 && bytes[10] != 32) || bytes[13] != 58 || bytes[16] != 58) {
            return Result[DateTime, ParseTimeError].err(ParseTimeError("invalid RFC 3339 separator"));
        }
        const yRes = parseAsciiDigits(bytes, 0, 4);
        const moRes = parseAsciiDigits(bytes, 5, 2);
        const dRes = parseAsciiDigits(bytes, 8, 2);
        const hRes = parseAsciiDigits(bytes, 11, 2);
        const miRes = parseAsciiDigits(bytes, 14, 2);
        const sRes = parseAsciiDigits(bytes, 17, 2);
        if (!yRes.hasValue() || !moRes.hasValue() || !dRes.hasValue() || !hRes.hasValue() || !miRes.hasValue() || !sRes.hasValue()) {
            return Result[DateTime, ParseTimeError].err(ParseTimeError("invalid numeric component in RFC 3339"));
        }
        const year = cast[i32](yRes.value());
        const month = moRes.value();
        const day = dRes.value();
        const hour = hRes.value();
        const minute = miRes.value();
        const second = sRes.value();
        if (month < 1 || month > 12 || day < 1 || day > daysInMonth(year, month) || hour > 23 || minute > 59 || second > 60) {
            return Result[DateTime, ParseTimeError].err(ParseTimeError("out-of-range calendar field in RFC 3339"));
        }
        var pos: usize = 19;
        var nanos: u32 = 0;
        if (pos < n && bytes[pos] == 46) {
            pos += 1;
            var scale: u32 = 100000000;
            var hasDigit = false;
            while (pos < n && bytes[pos] >= 48 && bytes[pos] <= 57) {
                hasDigit = true;
                if (scale > 0) {
                    nanos += cast[u32](bytes[pos] - 48) * scale;
                    scale = scale / 10;
                }
                pos += 1;
            }
            if (!hasDigit) {
                return Result[DateTime, ParseTimeError].err(ParseTimeError("empty fractional seconds in RFC 3339"));
            }
        }
        if (pos >= n) {
            return Result[DateTime, ParseTimeError].err(ParseTimeError("missing timezone in RFC 3339"));
        }
        var tzOffsetSecs: i64 = 0;
        if (bytes[pos] == 90 || bytes[pos] == 122) {
            pos += 1;
        } elif (bytes[pos] == 43 || bytes[pos] == 45) {
            const sign: i64 = if (bytes[pos] == 43) cast[i64](1) else cast[i64](-1);
            if (pos + 6 > n || bytes[pos + 3] != 58) {
                return Result[DateTime, ParseTimeError].err(ParseTimeError("invalid timezone offset in RFC 3339"));
            }
            const tzh = parseAsciiDigits(bytes, pos + 1, 2);
            const tzm = parseAsciiDigits(bytes, pos + 4, 2);
            if (!tzh.hasValue() || !tzm.hasValue() || tzh.value() > 23 || tzm.value() > 59) {
                return Result[DateTime, ParseTimeError].err(ParseTimeError("out-of-range timezone offset in RFC 3339"));
            }
            tzOffsetSecs = sign * (cast[i64](tzh.value()) * 3600 + cast[i64](tzm.value()) * 60);
            pos += 6;
        } else {
            return Result[DateTime, ParseTimeError].err(ParseTimeError("invalid timezone indicator in RFC 3339"));
        }
        if (pos != n) {
            return Result[DateTime, ParseTimeError].err(ParseTimeError("trailing characters in RFC 3339"));
        }
        // Validate leap seconds after converting to UTC so non-UTC offsets (e.g. 15:59:60-08:00 == 23:59:60Z) work properly.
        if (second == 60) {
            const beforeLeap = DateTime(year = year, month = month, day = day, hour = hour, minute = minute, second = 59, nanosecond = nanos);
            const utcBeforeLeap = beforeLeap.toUnixSeconds() - tzOffsetSecs;
            const utcDays = floorDivI64(utcBeforeLeap, 86400);
            const utcTimeOfDay = utcBeforeLeap - utcDays * 86400;
            if (utcTimeOfDay != 86399) {
                return Result[DateTime, ParseTimeError].err(ParseTimeError("leap second must correspond to 23:59:60 UTC in RFC 3339"));
            }
            // Clamp valid leap second to 23:59:59.999999999 UTC to preserve monotonic ordering before 00:00:00.000Z.
            return Result[DateTime, ParseTimeError].ok(DateTime.fromUnixTimestamp(utcBeforeLeap, 999999999));
        }
        const dt = DateTime(year = year, month = month, day = day, hour = hour, minute = minute, second = second, nanosecond = nanos);
        const utcSecs = dt.toUnixSeconds() - tzOffsetSecs;
        return Result[DateTime, ParseTimeError].ok(DateTime.fromUnixTimestamp(utcSecs, nanos));
    }

    public func formatTo(&const self, out: &TextSink) -> void {
        var buf: array[u8, 80] = [0; 80];
        const m: mut_slice[u8] = buf;
        const len = self.formatRfc3339Into(m);
        const view: slice[u8] = buf;
        out.writeBytes(view[0..len]);
    }

    public func debugTo(&const self, out: &TextSink) -> void {
        out.writeStr("DateTime(");
        self.formatTo(out);
        out.writeStr(")");
    }

    public func hash(&const self, hasher: &Hasher) -> void {
        hasher.writeU64(cast[u64](self.toUnixSeconds()));
        hasher.writeU64(cast[u64](self.nanosecond));
    }

    public func __eq__(&const self, other: &const Self) -> bool {
        return self.year == other.year && self.month == other.month && self.day == other.day && self.hour == other.hour && self.minute == other.minute && self.second == other.second && self.nanosecond == other.nanosecond;
    }

    public func __lt__(&const self, other: &const Self) -> bool {
        if (self.year != other.year) { return self.year < other.year; }
        if (self.month != other.month) { return self.month < other.month; }
        if (self.day != other.day) { return self.day < other.day; }
        if (self.hour != other.hour) { return self.hour < other.hour; }
        if (self.minute != other.minute) { return self.minute < other.minute; }
        if (self.second != other.second) { return self.second < other.second; }
        return self.nanosecond < other.nanosecond;
    }

    public func __le__(&const self, other: &const Self) -> bool { return !(other < self); }
    public func __gt__(&const self, other: &const Self) -> bool { return other < self; }
    public func __ge__(&const self, other: &const Self) -> bool { return !(self < other); }
}

// ============================================================================
// SystemTime — Wall-clock Unix timestamp (can adjust with NTP/OS time)
// ============================================================================

public struct SystemTime : Display, Debug, Hashable {
    private var secs: i64;
    private var nanos: u32;

    public static comptime const UNIX_EPOCH: SystemTime = SystemTime(secs = 0, nanos = 0);

    public func __construct__(&self, secs: i64 = 0, nanos: u32 = 0) -> void {
        const carry = cast[i64](nanos / 1000000000);
        if (secs > i64.MAX - carry) {
            self.secs = i64.MAX;
            self.nanos = 999999999;
        } else {
            self.secs = secs + carry;
            self.nanos = nanos % 1000000000;
        }
    }

    public static func now() -> Self {
        var s: i64 = 0;
        var ns: u32 = 0;
        rtSystemNow(addrOf(s), addrOf(ns));
        return Self(secs = s, nanos = ns);
    }

    public static func fromUnixTimestamp(secs: i64, nanos: u32 = 0) -> Self {
        return Self(secs = secs, nanos = nanos);
    }

    public func unixSeconds(&const self) -> i64 { return self.secs; }
    public func subsecNanos(&const self) -> u32 { return self.nanos; }

    public func durationSince(&const self, earlier: SystemTime) -> optional[Duration] {
        if (self.secs < earlier.secs || (self.secs == earlier.secs && self.nanos < earlier.nanos)) {
            return optional[Duration]();
        }
        // Unsigned subtraction handles full i64 range without signed overflow across epoch 0.
        const diffSecs: u64 = cast[u64](self.secs).wrappingSub(cast[u64](earlier.secs));
        if (self.nanos >= earlier.nanos) {
            return optional[Duration](Duration(secs = diffSecs, nanos = self.nanos - earlier.nanos));
        }
        return optional[Duration](Duration(secs = diffSecs - 1, nanos = cast[u32](cast[u64](self.nanos) + NanosPerSec - cast[u64](earlier.nanos))));
    }

    public func elapsed(&const self) -> optional[Duration] {
        return Self.now().durationSince(self);
    }

    public func addDuration(&const self, d: Duration) -> optional[SystemTime] {
        var totalNanos = cast[u64](self.nanos) + cast[u64](d.subsecNanos());
        var carry: u64 = 0;
        if (totalNanos >= NanosPerSec) {
            totalNanos -= NanosPerSec;
            carry = 1;
        }
        const addSecsOpt = d.asSecs().checkedAdd(carry);
        if (!addSecsOpt.hasValue()) {
            return optional[SystemTime]();
        }
        const maxDelta: u64 = cast[u64](i64.MAX).wrappingSub(cast[u64](self.secs));
        if (addSecsOpt.value() > maxDelta) {
            return optional[SystemTime]();
        }
        const newSecs: i64 = cast[i64](cast[u64](self.secs).wrappingAdd(addSecsOpt.value()));
        return optional[SystemTime](SystemTime(secs = newSecs, nanos = cast[u32](totalNanos)));
    }

    public func subDuration(&const self, d: Duration) -> optional[SystemTime] {
        var borrow: u64 = 0;
        var newNanos: u32 = 0;
        if (self.nanos >= d.subsecNanos()) {
            newNanos = self.nanos - d.subsecNanos();
        } else {
            borrow = 1;
            newNanos = cast[u32](cast[u64](self.nanos) + NanosPerSec - cast[u64](d.subsecNanos()));
        }
        const subSecsOpt = d.asSecs().checkedAdd(borrow);
        if (!subSecsOpt.hasValue()) {
            return optional[SystemTime]();
        }
        const maxDelta: u64 = cast[u64](self.secs).wrappingSub(cast[u64](i64.MIN));
        if (subSecsOpt.value() > maxDelta) {
            return optional[SystemTime]();
        }
        const newSecs: i64 = cast[i64](cast[u64](self.secs).wrappingSub(subSecsOpt.value()));
        return optional[SystemTime](SystemTime(secs = newSecs, nanos = newNanos));
    }

    public func toUtcDateTime(&const self) -> DateTime {
        return DateTime.fromUnixTimestamp(self.secs, self.nanos);
    }

    public func formatTo(&const self, out: &TextSink) -> void {
        self.toUtcDateTime().formatTo(out);
    }

    public func debugTo(&const self, out: &TextSink) -> void {
        out.writeStr("SystemTime(secs=");
        out.writeStr(self.secs.toString());
        out.writeStr(", nanos=");
        out.writeStr(self.nanos.toString());
        out.writeStr(")");
    }

    public func hash(&const self, hasher: &Hasher) -> void {
        hasher.writeU64(cast[u64](self.secs));
        hasher.writeU64(cast[u64](self.nanos));
    }

    public func __eq__(&const self, other: &const Self) -> bool {
        return self.secs == other.secs && self.nanos == other.nanos;
    }

    public func __lt__(&const self, other: &const Self) -> bool {
        if (self.secs != other.secs) {
            return self.secs < other.secs;
        }
        return self.nanos < other.nanos;
    }

    public func __le__(&const self, other: &const Self) -> bool { return !(other < self); }
    public func __gt__(&const self, other: &const Self) -> bool { return other < self; }
    public func __ge__(&const self, other: &const Self) -> bool { return !(self < other); }
}
