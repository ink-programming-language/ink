from std.core.util import decodeUtf8Scalar;

private func formatUnsignedDecimalBytes(value: u64, out: mut_slice[u8]) -> usize {
    var pos: usize = out.len();
    if (value == 0) {
        pos -= 1;
        out[pos] = 48;
        return pos;
    }
    var cur: u64 = value;
    while (cur > 0) {
        pos -= 1;
        out[pos] = cast[u8](48 + (cur % 10));
        cur = cur / 10;
    }
    return pos;
}

private func formatSignedDecimalBytes(value: i64, out: mut_slice[u8]) -> usize {
    if (value >= 0) {
        return formatUnsignedDecimalBytes(cast[u64](value), out);
    }
    var pos: usize = out.len();
    pos -= 1;
    out[pos] = cast[u8](48 + cast[u64](-(value % 10)));
    var cur: u64 = cast[u64](-(value / 10));
    while (cur > 0) {
        pos -= 1;
        out[pos] = cast[u8](48 + (cur % 10));
        cur = cur / 10;
    }
    pos -= 1;
    out[pos] = 45;
    return pos;
}

private func encodeUtf8Scalar(ch: char, out: mut_slice[u8]) -> usize {
    const code: u32 = cast[u32](ch);
    if (code <= 0x7F) {
        out[0] = cast[u8](code);
        return 1;
    }
    if (code <= 0x7FF) {
        out[0] = cast[u8](0xC0 | (code >> 6));
        out[1] = cast[u8](0x80 | (code & 0x3F));
        return 2;
    }
    if (code <= 0xFFFF) {
        out[0] = cast[u8](0xE0 | (code >> 12));
        out[1] = cast[u8](0x80 | ((code >> 6) & 0x3F));
        out[2] = cast[u8](0x80 | (code & 0x3F));
        return 3;
    }
    out[0] = cast[u8](0xF0 | (code >> 18));
    out[1] = cast[u8](0x80 | ((code >> 12) & 0x3F));
    out[2] = cast[u8](0x80 | ((code >> 6) & 0x3F));
    out[3] = cast[u8](0x80 | (code & 0x3F));
    return 4;
}

private func nextUnicodeScalarCode(code: u32) -> u32 {
    if (code == 0xD7FF) {
        return 0xE000;
    }
    return code + 1;
}

// ============================================================================
// Private compiler intrinsics bound during BuildingCore (arch-sema-core-items)
// ============================================================================

template[S: type, R: type]
func __ink_index_unchecked(source: S, index: usize) -> R {}

func __ink_char_from_u32(code: u32) -> optional[char] {}

template[T: type]
func __ink_swap(a: &T, b: &T) -> void {}

template[T: type]
func __ink_default_init_element(dst: *T) -> void {}

template[T: type]
func __ink_copy_init_element(dst: *T, src: &const T) -> void {}

template[T: type]
func __ink_float_to_string(v: T) -> string {}

template[T: type]
func __ink_raw_alloc_array(len: usize) -> mut_slice[T] {}

template[T: type]
func __ink_raw_free_array(s: mut_slice[T]) -> void {}

template[P: type]
func __ink_ptr_byte_offset(p: P, bytes: isize) -> P {}

template[P: type]
func __ink_ptr_align_up(p: P, align: usize) -> P {}

func __ink_string_from_utf8(bytes: slice[u8]) -> string {}

// ============================================================================
// Numerics and char extensions (docs/std/numeric.md)
// ============================================================================

extend i8 {
    public static comptime const MIN: i8 = -128;
    public static comptime const MAX: i8 = 127;
}

extend i16 {
    public static comptime const MIN: i16 = -32768;
    public static comptime const MAX: i16 = 32767;
}

extend i32 {
    public static comptime const MIN: i32 = -2147483648;
    public static comptime const MAX: i32 = 2147483647;
}

extend i64 {
    public static comptime const MIN: i64 = -9223372036854775808;
    public static comptime const MAX: i64 = 9223372036854775807;
}

extend u8 {
    public static comptime const MIN: u8 = 0;
    public static comptime const MAX: u8 = 255;
}

extend u16 {
    public static comptime const MIN: u16 = 0;
    public static comptime const MAX: u16 = 65535;
}

extend u32 {
    public static comptime const MIN: u32 = 0;
    public static comptime const MAX: u32 = 4294967295;
}

extend u64 {
    public static comptime const MIN: u64 = 0;
    public static comptime const MAX: u64 = 18446744073709551615;
}

extend usize {
    public static comptime const MIN: usize = 0;
    public static comptime const MAX: usize = ~cast[usize](0);
}

extend isize {
    public static comptime const MAX: isize = cast[isize](usize.MAX >> 1);
    public static comptime const MIN: isize = -isize.MAX - 1;
}

extend f32 {
    public static comptime const INF: f32 = cast[f32](1.0) / 0.0;
    public static comptime const NAN: f32 = cast[f32](0.0) / 0.0;

    public func toBits(&const self) -> u32 {
        return bitCast[u32](self);
    }

    public static func fromBits(bits: u32) -> f32 {
        return bitCast[f32](bits);
    }
}

extend f64 {
    public static comptime const INF: f64 = cast[f64](1.0) / 0.0;
    public static comptime const NAN: f64 = cast[f64](0.0) / 0.0;

    public func toBits(&const self) -> u64 {
        return bitCast[u64](self);
    }

    public static func fromBits(bits: u64) -> f64 {
        return bitCast[f64](bits);
    }
}

extend char {
    public static func fromU32(code: u32) -> optional[char] {
        return __ink_char_from_u32(code);
    }
}

// ============================================================================
// Slot swap and dynamic heap arrays (docs/std/memory.md)
// ============================================================================

template[T: type]
public func swap(a: &T, b: &T) -> void {
    __ink_swap[T](a, b);
}

template[T: type]
public func allocArray(len: usize) -> mut_slice[T] {
    const buf = __ink_raw_alloc_array[T](len);
    const base = buf.asMutPtr();
    for (var i: usize = 0; i < len; i += 1) {
        __ink_default_init_element[T](base.add(cast[isize](i)));
    }
    return buf;
}

template[T: type]
public func allocArray(len: usize, initVal: T) -> mut_slice[T] {
    const buf = __ink_raw_alloc_array[T](len);
    const base = buf.asMutPtr();
    for (var i: usize = 0; i < len; i += 1) {
        __ink_copy_init_element[T](base.add(cast[isize](i)), initVal);
    }
    return buf;
}

template[T: type]
public func freeArray(s: mut_slice[T]) -> void {
    comptime if (!isUnmanaged(T)) ${
        for (var i: usize = s.len(); i > 0; i -= 1) {
            s.getUnchecked(i - 1).__deinit__();
        }
    }
    __ink_raw_free_array[T](s);
}

// ============================================================================
// Pointer arithmetic extensions (docs/std/core.md)
// ============================================================================

template[T: type]
extend *T {
    public func byteOffset(self, bytes: isize) -> Self {
        return __ink_ptr_byte_offset[Self](self, bytes);
    }

    public func alignUp(self, align: usize) -> Self {
        return __ink_ptr_align_up[Self](self, align);
    }
}

template[T: type]
extend *const T {
    public func byteOffset(self, bytes: isize) -> Self {
        return __ink_ptr_byte_offset[Self](self, bytes);
    }

    public func alignUp(self, align: usize) -> Self {
        return __ink_ptr_align_up[Self](self, align);
    }
}

// ============================================================================
// Array and slice iterators, length, getUnchecked, contains (docs/std/core.md)
// ============================================================================

template[T: type] where (isCopyConstructible(T))
public struct SliceIterator {
    private var view: slice[T];
    private var index: usize;

    func __construct__(&self, view: slice[T]) -> void {
        self.view = view;
        self.index = 0;
    }

    public func __next__(&self) -> optional[T] {
        if (self.index >= self.view.len()) {
            return optional[T]();
        }
        const cur = self.index;
        self.index += 1;
        return optional[T](self.view.getUnchecked(cur));
    }
}

template[T: type]
public struct SliceRefIterator {
    private var view: slice[T];
    private var index: usize;

    func __construct__(&self, view: slice[T]) -> void {
        self.view = view;
        self.index = 0;
    }

    public func __next__(&self) -> *const T {
        if (self.index >= self.view.len()) {
            return nullptr;
        }
        const cur = self.index;
        self.index += 1;
        return &self.view.getUnchecked(cur);
    }
}

template[T: type]
public struct SliceMutIterator {
    private var view: mut_slice[T];
    private var index: usize;

    func __construct__(&self, view: mut_slice[T]) -> void {
        self.view = view;
        self.index = 0;
    }

    public func __next__(&self) -> *T {
        if (self.index >= self.view.len()) {
            return nullptr;
        }
        const cur = self.index;
        self.index += 1;
        return &self.view.getUnchecked(cur);
    }
}

template[T: type, N: usize]
extend array[T, N] {
    public func len(&const self) -> usize {
        return N;
    }

    public func getUnchecked(&self, i: usize) -> &T {
        const s: mut_slice[T] = self;
        return __ink_index_unchecked[mut_slice[T], &T](s, i);
    }

    public func getUnchecked(&const self, i: usize) -> &const T {
        const s: slice[T] = self;
        return __ink_index_unchecked[slice[T], &const T](s, i);
    }

    comptime if (isCopyConstructible(T)) ${
        public func __iter__(&const self) -> std.core.SliceIterator[T] {
            const s: slice[T] = self;
            return std.core.SliceIterator[T](s);
        }
    }

    public func __iter_ref__(&const self) -> std.core.SliceRefIterator[T] {
        const s: slice[T] = self;
        return std.core.SliceRefIterator[T](s);
    }

    public func __iter_mut__(&self) -> std.core.SliceMutIterator[T] {
        const s: mut_slice[T] = self;
        return std.core.SliceMutIterator[T](s);
    }
}

template[T: type]
extend slice[T] {
    public func getUnchecked(&const self, i: usize) -> &const T {
        return __ink_index_unchecked[slice[T], &const T](self, i);
    }

    comptime if (isCopyConstructible(T)) ${
        public func __iter__(&const self) -> std.core.SliceIterator[T] {
            return std.core.SliceIterator[T](self);
        }
    }

    public func __iter_ref__(&const self) -> std.core.SliceRefIterator[T] {
        return std.core.SliceRefIterator[T](self);
    }
}

template[T: type]
extend mut_slice[T] {
    public func getUnchecked(&const self, i: usize) -> &T {
        return __ink_index_unchecked[mut_slice[T], &T](self, i);
    }

    comptime if (isCopyConstructible(T)) ${
        public func __iter__(&const self) -> std.core.SliceIterator[T] {
            const s: slice[T] = self;
            return std.core.SliceIterator[T](s);
        }
    }

    public func __iter_ref__(&const self) -> std.core.SliceRefIterator[T] {
        const s: slice[T] = self;
        return std.core.SliceRefIterator[T](s);
    }

    public func __iter_mut__(&const self) -> std.core.SliceMutIterator[T] {
        return std.core.SliceMutIterator[T](self);
    }
}

template[T: type, N: usize] where (hasEq(T))
extend array[T, N] {
    public func __contains__(&const self, item: &const T) -> bool {
        const s: slice[T] = self;
        return s.__contains__(item);
    }
}

template[T: type] where (hasEq(T))
extend slice[T] {
    public func __contains__(&const self, item: &const T) -> bool {
        const n = self.len();
        for (var i: usize = 0; i < n; i += 1) {
            if (self.getUnchecked(i) == item) {
                return true;
            }
        }
        return false;
    }
}

template[T: type] where (hasEq(T))
extend mut_slice[T] {
    public func __contains__(&const self, item: &const T) -> bool {
        const s: slice[T] = self;
        return s.__contains__(item);
    }
}

// ============================================================================
// Range types, range contains, and range iteration (docs/std/range.md)
// ============================================================================

template[T: type] where (typeInfo(T).kind == TypeKind.Int || typeInfo(T).kind == TypeKind.UInt || T == char)
public struct RangeIterator {
    private var current: T;
    private var end: T;
    private var inclusive: bool;
    private var done: bool;

    func __construct__(&self, current: T, end: T, inclusive: bool, done: bool) -> void {
        self.current = current;
        self.end = end;
        self.inclusive = inclusive;
        self.done = done;
    }

    private func advance(&self) -> void {
        comptime if (T == char) ${
            const nextCode = nextUnicodeScalarCode(cast[u32](self.current));
            self.current = char.fromU32(nextCode).value();
        } else ${
            self.current += 1;
        }
    }

    public func __next__(&self) -> optional[T] {
        if (self.done) {
            return optional[T]();
        }
        const value: T = self.current;
        if (self.inclusive) {
            if (self.current == self.end) {
                self.done = true;
            } else {
                self.advance();
            }
        } else {
            self.advance();
            if (self.current == self.end) {
                self.done = true;
            }
        }
        return optional[T](value);
    }
}

template[T: type]
public struct Range {
    public var start: T;
    public var end: T;

    comptime if (typeInfo(T).kind == TypeKind.Int || typeInfo(T).kind == TypeKind.UInt || T == char) ${
        public func __iter__(&const self) -> std.core.RangeIterator[T] {
            return std.core.RangeIterator[T](self.start, self.end, false, self.start >= self.end);
        }
    }
}

template[T: type]
public struct RangeInclusive {
    public var start: T;
    public var end: T;

    comptime if (typeInfo(T).kind == TypeKind.Int || typeInfo(T).kind == TypeKind.UInt || T == char) ${
        public func __iter__(&const self) -> std.core.RangeIterator[T] {
            return std.core.RangeIterator[T](self.start, self.end, true, self.start > self.end);
        }
    }
}

template[T: type]
public struct RangeFrom {
    public var start: T;

    comptime if (typeInfo(T).kind == TypeKind.Int || typeInfo(T).kind == TypeKind.UInt || T == char) ${
        public func __iter__(&const self) -> std.core.RangeIterator[T] {
            comptime if (T == char) ${
                const maxCh: char = char.fromU32(0x10FFFF).value();
                return std.core.RangeIterator[T](self.start, maxCh, true, false);
            } else ${
                return std.core.RangeIterator[T](self.start, T.MAX, true, false);
            }
        }
    }
}

template[T: type]
public struct RangeTo {
    public var end: T;
}

template[T: type]
public struct RangeToInclusive {
    public var end: T;
}

public struct RangeFull {
    template[T: type]
    public func __contains__(&const self, _: &const T) -> bool {
        return true;
    }
}

template[T: type] where (hasLe(T) && hasLt(T))
extend Range[T] {
    public func __contains__(&const self, x: &const T) -> bool {
        return self.start <= x && x < self.end;
    }
}

template[T: type] where (hasLe(T))
extend RangeInclusive[T] {
    public func __contains__(&const self, x: &const T) -> bool {
        return self.start <= x && x <= self.end;
    }
}

template[T: type] where (hasLe(T))
extend RangeFrom[T] {
    public func __contains__(&const self, x: &const T) -> bool {
        return self.start <= x;
    }
}

template[T: type] where (hasLt(T))
extend RangeTo[T] {
    public func __contains__(&const self, x: &const T) -> bool {
        return x < self.end;
    }
}

template[T: type] where (hasLe(T))
extend RangeToInclusive[T] {
    public func __contains__(&const self, x: &const T) -> bool {
        return x <= self.end;
    }
}

// ============================================================================
// String extensions, CharIterator, and CString (docs/std/string.md)
// ============================================================================

public struct CharIterator {
    private var view: slice[u8];
    private var offset: usize;

    func __construct__(&self, view: slice[u8], offset: usize) -> void {
        self.view = view;
        self.offset = offset;
    }

    public func __iter__(&const self) -> std.core.CharIterator {
        return std.core.CharIterator(self.view, self.offset);
    }

    public func __next__(&self) -> optional[char] {
        const decoded = decodeUtf8Scalar(self.view, self.offset);
        if (!decoded.hasValue()) {
            self.offset = self.view.len();
            return optional[char]();
        }
        const (cp, step) = decoded.value();
        self.offset += step;
        return char.fromU32(cp);
    }
}

extend string {
    public func subslice(&const self, range: Range[usize]) -> slice[u8] {
        return self.bytes()[range.start..range.end];
    }

    public func chars(&const self) -> std.core.CharIterator {
        return std.core.CharIterator(self.bytes(), 0);
    }

    public func __contains__(&const self, item: char) -> bool {
        for (ch in self.chars()) {
            if (ch == item) {
                return true;
            }
        }
        return false;
    }

    public func __contains__(&const self, item: &const string) -> bool {
        const needle = item.bytes();
        const nLen = needle.len();
        if (nLen == 0) {
            return true;
        }
        const hay = self.bytes();
        const hLen = hay.len();
        if (nLen > hLen) {
            return false;
        }
        const limit = hLen - nLen;
        for (var i: usize = 0; i <= limit; i += 1) {
            var matched = true;
            for (var j: usize = 0; j < nLen; j += 1) {
                if (hay[i + j] != needle[j]) {
                    matched = false;
                    break;
                }
            }
            if (matched) {
                return true;
            }
        }
        return false;
    }

    public func toString(&const self) -> string {
        return self;
    }
}

#[noncopyable]
public struct CString {
    private var buffer: mut_slice[u8];

    func __construct__(&self, buf: mut_slice[u8]) -> void {
        self.buffer = buf;
    }

    public func asPtr(&const self) -> *const u8 {
        return self.buffer.asPtr();
    }

    public func __move_assign__(&self, other: &Self) -> void {
        swap(self.buffer, other.buffer);
    }

    public func __deinit__(&self) -> void {
        if (self.buffer.len() > 0) {
            freeBuffer[u8](self.buffer);
        }
    }
}

public func tryCString(s: &const string) -> optional[CString] {
    const bytes = s.bytes();
    const n = bytes.len();
    for (var i: usize = 0; i < n; i += 1) {
        if (bytes[i] == 0) {
            return optional[CString]();
        }
    }
    if (n >= cast[usize](isize.MAX)) {
        return optional[CString]();
    }
    const buf = allocBuffer[u8](n + 1);
    const dst = buf.asMutPtr();
    for (var i: usize = 0; i < n; i += 1) {
        _ = new[dst.add(cast[isize](i))] u8(bytes[i]);
    }
    _ = new[dst.add(cast[isize](n))] u8(0);
    return optional[CString](CString(buf));
}

// ============================================================================
// Builtin toString() formatting extensions (docs/std/formatting.md)
// ============================================================================

comptime for (T in (i8, i16, i32, i64, isize, u8, u16, u32, u64, usize)) ${
    extend T {
        public func toString(&const self) -> string {
            var buf: array[u8, 21] = [0; 21];
            const out: mut_slice[u8] = buf;
            comptime if (typeInfo(T).kind == TypeKind.Int) ${
                const start = formatSignedDecimalBytes(cast[i64](self), out);
                const view: slice[u8] = buf;
                return __ink_string_from_utf8(view[start..21]);
            } else ${
                const start = formatUnsignedDecimalBytes(cast[u64](self), out);
                const view: slice[u8] = buf;
                return __ink_string_from_utf8(view[start..21]);
            }
        }
    }
}

extend bool {
    public func toString(&const self) -> string {
        if (self) {
            return "true";
        }
        return "false";
    }
}

extend char {
    public func toString(&const self) -> string {
        var buf: array[u8, 4] = [0; 4];
        const out: mut_slice[u8] = buf;
        const len = encodeUtf8Scalar(self, out);
        const view: slice[u8] = buf;
        return __ink_string_from_utf8(view[0..len]);
    }
}

extend f32 {
    public func toString(&const self) -> string {
        return __ink_float_to_string[f32](self);
    }
}

extend f64 {
    public func toString(&const self) -> string {
        return __ink_float_to_string[f64](self);
    }
}
