from std.core.util import countOnesU64, decodeUtf8Scalar, encodeUtf8Scalar, findInvalidUtf8Byte, formatSignedDecimalBytes, formatUnsignedDecimalBytes, isUtf8Boundary, leadingZerosU64, nextUnicodeScalarCode, swapBytesU16, swapBytesU32, swapBytesU64, trailingZerosU64, utf8ScalarByteLen;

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
// Foundational protocols, Ordering, Error, Result, MaybeUninit, ManuallyDrop
// ============================================================================

public enum Ordering {
    case Less = -1, Equal = 0, Greater = 1;
}

template[T: type] where (hasLt(T))
public func min(a: T, b: T) -> T {
    if (b < a) {
        return move(b);
    }
    return move(a);
}

template[T: type] where (hasLt(T))
public func max(a: T, b: T) -> T {
    if (a < b) {
        return move(b);
    }
    return move(a);
}

template[T: type] where (hasLt(T))
public func clamp(v: T, lo: T, hi: T) -> T {
    if (v < lo) {
        return move(lo);
    }
    if (hi < v) {
        return move(hi);
    }
    return move(v);
}

public interface Error {
    func message(&const self) -> string;
    func code(&const self) -> i32;
}

public struct SimpleError : Error {
    public var msg: string;
    public var errCode: i32;

    public func __construct__(&self, msg: string, errCode: i32 = 1) -> void {
        self.msg = move(msg);
        self.errCode = errCode;
    }

    public func message(&const self) -> string {
        return self.msg;
    }

    public func code(&const self) -> i32 {
        return self.errCode;
    }

    public func __eq__(&const self, other: &const Self) -> bool {
        return self.errCode == other.errCode && self.msg == other.msg;
    }
}

public struct Utf8Error : Error {
    public const validUpTo: usize;

    public func __construct__(&self, validUpTo: usize) -> void {
        self.validUpTo = validUpTo;
    }

    public func message(&const self) -> string {
        return "invalid UTF-8 byte sequence at offset " + self.validUpTo.toString();
    }

    public func code(&const self) -> i32 {
        return 1;
    }

    public func __eq__(&const self, other: &const Self) -> bool {
        return self.validUpTo == other.validUpTo;
    }
}

public interface Hasher {
    func write(&self, bytes: slice[u8]) -> void;
    func writeU64(&self, value: u64) -> void;
    func finish(&const self) -> u64;
}

public interface Hashable {
    func hash(&const self, hasher: &Hasher) -> void;
}

public interface TextSink {
    func writeBytes(&self, bytes: slice[u8]) -> void;
    func writeStr(&self, s: &const string) -> void;
}

public interface Display {
    func formatTo(&const self, out: &TextSink) -> void;
}

public interface Debug {
    func debugTo(&const self, out: &TextSink) -> void;
}

template[T: type]
private union UninitStorage {
    var empty: u8 = 0;
    var item: T;
}

template[T: type]
#[noncopyable]
public struct MaybeUninit {
    private var storage: UninitStorage[T];

    public func __construct__(&self) -> void {
        self.storage = UninitStorage[T]();
    }

    public static func uninit() -> Self {
        return Self();
    }

    comptime if (isMovable(T)) ${
        public static func newValue(value: T) -> Self {
            var out = Self();
            _ = new[std.builtin.addrOf(out.storage.item)] T(move(value));
            return out;
        }

        public func write(&self, value: T) -> &T {
            _ = new[std.builtin.addrOf(self.storage.item)] T(move(value));
            return self.storage.item;
        }

        #[allow(manual_move)]
        public func assumeInit(self) -> T {
            var owned = move(self);
            const slot = std.builtin.addrOf(owned.storage);
            const result = move(*slot).item;
            _ = new[slot] UninitStorage[T]();
            return move(result);
        }
    }

    template[Args: type...]
    public func emplace(&self, forward args: Args...) -> &T {
        _ = new[std.builtin.addrOf(self.storage.item)] T(forward(args)...);
        return self.storage.item;
    }

    public func asPtr(&const self) -> *const T {
        return std.builtin.addrOf(self.storage.item);
    }

    public func asMutPtr(&self) -> *T {
        return std.builtin.addrOf(self.storage.item);
    }

    public func assumeInitRef(&const self) -> &const T {
        return self.storage.item;
    }

    public func assumeInitMut(&self) -> &T {
        return self.storage.item;
    }

    public func assumeInitDrop(&self) -> void {
        self.storage.item.__deinit__();
        _ = new[&self.storage.empty] u8(0);
    }
}

template[T: type]
#[noncopyable]
public struct ManuallyDrop {
    private var storage: UninitStorage[T];

    comptime if (isMovable(T)) ${
        public func __construct__(&self, value: T) -> void {
            self.storage = UninitStorage[T](item = move(value));
        }

        #[allow(manual_move)]
        public func intoInner(self) -> T {
            var owned = move(self);
            const slot = std.builtin.addrOf(owned.storage);
            const result = move(*slot).item;
            _ = new[slot] UninitStorage[T]();
            return move(result);
        }
    }

    public func asPtr(&const self) -> *const T {
        return std.builtin.addrOf(self.storage.item);
    }

    public func asMutPtr(&self) -> *T {
        return std.builtin.addrOf(self.storage.item);
    }

    public func get(&const self) -> &const T {
        return self.storage.item;
    }

    public func getMut(&self) -> &T {
        return self.storage.item;
    }

    public func __deref__(&const self) -> &const T {
        return self.storage.item;
    }

    public func __deref__(&self) -> &T {
        return self.storage.item;
    }

    public func drop(&self) -> void {
        self.storage.item.__deinit__();
        _ = new[&self.storage.empty] u8(0);
    }
}

template[T: type, E: type]
private union ResultStorage {
    var empty: u8 = 0;
    var okVal: T;
    var errVal: E;
}

template[T: type, E: type]
public struct Result {
    private var storage: ResultStorage[T, E];
    private var state: u8; // 0 = empty/moved, 1 = ok, 2 = err

    private func __construct__(&self) -> void {
        self.storage = ResultStorage[T, E]();
        self.state = 0;
    }

    comptime if (isMovable(T)) ${
        public static func ok(value: T) -> Self {
            var r = Self();
            _ = new[std.builtin.addrOf(r.storage.okVal)] T(move(value));
            r.state = 1;
            return r;
        }

        #[allow(manual_move)]
        public func take(&self) -> T {
            _ = checkCast[*T](self.asMutPtr());
            const slot = std.builtin.addrOf(self.storage);
            const result = move(*slot).okVal;
            _ = new[slot] ResultStorage[T, E]();
            self.state = 0;
            return move(result);
        }

        public func valueOr(self, fallback: T) -> T {
            var owned = move(self);
            if (owned.state == 1) {
                return owned.take();
            }
            return move(fallback);
        }

        comptime if (!typeInfo(T).isComptimeOnly) ${
            public func valueOrElse(self, f: func() -> T) -> T {
                var owned = move(self);
                if (owned.state == 1) {
                    return owned.take();
                }
                return f();
            }
        }

        public func okOpt(self) -> optional[T] {
            var owned = move(self);
            if (owned.state == 1) {
                return optional[T](owned.take());
            }
            return optional[T]();
        }
    }

    comptime if (isMovable(E)) ${
        public static func err(error: E) -> Self {
            var r = Self();
            _ = new[std.builtin.addrOf(r.storage.errVal)] E(move(error));
            r.state = 2;
            return r;
        }

        #[allow(manual_move)]
        public func takeError(&self) -> E {
            _ = checkCast[*E](self.asErrMutPtr());
            const slot = std.builtin.addrOf(self.storage);
            const result = move(*slot).errVal;
            _ = new[slot] ResultStorage[T, E]();
            self.state = 0;
            return move(result);
        }

        public func errOpt(self) -> optional[E] {
            var owned = move(self);
            if (owned.state == 2) {
                return optional[E](owned.takeError());
            }
            return optional[E]();
        }
    }

    public func isOk(&const self) -> bool {
        return self.state == 1;
    }

    public func isErr(&const self) -> bool {
        return self.state == 2;
    }

    public func asPtr(&const self) -> *const T {
        if (self.state == 1) {
            return std.builtin.addrOf(self.storage.okVal);
        }
        return nullptr;
    }

    public func asMutPtr(&self) -> *T {
        if (self.state == 1) {
            return std.builtin.addrOf(self.storage.okVal);
        }
        return nullptr;
    }

    public func asErrPtr(&const self) -> *const E {
        if (self.state == 2) {
            return std.builtin.addrOf(self.storage.errVal);
        }
        return nullptr;
    }

    public func asErrMutPtr(&self) -> *E {
        if (self.state == 2) {
            return std.builtin.addrOf(self.storage.errVal);
        }
        return nullptr;
    }

    public func value(&const self) -> &const T {
        return *checkCast[*const T](self.asPtr());
    }

    public func valueMut(&self) -> &T {
        return *checkCast[*T](self.asMutPtr());
    }

    public func error(&const self) -> &const E {
        return *checkCast[*const E](self.asErrPtr());
    }

    public func errorMut(&self) -> &E {
        return *checkCast[*E](self.asErrMutPtr());
    }

    private func reset(&self) -> void {
        if (self.state == 1) {
            self.storage.okVal.__deinit__();
            _ = new[&self.storage.empty] u8(0);
            self.state = 0;
        } elif (self.state == 2) {
            self.storage.errVal.__deinit__();
            _ = new[&self.storage.empty] u8(0);
            self.state = 0;
        }
    }

    template[U: type] where (isMovable(T) && isMovable(U) && isMovable(E) && !typeInfo(T).isComptimeOnly && !typeInfo(E).isComptimeOnly && !typeInfo(U).isComptimeOnly)
    public func map(self, f: func(T) -> U) -> Result[U, E] {
        var owned = move(self);
        if (owned.state == 1) {
            return Result[U, E].ok(f(owned.take()));
        }
        return Result[U, E].err(owned.takeError());
    }

    template[F: type] where (isMovable(T) && isMovable(E) && isMovable(F) && !typeInfo(T).isComptimeOnly && !typeInfo(E).isComptimeOnly && !typeInfo(F).isComptimeOnly)
    public func mapErr(self, f: func(E) -> F) -> Result[T, F] {
        var owned = move(self);
        if (owned.state == 1) {
            return Result[T, F].ok(owned.take());
        }
        return Result[T, F].err(f(owned.takeError()));
    }

    comptime if (isCopyConstructible(T) && isCopyConstructible(E)) ${
        public func __copy__(&const self) -> Self {
            var out = Self();
            if (self.state == 1) {
                _ = new[std.builtin.addrOf(out.storage.okVal)] T(self.storage.okVal);
                out.state = 1;
            } elif (self.state == 2) {
                _ = new[std.builtin.addrOf(out.storage.errVal)] E(self.storage.errVal);
                out.state = 2;
            }
            return out;
        }
    }

    comptime if (isCopyConstructible(T) && isCopyConstructible(E)) ${
        public func __assign__(&self, other: &const Self) -> void {
            if (std.builtin.addrOf(self) == std.builtin.addrOf(other)) {
                return;
            }
            self.reset();
            if (other.state == 1) {
                _ = new[std.builtin.addrOf(self.storage.okVal)] T(other.storage.okVal);
                self.state = 1;
            } elif (other.state == 2) {
                _ = new[std.builtin.addrOf(self.storage.errVal)] E(other.storage.errVal);
                self.state = 2;
            }
        }
    }

    comptime if (isMovable(T) && isMovable(E)) ${
        public func __move_assign__(&self, other: &Self) -> void {
            if (std.builtin.addrOf(self) == std.builtin.addrOf(other)) {
                return;
            }
            self.reset();
            if (other.state == 1) {
                _ = new[std.builtin.addrOf(self.storage.okVal)] T(other.take());
                self.state = 1;
            } elif (other.state == 2) {
                _ = new[std.builtin.addrOf(self.storage.errVal)] E(other.takeError());
                self.state = 2;
            }
        }
    }

    comptime if (hasEq(T) && hasEq(E)) ${
        public func __eq__(&const self, other: &const Self) -> bool {
            if (self.state != other.state) {
                return false;
            }
            if (self.state == 1) {
                return self.storage.okVal == other.storage.okVal;
            }
            if (self.state == 2) {
                return self.storage.errVal == other.storage.errVal;
            }
            return true;
        }
    }

    public func __deinit__(&self) -> void {
        self.reset();
    }
}

public func coreAssert(cond: bool) -> void {
    if (!cond) {
        const empty = slice[u8].fromRawParts(nullptr, 0);
        _ = empty[0];
    }
}

template[T: type] where (!typeInfo(T).isComptimeOnly)
extend optional[T] {
    comptime if (isMovable(T)) ${
        public func valueOrElse(self, f: func() -> T) -> T {
            var owned = move(self);
            if (owned.hasValue()) {
                return owned.take();
            }
            return f();
        }
    }

    template[U: type] where (isMovable(U) && !typeInfo(U).isComptimeOnly)
    public func map(&const self, f: func(&const T) -> U) -> optional[U] {
        if (self.hasValue()) {
            return optional[U](f(self.value()));
        }
        return optional[U]();
    }

    template[U: type] where (isMovable(U) && !typeInfo(U).isComptimeOnly)
    public func andThen(&const self, f: func(&const T) -> optional[U]) -> optional[U] {
        if (self.hasValue()) {
            return f(self.value());
        }
        return optional[U]();
    }

    comptime if (isCopyConstructible(T)) ${
        public func filter(&const self, pred: func(&const T) -> bool) -> optional[T] {
            if (self.hasValue() && pred(self.value())) {
                return optional[T](self.value());
            }
            return optional[T]();
        }
    }
}

// ============================================================================
// Numerics and char extensions (docs/std/numeric.md)
// ============================================================================

extend i8 {
    public static comptime const MIN: i8 = -128;
    public static comptime const MAX: i8 = 127;
    public static comptime const BITS: u32 = 8;

    public func abs(&const self) -> i8 {
        if (self < 0) {
            return -self;
        }
        return self;
    }

    public func checkedAdd(&const self, rhs: i8) -> optional[i8] {
        const r: i32 = cast[i32](self) + cast[i32](rhs);
        if (r < cast[i32](i8.MIN) || r > cast[i32](i8.MAX)) {
            return optional[i8]();
        }
        return optional[i8](cast[i8](r));
    }

    public func checkedSub(&const self, rhs: i8) -> optional[i8] {
        const r: i32 = cast[i32](self) - cast[i32](rhs);
        if (r < cast[i32](i8.MIN) || r > cast[i32](i8.MAX)) {
            return optional[i8]();
        }
        return optional[i8](cast[i8](r));
    }

    public func checkedMul(&const self, rhs: i8) -> optional[i8] {
        const r: i32 = cast[i32](self) * cast[i32](rhs);
        if (r < cast[i32](i8.MIN) || r > cast[i32](i8.MAX)) {
            return optional[i8]();
        }
        return optional[i8](cast[i8](r));
    }

    public func saturatingAdd(&const self, rhs: i8) -> i8 {
        const r: i32 = cast[i32](self) + cast[i32](rhs);
        if (r < cast[i32](i8.MIN)) { return i8.MIN; }
        if (r > cast[i32](i8.MAX)) { return i8.MAX; }
        return cast[i8](r);
    }

    public func saturatingSub(&const self, rhs: i8) -> i8 {
        const r: i32 = cast[i32](self) - cast[i32](rhs);
        if (r < cast[i32](i8.MIN)) { return i8.MIN; }
        if (r > cast[i32](i8.MAX)) { return i8.MAX; }
        return cast[i8](r);
    }

    public func wrappingAdd(&const self, rhs: i8) -> i8 { return self + rhs; }
    public func wrappingSub(&const self, rhs: i8) -> i8 { return self - rhs; }
    public func wrappingMul(&const self, rhs: i8) -> i8 { return self * rhs; }
}

extend i16 {
    public static comptime const MIN: i16 = -32768;
    public static comptime const MAX: i16 = 32767;
    public static comptime const BITS: u32 = 16;

    public func abs(&const self) -> i16 {
        if (self < 0) {
            return -self;
        }
        return self;
    }

    public func swapBytes(&const self) -> i16 {
        return bitCast[i16](swapBytesU16(bitCast[u16](self)));
    }

    public func checkedAdd(&const self, rhs: i16) -> optional[i16] {
        const r: i32 = cast[i32](self) + cast[i32](rhs);
        if (r < cast[i32](i16.MIN) || r > cast[i32](i16.MAX)) {
            return optional[i16]();
        }
        return optional[i16](cast[i16](r));
    }

    public func checkedSub(&const self, rhs: i16) -> optional[i16] {
        const r: i32 = cast[i32](self) - cast[i32](rhs);
        if (r < cast[i32](i16.MIN) || r > cast[i32](i16.MAX)) {
            return optional[i16]();
        }
        return optional[i16](cast[i16](r));
    }

    public func saturatingAdd(&const self, rhs: i16) -> i16 {
        const r: i32 = cast[i32](self) + cast[i32](rhs);
        if (r < cast[i32](i16.MIN)) { return i16.MIN; }
        if (r > cast[i32](i16.MAX)) { return i16.MAX; }
        return cast[i16](r);
    }

    public func saturatingSub(&const self, rhs: i16) -> i16 {
        const r: i32 = cast[i32](self) - cast[i32](rhs);
        if (r < cast[i32](i16.MIN)) { return i16.MIN; }
        if (r > cast[i32](i16.MAX)) { return i16.MAX; }
        return cast[i16](r);
    }

    public func wrappingAdd(&const self, rhs: i16) -> i16 { return self + rhs; }
    public func wrappingSub(&const self, rhs: i16) -> i16 { return self - rhs; }
    public func wrappingMul(&const self, rhs: i16) -> i16 { return self * rhs; }
}

extend i32 {
    public static comptime const MIN: i32 = -2147483648;
    public static comptime const MAX: i32 = 2147483647;
    public static comptime const BITS: u32 = 32;

    public func abs(&const self) -> i32 {
        if (self < 0) {
            return -self;
        }
        return self;
    }

    public func swapBytes(&const self) -> i32 {
        return bitCast[i32](swapBytesU32(bitCast[u32](self)));
    }

    public func checkedAdd(&const self, rhs: i32) -> optional[i32] {
        const r: i64 = cast[i64](self) + cast[i64](rhs);
        if (r < cast[i64](i32.MIN) || r > cast[i64](i32.MAX)) {
            return optional[i32]();
        }
        return optional[i32](cast[i32](r));
    }

    public func checkedSub(&const self, rhs: i32) -> optional[i32] {
        const r: i64 = cast[i64](self) - cast[i64](rhs);
        if (r < cast[i64](i32.MIN) || r > cast[i64](i32.MAX)) {
            return optional[i32]();
        }
        return optional[i32](cast[i32](r));
    }

    public func checkedMul(&const self, rhs: i32) -> optional[i32] {
        const r: i64 = cast[i64](self) * cast[i64](rhs);
        if (r < cast[i64](i32.MIN) || r > cast[i64](i32.MAX)) {
            return optional[i32]();
        }
        return optional[i32](cast[i32](r));
    }

    public func checkedDiv(&const self, rhs: i32) -> optional[i32] {
        if (rhs == 0 || (self == i32.MIN && rhs == -1)) {
            return optional[i32]();
        }
        return optional[i32](self / rhs);
    }

    public func saturatingAdd(&const self, rhs: i32) -> i32 {
        const r: i64 = cast[i64](self) + cast[i64](rhs);
        if (r < cast[i64](i32.MIN)) { return i32.MIN; }
        if (r > cast[i64](i32.MAX)) { return i32.MAX; }
        return cast[i32](r);
    }

    public func saturatingSub(&const self, rhs: i32) -> i32 {
        const r: i64 = cast[i64](self) - cast[i64](rhs);
        if (r < cast[i64](i32.MIN)) { return i32.MIN; }
        if (r > cast[i64](i32.MAX)) { return i32.MAX; }
        return cast[i32](r);
    }

    public func wrappingAdd(&const self, rhs: i32) -> i32 { return self + rhs; }
    public func wrappingSub(&const self, rhs: i32) -> i32 { return self - rhs; }
    public func wrappingMul(&const self, rhs: i32) -> i32 { return self * rhs; }
}

extend i64 {
    public static comptime const MIN: i64 = -9223372036854775808;
    public static comptime const MAX: i64 = 9223372036854775807;
    public static comptime const BITS: u32 = 64;

    public func abs(&const self) -> i64 {
        if (self < 0) {
            return -self;
        }
        return self;
    }

    public func swapBytes(&const self) -> i64 {
        return bitCast[i64](swapBytesU64(bitCast[u64](self)));
    }

    public func checkedAdd(&const self, rhs: i64) -> optional[i64] {
        if ((rhs > 0 && self > i64.MAX - rhs) || (rhs < 0 && self < i64.MIN - rhs)) {
            return optional[i64]();
        }
        return optional[i64](self + rhs);
    }

    public func checkedSub(&const self, rhs: i64) -> optional[i64] {
        if ((rhs < 0 && self > i64.MAX + rhs) || (rhs > 0 && self < i64.MIN + rhs)) {
            return optional[i64]();
        }
        return optional[i64](self - rhs);
    }

    public func checkedMul(&const self, rhs: i64) -> optional[i64] {
        if (self == 0 || rhs == 0) {
            return optional[i64](0);
        }
        if ((self == i64.MIN && rhs == -1) || (rhs == i64.MIN && self == -1)) {
            return optional[i64]();
        }
        const prod = self * rhs;
        if (prod / rhs != self) {
            return optional[i64]();
        }
        return optional[i64](prod);
    }

    public func checkedDiv(&const self, rhs: i64) -> optional[i64] {
        if (rhs == 0 || (self == i64.MIN && rhs == -1)) {
            return optional[i64]();
        }
        return optional[i64](self / rhs);
    }

    public func saturatingAdd(&const self, rhs: i64) -> i64 {
        const res = self.checkedAdd(rhs);
        if (res.hasValue()) {
            return res.value();
        }
        if (rhs > 0) { return i64.MAX; }
        return i64.MIN;
    }

    public func saturatingSub(&const self, rhs: i64) -> i64 {
        const res = self.checkedSub(rhs);
        if (res.hasValue()) {
            return res.value();
        }
        if (rhs < 0) { return i64.MAX; }
        return i64.MIN;
    }

    public func wrappingAdd(&const self, rhs: i64) -> i64 { return self + rhs; }
    public func wrappingSub(&const self, rhs: i64) -> i64 { return self - rhs; }
    public func wrappingMul(&const self, rhs: i64) -> i64 { return self * rhs; }
}

extend u8 {
    public static comptime const MIN: u8 = 0;
    public static comptime const MAX: u8 = 255;
    public static comptime const BITS: u32 = 8;

    public func countOnes(&const self) -> u32 {
        return countOnesU64(cast[u64](self));
    }

    public func leadingZeros(&const self) -> u32 {
        return leadingZerosU64(cast[u64](self), 8);
    }

    public func trailingZeros(&const self) -> u32 {
        return trailingZerosU64(cast[u64](self), 8);
    }

    public func rotateLeft(&const self, n: u32) -> u8 {
        const s = n & 7;
        if (s == 0) { return self; }
        return (self << s) | (self >> (8 - s));
    }

    public func rotateRight(&const self, n: u32) -> u8 {
        const s = n & 7;
        if (s == 0) { return self; }
        return (self >> s) | (self << (8 - s));
    }

    public func checkedAdd(&const self, rhs: u8) -> optional[u8] {
        if (self > u8.MAX - rhs) { return optional[u8](); }
        return optional[u8](self + rhs);
    }

    public func checkedSub(&const self, rhs: u8) -> optional[u8] {
        if (self < rhs) { return optional[u8](); }
        return optional[u8](self - rhs);
    }

    public func saturatingAdd(&const self, rhs: u8) -> u8 {
        if (self > u8.MAX - rhs) { return u8.MAX; }
        return self + rhs;
    }

    public func saturatingSub(&const self, rhs: u8) -> u8 {
        if (self < rhs) { return 0; }
        return self - rhs;
    }

    public func wrappingAdd(&const self, rhs: u8) -> u8 { return self + rhs; }
    public func wrappingSub(&const self, rhs: u8) -> u8 { return self - rhs; }
    public func wrappingMul(&const self, rhs: u8) -> u8 { return self * rhs; }

    public func isPowerOfTwo(&const self) -> bool {
        return self != 0 && (self & (self - 1)) == 0;
    }
}

extend u16 {
    public static comptime const MIN: u16 = 0;
    public static comptime const MAX: u16 = 65535;
    public static comptime const BITS: u32 = 16;

    public func countOnes(&const self) -> u32 {
        return countOnesU64(cast[u64](self));
    }

    public func leadingZeros(&const self) -> u32 {
        return leadingZerosU64(cast[u64](self), 16);
    }

    public func trailingZeros(&const self) -> u32 {
        return trailingZerosU64(cast[u64](self), 16);
    }

    public func swapBytes(&const self) -> u16 {
        return swapBytesU16(self);
    }

    public func rotateLeft(&const self, n: u32) -> u16 {
        const s = n & 15;
        if (s == 0) { return self; }
        return (self << s) | (self >> (16 - s));
    }

    public func rotateRight(&const self, n: u32) -> u16 {
        const s = n & 15;
        if (s == 0) { return self; }
        return (self >> s) | (self << (16 - s));
    }

    public func checkedAdd(&const self, rhs: u16) -> optional[u16] {
        if (self > u16.MAX - rhs) { return optional[u16](); }
        return optional[u16](self + rhs);
    }

    public func checkedSub(&const self, rhs: u16) -> optional[u16] {
        if (self < rhs) { return optional[u16](); }
        return optional[u16](self - rhs);
    }

    public func saturatingAdd(&const self, rhs: u16) -> u16 {
        if (self > u16.MAX - rhs) { return u16.MAX; }
        return self + rhs;
    }

    public func saturatingSub(&const self, rhs: u16) -> u16 {
        if (self < rhs) { return 0; }
        return self - rhs;
    }

    public func wrappingAdd(&const self, rhs: u16) -> u16 { return self + rhs; }
    public func wrappingSub(&const self, rhs: u16) -> u16 { return self - rhs; }
    public func wrappingMul(&const self, rhs: u16) -> u16 { return self * rhs; }

    public func isPowerOfTwo(&const self) -> bool {
        return self != 0 && (self & (self - 1)) == 0;
    }
}

extend u32 {
    public static comptime const MIN: u32 = 0;
    public static comptime const MAX: u32 = 4294967295;
    public static comptime const BITS: u32 = 32;

    public func countOnes(&const self) -> u32 {
        return countOnesU64(cast[u64](self));
    }

    public func leadingZeros(&const self) -> u32 {
        return leadingZerosU64(cast[u64](self), 32);
    }

    public func trailingZeros(&const self) -> u32 {
        return trailingZerosU64(cast[u64](self), 32);
    }

    public func swapBytes(&const self) -> u32 {
        return swapBytesU32(self);
    }

    public func rotateLeft(&const self, n: u32) -> u32 {
        const s = n & 31;
        if (s == 0) { return self; }
        return (self << s) | (self >> (32 - s));
    }

    public func rotateRight(&const self, n: u32) -> u32 {
        const s = n & 31;
        if (s == 0) { return self; }
        return (self >> s) | (self << (32 - s));
    }

    public func checkedAdd(&const self, rhs: u32) -> optional[u32] {
        if (self > u32.MAX - rhs) { return optional[u32](); }
        return optional[u32](self + rhs);
    }

    public func checkedSub(&const self, rhs: u32) -> optional[u32] {
        if (self < rhs) { return optional[u32](); }
        return optional[u32](self - rhs);
    }

    public func checkedMul(&const self, rhs: u32) -> optional[u32] {
        const r: u64 = cast[u64](self) * cast[u64](rhs);
        if (r > cast[u64](u32.MAX)) { return optional[u32](); }
        return optional[u32](cast[u32](r));
    }

    public func saturatingAdd(&const self, rhs: u32) -> u32 {
        if (self > u32.MAX - rhs) { return u32.MAX; }
        return self + rhs;
    }

    public func saturatingSub(&const self, rhs: u32) -> u32 {
        if (self < rhs) { return 0; }
        return self - rhs;
    }

    public func wrappingAdd(&const self, rhs: u32) -> u32 { return self + rhs; }
    public func wrappingSub(&const self, rhs: u32) -> u32 { return self - rhs; }
    public func wrappingMul(&const self, rhs: u32) -> u32 { return self * rhs; }

    public func isPowerOfTwo(&const self) -> bool {
        return self != 0 && (self & (self - 1)) == 0;
    }

    public func nextPowerOfTwo(&const self) -> u32 {
        if (self <= 1) { return 1; }
        var v: u32 = self - 1;
        v |= v >> 1;
        v |= v >> 2;
        v |= v >> 4;
        v |= v >> 8;
        v |= v >> 16;
        return v + 1;
    }
}

extend u64 {
    public static comptime const MIN: u64 = 0;
    public static comptime const MAX: u64 = 18446744073709551615;
    public static comptime const BITS: u32 = 64;

    public func countOnes(&const self) -> u32 {
        return countOnesU64(self);
    }

    public func leadingZeros(&const self) -> u32 {
        return leadingZerosU64(self, 64);
    }

    public func trailingZeros(&const self) -> u32 {
        return trailingZerosU64(self, 64);
    }

    public func swapBytes(&const self) -> u64 {
        return swapBytesU64(self);
    }

    public func rotateLeft(&const self, n: u32) -> u64 {
        const s = n & 63;
        if (s == 0) { return self; }
        return (self << s) | (self >> (64 - s));
    }

    public func rotateRight(&const self, n: u32) -> u64 {
        const s = n & 63;
        if (s == 0) { return self; }
        return (self >> s) | (self << (64 - s));
    }

    public func checkedAdd(&const self, rhs: u64) -> optional[u64] {
        if (self > u64.MAX - rhs) { return optional[u64](); }
        return optional[u64](self + rhs);
    }

    public func checkedSub(&const self, rhs: u64) -> optional[u64] {
        if (self < rhs) { return optional[u64](); }
        return optional[u64](self - rhs);
    }

    public func checkedMul(&const self, rhs: u64) -> optional[u64] {
        if (self == 0 || rhs == 0) { return optional[u64](0); }
        if (self > u64.MAX / rhs) { return optional[u64](); }
        return optional[u64](self * rhs);
    }

    public func saturatingAdd(&const self, rhs: u64) -> u64 {
        if (self > u64.MAX - rhs) { return u64.MAX; }
        return self + rhs;
    }

    public func saturatingSub(&const self, rhs: u64) -> u64 {
        if (self < rhs) { return 0; }
        return self - rhs;
    }

    public func wrappingAdd(&const self, rhs: u64) -> u64 { return self + rhs; }
    public func wrappingSub(&const self, rhs: u64) -> u64 { return self - rhs; }
    public func wrappingMul(&const self, rhs: u64) -> u64 { return self * rhs; }

    public func isPowerOfTwo(&const self) -> bool {
        return self != 0 && (self & (self - 1)) == 0;
    }

    public func nextPowerOfTwo(&const self) -> u64 {
        if (self <= 1) { return 1; }
        var v: u64 = self - 1;
        v |= v >> 1;
        v |= v >> 2;
        v |= v >> 4;
        v |= v >> 8;
        v |= v >> 16;
        v |= v >> 32;
        return v + 1;
    }
}

extend usize {
    public static comptime const MIN: usize = 0;
    public static comptime const MAX: usize = ~cast[usize](0);
    public static comptime const BITS: u32 = cast[u32](typeInfo(usize).size.value() * 8);

    public func countOnes(&const self) -> u32 {
        return countOnesU64(cast[u64](self));
    }

    public func leadingZeros(&const self) -> u32 {
        return leadingZerosU64(cast[u64](self), usize.BITS);
    }

    public func trailingZeros(&const self) -> u32 {
        return trailingZerosU64(cast[u64](self), usize.BITS);
    }

    public func checkedAdd(&const self, rhs: usize) -> optional[usize] {
        if (self > usize.MAX - rhs) { return optional[usize](); }
        return optional[usize](self + rhs);
    }

    public func checkedSub(&const self, rhs: usize) -> optional[usize] {
        if (self < rhs) { return optional[usize](); }
        return optional[usize](self - rhs);
    }

    public func saturatingAdd(&const self, rhs: usize) -> usize {
        if (self > usize.MAX - rhs) { return usize.MAX; }
        return self + rhs;
    }

    public func saturatingSub(&const self, rhs: usize) -> usize {
        if (self < rhs) { return 0; }
        return self - rhs;
    }

    public func wrappingAdd(&const self, rhs: usize) -> usize { return self + rhs; }
    public func wrappingSub(&const self, rhs: usize) -> usize { return self - rhs; }
    public func wrappingMul(&const self, rhs: usize) -> usize { return self * rhs; }

    public func isPowerOfTwo(&const self) -> bool {
        return self != 0 && (self & (self - 1)) == 0;
    }
}

extend isize {
    public static comptime const MAX: isize = cast[isize](usize.MAX >> 1);
    public static comptime const MIN: isize = -isize.MAX - 1;
    public static comptime const BITS: u32 = cast[u32](typeInfo(isize).size.value() * 8);

    public func abs(&const self) -> isize {
        if (self < 0) {
            return -self;
        }
        return self;
    }

    public func wrappingAdd(&const self, rhs: isize) -> isize { return self + rhs; }
    public func wrappingSub(&const self, rhs: isize) -> isize { return self - rhs; }
    public func wrappingMul(&const self, rhs: isize) -> isize { return self * rhs; }
}

extend f32 {
    public static comptime const INF: f32 = cast[f32](1.0) / 0.0;
    public static comptime const NEG_INF: f32 = cast[f32](-1.0) / 0.0;
    public static comptime const NAN: f32 = cast[f32](0.0) / 0.0;
    public static comptime const EPSILON: f32 = 1.1920929e-7;
    public static comptime const MIN_POSITIVE: f32 = 1.17549435e-38;
    public static comptime const MAX: f32 = 3.40282347e38;
    public static comptime const MIN: f32 = -3.40282347e38;

    public func toBits(&const self) -> u32 {
        return bitCast[u32](self);
    }

    public static func fromBits(bits: u32) -> f32 {
        return bitCast[f32](bits);
    }

    public func isNan(&const self) -> bool {
        return self != self;
    }

    public func isInfinite(&const self) -> bool {
        return (self.toBits() & 0x7FFFFFFF) == 0x7F800000;
    }

    public func isFinite(&const self) -> bool {
        return (self.toBits() & 0x7F800000) != 0x7F800000;
    }

    public func isNormal(&const self) -> bool {
        const exp = self.toBits() & 0x7F800000;
        return exp != 0 && exp != 0x7F800000;
    }

    public func isSignNegative(&const self) -> bool {
        return (self.toBits() & 0x80000000) != 0;
    }

    public func isSignPositive(&const self) -> bool {
        return !self.isSignNegative();
    }

    public func abs(&const self) -> f32 {
        return f32.fromBits(self.toBits() & 0x7FFFFFFF);
    }

    public func signum(&const self) -> f32 {
        if (self.isNan()) {
            return f32.NAN;
        }
        if (self.isSignNegative()) {
            return -1.0;
        }
        return 1.0;
    }

    public func min(&const self, other: f32) -> f32 {
        if (other.isNan() || self < other) { return self; }
        if (self.isNan()) { return other; }
        return other;
    }

    public func max(&const self, other: f32) -> f32 {
        if (other.isNan() || self > other) { return self; }
        if (self.isNan()) { return other; }
        return other;
    }

    public func clamp(&const self, lo: f32, hi: f32) -> f32 {
        if (self < lo) { return lo; }
        if (self > hi) { return hi; }
        return self;
    }
}

extend f64 {
    public static comptime const INF: f64 = cast[f64](1.0) / 0.0;
    public static comptime const NEG_INF: f64 = cast[f64](-1.0) / 0.0;
    public static comptime const NAN: f64 = cast[f64](0.0) / 0.0;
    public static comptime const EPSILON: f64 = 2.2204460492503131e-16;
    public static comptime const MIN_POSITIVE: f64 = 2.2250738585072014e-308;
    public static comptime const MAX: f64 = 1.7976931348623157e308;
    public static comptime const MIN: f64 = -1.7976931348623157e308;

    public func toBits(&const self) -> u64 {
        return bitCast[u64](self);
    }

    public static func fromBits(bits: u64) -> f64 {
        return bitCast[f64](bits);
    }

    public func isNan(&const self) -> bool {
        return self != self;
    }

    public func isInfinite(&const self) -> bool {
        return (self.toBits() & 0x7FFFFFFFFFFFFFFF) == 0x7FF0000000000000;
    }

    public func isFinite(&const self) -> bool {
        return (self.toBits() & 0x7FF0000000000000) != 0x7FF0000000000000;
    }

    public func isNormal(&const self) -> bool {
        const exp = self.toBits() & 0x7FF0000000000000;
        return exp != 0 && exp != 0x7FF0000000000000;
    }

    public func isSignNegative(&const self) -> bool {
        return (self.toBits() & 0x8000000000000000) != 0;
    }

    public func isSignPositive(&const self) -> bool {
        return !self.isSignNegative();
    }

    public func abs(&const self) -> f64 {
        return f64.fromBits(self.toBits() & 0x7FFFFFFFFFFFFFFF);
    }

    public func signum(&const self) -> f64 {
        if (self.isNan()) {
            return f64.NAN;
        }
        if (self.isSignNegative()) {
            return -1.0;
        }
        return 1.0;
    }

    public func min(&const self, other: f64) -> f64 {
        if (other.isNan() || self < other) { return self; }
        if (self.isNan()) { return other; }
        return other;
    }

    public func max(&const self, other: f64) -> f64 {
        if (other.isNan() || self > other) { return self; }
        if (self.isNan()) { return other; }
        return other;
    }

    public func clamp(&const self, lo: f64, hi: f64) -> f64 {
        if (self < lo) { return lo; }
        if (self > hi) { return hi; }
        return self;
    }
}

extend char {
    public static func fromU32(code: u32) -> optional[char] {
        return __ink_char_from_u32(code);
    }

    public func utf8Len(&const self) -> usize {
        return utf8ScalarByteLen(self);
    }

    public func isAscii(&const self) -> bool {
        return cast[u32](self) <= 0x7F;
    }

    public func isAsciiDigit(&const self) -> bool {
        const c = cast[u32](self);
        return c >= 48 && c <= 57;
    }

    public func isAsciiUppercase(&const self) -> bool {
        const c = cast[u32](self);
        return c >= 65 && c <= 90;
    }

    public func isAsciiLowercase(&const self) -> bool {
        const c = cast[u32](self);
        return c >= 97 && c <= 122;
    }

    public func isAsciiAlphabetic(&const self) -> bool {
        return self.isAsciiUppercase() || self.isAsciiLowercase();
    }

    public func isAsciiAlphanumeric(&const self) -> bool {
        return self.isAsciiAlphabetic() || self.isAsciiDigit();
    }

    public func isAsciiHexDigit(&const self) -> bool {
        const c = cast[u32](self);
        return self.isAsciiDigit() || (c >= 65 && c <= 70) || (c >= 97 && c <= 102);
    }

    public func isAsciiWhitespace(&const self) -> bool {
        const c = cast[u32](self);
        return c == 32 || c == 9 || c == 10 || c == 13 || c == 12 || c == 11;
    }

    public func isAsciiControl(&const self) -> bool {
        const c = cast[u32](self);
        return c <= 0x1F || c == 0x7F;
    }

    public func toAsciiLowercase(&const self) -> char {
        if (self.isAsciiUppercase()) {
            return char.fromU32(cast[u32](self) + 32).value();
        }
        return self;
    }

    public func toAsciiUppercase(&const self) -> char {
        if (self.isAsciiLowercase()) {
            return char.fromU32(cast[u32](self) - 32).value();
        }
        return self;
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
// Array and slice iterators, length, getUnchecked, contains, and utilities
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

    public func isEmpty(&const self) -> bool {
        return N == 0;
    }

    public func asSlice(&const self) -> slice[T] {
        const s: slice[T] = self;
        return s;
    }

    public func asMutSlice(&self) -> mut_slice[T] {
        const s: mut_slice[T] = self;
        return s;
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
    public func isEmpty(&const self) -> bool {
        return self.len() == 0;
    }

    public func get(&const self, i: usize) -> *const T {
        if (i >= self.len()) {
            return nullptr;
        }
        return &self.getUnchecked(i);
    }

    public func first(&const self) -> *const T {
        return self.get(0);
    }

    public func last(&const self) -> *const T {
        const n = self.len();
        if (n == 0) {
            return nullptr;
        }
        return &self.getUnchecked(n - 1);
    }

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
    public func isEmpty(&const self) -> bool {
        return self.len() == 0;
    }

    public func asSlice(&const self) -> slice[T] {
        const s: slice[T] = self;
        return s;
    }

    public func get(&const self, i: usize) -> *const T {
        if (i >= self.len()) {
            return nullptr;
        }
        return &self.getUnchecked(i);
    }

    public func getMut(&const self, i: usize) -> *T {
        if (i >= self.len()) {
            return nullptr;
        }
        return &self.getUnchecked(i);
    }

    public func first(&const self) -> *const T {
        return self.get(0);
    }

    public func firstMut(&const self) -> *T {
        return self.getMut(0);
    }

    public func last(&const self) -> *const T {
        const n = self.len();
        if (n == 0) {
            return nullptr;
        }
        return &self.getUnchecked(n - 1);
    }

    public func lastMut(&const self) -> *T {
        const n = self.len();
        if (n == 0) {
            return nullptr;
        }
        return &self.getUnchecked(n - 1);
    }

    public func getUnchecked(&const self, i: usize) -> &T {
        return __ink_index_unchecked[mut_slice[T], &T](self, i);
    }

    comptime if (isCopyAssignable(T)) ${
        public func fill(&self, value: &const T) -> void {
            const n = self.len();
            for (var i: usize = 0; i < n; i += 1) {
                self.getUnchecked(i) = value;
            }
        }

        public func copyFrom(&self, src: slice[T]) -> void {
            coreAssert(self.len() == src.len());
            const n = self.len();
            for (var i: usize = 0; i < n; i += 1) {
                self.getUnchecked(i) = src.getUnchecked(i);
            }
        }
    }

    comptime if (isMovable(T)) ${
        public func swapAt(&self, a: usize, b: usize) -> void {
            coreAssert(a < self.len() && b < self.len());
            if (a != b) {
                swap(self.getUnchecked(a), self.getUnchecked(b));
            }
        }

        public func reverse(&self) -> void {
            var lo: usize = 0;
            var hi: usize = self.len();
            while (lo + 1 < hi) {
                hi -= 1;
                swap(self.getUnchecked(lo), self.getUnchecked(hi));
                lo += 1;
            }
        }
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

    public func equals(&const self, other: slice[T]) -> bool {
        const n = self.len();
        if (n != other.len()) {
            return false;
        }
        for (var i: usize = 0; i < n; i += 1) {
            if (self.getUnchecked(i) != other.getUnchecked(i)) {
                return false;
            }
        }
        return true;
    }

    public func startsWith(&const self, prefix: slice[T]) -> bool {
        const pn = prefix.len();
        if (pn > self.len()) {
            return false;
        }
        for (var i: usize = 0; i < pn; i += 1) {
            if (self.getUnchecked(i) != prefix.getUnchecked(i)) {
                return false;
            }
        }
        return true;
    }

    public func endsWith(&const self, suffix: slice[T]) -> bool {
        const sn = suffix.len();
        const n = self.len();
        if (sn > n) {
            return false;
        }
        const off = n - sn;
        for (var i: usize = 0; i < sn; i += 1) {
            if (self.getUnchecked(off + i) != suffix.getUnchecked(i)) {
                return false;
            }
        }
        return true;
    }

    public func indexOf(&const self, item: &const T) -> optional[usize] {
        const n = self.len();
        for (var i: usize = 0; i < n; i += 1) {
            if (self.getUnchecked(i) == item) {
                return optional[usize](i);
            }
        }
        return optional[usize]();
    }

    public func rindexOf(&const self, item: &const T) -> optional[usize] {
        var i = self.len();
        while (i > 0) {
            i -= 1;
            if (self.getUnchecked(i) == item) {
                return optional[usize](i);
            }
        }
        return optional[usize]();
    }

    public func countOf(&const self, item: &const T) -> usize {
        var c: usize = 0;
        const n = self.len();
        for (var i: usize = 0; i < n; i += 1) {
            if (self.getUnchecked(i) == item) {
                c += 1;
            }
        }
        return c;
    }
}

template[T: type] where (hasEq(T))
extend mut_slice[T] {
    public func __contains__(&const self, item: &const T) -> bool {
        const s: slice[T] = self;
        return s.__contains__(item);
    }

    public func equals(&const self, other: slice[T]) -> bool {
        const s: slice[T] = self;
        return s.equals(other);
    }

    public func indexOf(&const self, item: &const T) -> optional[usize] {
        const s: slice[T] = self;
        return s.indexOf(item);
    }
}

template[T: type] where (hasLt(T))
extend slice[T] {
    public func binarySearch(&const self, target: &const T) -> Result[usize, usize] {
        var lo: usize = 0;
        var hi: usize = self.len();
        while (lo < hi) {
            const mid = lo + ((hi - lo) >> 1);
            if (self.getUnchecked(mid) < target) {
                lo = mid + 1;
            } elif (target < self.getUnchecked(mid)) {
                hi = mid;
            } else {
                return Result[usize, usize].ok(mid);
            }
        }
        return Result[usize, usize].err(lo);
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
// String extensions, CharIterator, CharIndicesIterator, UTF-8, and CString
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

public struct CharIndicesIterator {
    private var view: slice[u8];
    private var offset: usize;

    func __construct__(&self, view: slice[u8], offset: usize) -> void {
        self.view = view;
        self.offset = offset;
    }

    public func __iter__(&const self) -> std.core.CharIndicesIterator {
        return std.core.CharIndicesIterator(self.view, self.offset);
    }

    public func __next__(&self) -> optional[tuple[usize, char]] {
        const start = self.offset;
        const decoded = decodeUtf8Scalar(self.view, self.offset);
        if (!decoded.hasValue()) {
            self.offset = self.view.len();
            return optional[tuple[usize, char]]();
        }
        const (cp, step) = decoded.value();
        self.offset += step;
        const ch = char.fromU32(cp);
        if (!ch.hasValue()) {
            return optional[tuple[usize, char]]();
        }
        return optional[tuple[usize, char]]((start, ch.value()));
    }
}

public func fromUtf8(bytes: slice[u8]) -> Result[string, Utf8Error] {
    const bad = findInvalidUtf8Byte(bytes);
    if (bad.hasValue()) {
        return Result[string, Utf8Error].err(Utf8Error(bad.value()));
    }
    return Result[string, Utf8Error].ok(__ink_string_from_utf8(bytes));
}

public func fromUtf8Lossy(bytes: slice[u8]) -> string {
    const bad = findInvalidUtf8Byte(bytes);
    if (!bad.hasValue()) {
        return __ink_string_from_utf8(bytes);
    }
    const n = bytes.len();
    var cap = n + 16;
    var out = allocBuffer[u8](cap);
    var outLen: usize = 0;
    var pos: usize = 0;
    while (pos < n) {
        const decoded = decodeUtf8Scalar(bytes, pos);
        if (decoded.hasValue()) {
            const (_, step) = decoded.value();
            if (outLen + step > cap) {
                const newCap = (outLen + step) * 2;
                const next = allocBuffer[u8](newCap);
                for (var k: usize = 0; k < outLen; k += 1) {
                    _ = new[next.asMutPtr().add(cast[isize](k))] u8(out[k]);
                }
                freeBuffer[u8](out);
                out = next;
                cap = newCap;
            }
            for (var k: usize = 0; k < step; k += 1) {
                _ = new[out.asMutPtr().add(cast[isize](outLen + k))] u8(bytes[pos + k]);
            }
            outLen += step;
            pos += step;
        } else {
            // Replacement character U+FFFD (EF BF BD).
            if (outLen + 3 > cap) {
                const newCap = (outLen + 3) * 2;
                const next = allocBuffer[u8](newCap);
                for (var k: usize = 0; k < outLen; k += 1) {
                    _ = new[next.asMutPtr().add(cast[isize](k))] u8(out[k]);
                }
                freeBuffer[u8](out);
                out = next;
                cap = newCap;
            }
            _ = new[out.asMutPtr().add(cast[isize](outLen))] u8(0xEF);
            _ = new[out.asMutPtr().add(cast[isize](outLen + 1))] u8(0xBF);
            _ = new[out.asMutPtr().add(cast[isize](outLen + 2))] u8(0xBD);
            outLen += 3;
            pos += 1;
        }
    }
    const view: slice[u8] = out;
    const result = __ink_string_from_utf8(view[0..outLen]);
    freeBuffer[u8](out);
    return result;
}

private func isAsciiWsByte(b: u8) -> bool {
    return b == 32 || b == 9 || b == 10 || b == 13 || b == 12 || b == 11;
}

extend string {
    public func isEmpty(&const self) -> bool {
        return self.len() == 0;
    }

    public func subslice(&const self, range: Range[usize]) -> slice[u8] {
        return self.bytes()[range.start..range.end];
    }

    public func isCharBoundary(&const self, index: usize) -> bool {
        return isUtf8Boundary(self.bytes(), index);
    }

    public func sliceUtf8(&const self, start: usize, end: usize) -> Result[string, Utf8Error] {
        const b = self.bytes();
        const n = b.len();
        if (start > end || end > n) {
            return Result[string, Utf8Error].err(Utf8Error(if (start > n) n else end));
        }
        if (!isUtf8Boundary(b, start)) {
            return Result[string, Utf8Error].err(Utf8Error(start));
        }
        if (!isUtf8Boundary(b, end)) {
            return Result[string, Utf8Error].err(Utf8Error(end));
        }
        return Result[string, Utf8Error].ok(__ink_string_from_utf8(b[start..end]));
    }

    public func chars(&const self) -> std.core.CharIterator {
        return std.core.CharIterator(self.bytes(), 0);
    }

    public func charIndices(&const self) -> std.core.CharIndicesIterator {
        return std.core.CharIndicesIterator(self.bytes(), 0);
    }

    public func charCount(&const self) -> usize {
        var count: usize = 0;
        for (ch in self.chars()) {
            _ = ch;
            count += 1;
        }
        return count;
    }

    public func startsWith(&const self, prefix: &const string) -> bool {
        return self.bytes().startsWith(prefix.bytes());
    }

    public func endsWith(&const self, suffix: &const string) -> bool {
        return self.bytes().endsWith(suffix.bytes());
    }

    public func contains(&const self, needleStr: &const string) -> bool {
        return self.find(needleStr).hasValue();
    }

    public func find(&const self, needleStr: &const string) -> optional[usize] {
        const needle = needleStr.bytes();
        const nLen = needle.len();
        if (nLen == 0) {
            return optional[usize](0);
        }
        const hay = self.bytes();
        const hLen = hay.len();
        if (nLen > hLen) {
            return optional[usize]();
        }
        const firstByte = needle[0];
        const limit = hLen - nLen;
        for (var i: usize = 0; i <= limit; i += 1) {
            if (hay[i] != firstByte) {
                continue;
            }
            var matched = true;
            for (var j: usize = 1; j < nLen; j += 1) {
                if (hay[i + j] != needle[j]) {
                    matched = false;
                    break;
                }
            }
            if (matched) {
                return optional[usize](i);
            }
        }
        return optional[usize]();
    }

    public func rfind(&const self, needleStr: &const string) -> optional[usize] {
        const needle = needleStr.bytes();
        const nLen = needle.len();
        const hay = self.bytes();
        const hLen = hay.len();
        if (nLen == 0) {
            return optional[usize](hLen);
        }
        if (nLen > hLen) {
            return optional[usize]();
        }
        var i: usize = hLen - nLen + 1;
        const firstByte = needle[0];
        while (i > 0) {
            i -= 1;
            if (hay[i] != firstByte) {
                continue;
            }
            var matched = true;
            for (var j: usize = 1; j < nLen; j += 1) {
                if (hay[i + j] != needle[j]) {
                    matched = false;
                    break;
                }
            }
            if (matched) {
                return optional[usize](i);
            }
        }
        return optional[usize]();
    }

    public func findChar(&const self, target: char) -> optional[usize] {
        for (pair in self.charIndices()) {
            const (idx, ch) = pair;
            if (ch == target) {
                return optional[usize](idx);
            }
        }
        return optional[usize]();
    }

    public func trimStart(&const self) -> string {
        const b = self.bytes();
        const n = b.len();
        var start: usize = 0;
        while (start < n && isAsciiWsByte(b[start])) {
            start += 1;
        }
        if (start == 0) {
            return self;
        }
        return __ink_string_from_utf8(b[start..n]);
    }

    public func trimEnd(&const self) -> string {
        const b = self.bytes();
        var end: usize = b.len();
        while (end > 0 && isAsciiWsByte(b[end - 1])) {
            end -= 1;
        }
        if (end == b.len()) {
            return self;
        }
        return __ink_string_from_utf8(b[0..end]);
    }

    public func trim(&const self) -> string {
        const b = self.bytes();
        const n = b.len();
        var start: usize = 0;
        while (start < n && isAsciiWsByte(b[start])) {
            start += 1;
        }
        var end: usize = n;
        while (end > start && isAsciiWsByte(b[end - 1])) {
            end -= 1;
        }
        if (start == 0 && end == n) {
            return self;
        }
        return __ink_string_from_utf8(b[start..end]);
    }

    public func toAsciiLower(&const self) -> string {
        const b = self.bytes();
        const n = b.len();
        if (n == 0) {
            return "";
        }
        const buf = allocBuffer[u8](n);
        const dst = buf.asMutPtr();
        for (var i: usize = 0; i < n; i += 1) {
            var c = b[i];
            if (c >= 65 && c <= 90) {
                c = c + 32;
            }
            _ = new[dst.add(cast[isize](i))] u8(c);
        }
        const view: slice[u8] = buf;
        const out = __ink_string_from_utf8(view);
        freeBuffer[u8](buf);
        return out;
    }

    public func toAsciiUpper(&const self) -> string {
        const b = self.bytes();
        const n = b.len();
        if (n == 0) {
            return "";
        }
        const buf = allocBuffer[u8](n);
        const dst = buf.asMutPtr();
        for (var i: usize = 0; i < n; i += 1) {
            var c = b[i];
            if (c >= 97 && c <= 122) {
                c = c - 32;
            }
            _ = new[dst.add(cast[isize](i))] u8(c);
        }
        const view: slice[u8] = buf;
        const out = __ink_string_from_utf8(view);
        freeBuffer[u8](buf);
        return out;
    }

    public func eqIgnoreAsciiCase(&const self, other: &const string) -> bool {
        const a = self.bytes();
        const b = other.bytes();
        const n = a.len();
        if (n != b.len()) {
            return false;
        }
        for (var i: usize = 0; i < n; i += 1) {
            var ca = a[i];
            var cb = b[i];
            if (ca >= 65 && ca <= 90) { ca += 32; }
            if (cb >= 65 && cb <= 90) { cb += 32; }
            if (ca != cb) {
                return false;
            }
        }
        return true;
    }

    public func repeat(&const self, times: usize) -> string {
        const b = self.bytes();
        const n = b.len();
        if (times == 0 || n == 0) {
            return "";
        }
        if (times == 1) {
            return self;
        }
        const total = n * times;
        const buf = allocBuffer[u8](total);
        const dst = buf.asMutPtr();
        for (var t: usize = 0; t < times; t += 1) {
            const base = t * n;
            for (var i: usize = 0; i < n; i += 1) {
                _ = new[dst.add(cast[isize](base + i))] u8(b[i]);
            }
        }
        const view: slice[u8] = buf;
        const out = __ink_string_from_utf8(view);
        freeBuffer[u8](buf);
        return out;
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
        return self.find(item).hasValue();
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

    public func len(&const self) -> usize {
        if (self.buffer.len() == 0) {
            return 0;
        }
        return self.buffer.len() - 1;
    }

    public func asBytes(&const self) -> slice[u8] {
        const n = self.len();
        if (n == 0) {
            return slice[u8].fromRawParts(nullptr, 0);
        }
        return slice[u8].fromRawParts(self.buffer.asPtr(), n);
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
