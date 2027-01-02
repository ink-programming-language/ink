from std.core.util import StringMaxLen, decodeUtf8Scalar, encodeUtf8Scalar, findInvalidUtf8Byte, formatSignedDecimalBytes, formatUnsignedDecimalBytes, isUtf8Boundary, nextUnicodeScalarCode, utf8MaximalSubpartLen, utf8ScalarByteLen;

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

template[T: type]
func __ink_count_ones(v: T) -> u32 {}

template[T: type]
func __ink_leading_zeros(v: T) -> u32 {}

template[T: type]
func __ink_trailing_zeros(v: T) -> u32 {}

template[T: type]
func __ink_swap_bytes(v: T) -> T {}

template[T: type]
func __ink_rotate_left(v: T, n: u32) -> T {}

template[T: type]
func __ink_rotate_right(v: T, n: u32) -> T {}

template[T: type]
func __ink_overflow_add(a: T, b: T) -> tuple[T, bool] {}

template[T: type]
func __ink_overflow_sub(a: T, b: T) -> tuple[T, bool] {}

template[T: type]
func __ink_overflow_mul(a: T, b: T) -> tuple[T, bool] {}

func __ink_is_comptime() -> bool {}

public func isComptime() -> bool {
    return __ink_is_comptime();
}

// ============================================================================
// Runtime trap and raw memory C imports (single canonical owner in std.core)
// ============================================================================

#[abi("C"), linkImport("__ink_trap"), noreturn]
private func rtCoreTrap(code: u32) -> void;

#[abi("C"), linkImport("__ink_panic"), noreturn]
private func rtCorePanic(msgPtr: *const u8, msgLen: usize, filePtr: *const u8, fileLen: usize, line: u32) -> void;

#[noreturn]
private func corePanic(msg: &const string) -> void {
    const b = msg.bytes();
    rtCorePanic(b.asPtr(), b.len(), nullptr, 0, 0);
}

#[abi("C"), linkImport("__ink_mem_copy")]
private func rtCoreMemCopy(dst: *u8, src: *const u8, len: usize) -> void;

#[abi("C"), linkImport("__ink_mem_move")]
private func rtCoreMemMove(dst: *u8, src: *const u8, len: usize) -> void;

#[abi("C"), linkImport("__ink_mem_set")]
private func rtCoreMemSet(dst: *u8, value: u8, len: usize) -> void;

#[abi("C"), linkImport("__ink_mem_cmp")]
private func rtCoreMemCmp(a: *const u8, b: *const u8, len: usize) -> i32;

public comptime const TrapBoundsCheck: u32 = 2;
public comptime const TrapCapacityOverflow: u32 = 8;
public comptime const TrapOutOfMemory: u32 = 9;
public comptime const TrapAlignmentViolation: u32 = 10;
public comptime const TrapContractAssertion: u32 = 11;
public comptime const TrapPanic: u32 = 13;

#[noreturn]
public func trapWithCode(code: u32) -> void {
    rtCoreTrap(code);
}

#[noreturn]
public func trapBoundsCheck() -> void {
    rtCoreTrap(TrapBoundsCheck);
}

#[noreturn]
public func trapCapacityOverflow() -> void {
    rtCoreTrap(TrapCapacityOverflow);
}

#[noreturn]
public func trapContractAssertion() -> void {
    rtCoreTrap(TrapContractAssertion);
}

public func coreAssert(cond: bool) -> void {
    if (!cond) {
        rtCoreTrap(TrapContractAssertion);
    }
}

// ============================================================================
// Foundational type layout, raw memory, and interior mutability primitives
// ============================================================================

template[T: type]
public comptime func sizeOf() -> usize {
    return typeInfo(T).size.value();
}

template[T: type]
public comptime func alignOf() -> usize {
    return typeInfo(T).align.value();
}

template[T: type] where (isUnmanaged(T))
public func copyNonOverlapping(dst: *T, src: *const T, count: usize) -> void {
    if (count == 0) {
        return;
    }
    comptime const elemSize: usize = typeInfo(T).size.value();
    if (elemSize == 0) {
        return;
    }
    if (__ink_is_comptime()) {
        comptime if (isCopyConstructible(T)) ${
            for (var i: usize = 0; i < count; i += 1) {
                _ = new[dst.add(cast[isize](i))] T(*src.add(cast[isize](i)));
            }
            return;
        } else ${
            trapContractAssertion();
        }
    }
    const bytesOpt = count.checkedMul(elemSize);
    if (!bytesOpt.hasValue() || bytesOpt.value() > cast[usize](isize.MAX)) {
        trapCapacityOverflow();
    }
    rtCoreMemCopy(ptrCast[*u8](dst), ptrCast[*const u8](src), bytesOpt.value());
}

template[T: type] where (isUnmanaged(T))
public func copyOverlapping(dst: *T, src: *const T, count: usize) -> void {
    if (count == 0) {
        return;
    }
    comptime const elemSize: usize = typeInfo(T).size.value();
    if (elemSize == 0) {
        return;
    }
    if (__ink_is_comptime()) {
        comptime if (isCopyConstructible(T)) ${
            const tmp = allocBuffer[T](count);
            const tmpBase = tmp.asMutPtr();
            for (var i: usize = 0; i < count; i += 1) {
                _ = new[tmpBase.add(cast[isize](i))] T(*src.add(cast[isize](i)));
            }
            for (var i: usize = 0; i < count; i += 1) {
                _ = new[dst.add(cast[isize](i))] T(*tmpBase.add(cast[isize](i)));
            }
            freeBuffer[T](tmp);
            return;
        } else ${
            trapContractAssertion();
        }
    }
    const bytesOpt = count.checkedMul(elemSize);
    if (!bytesOpt.hasValue() || bytesOpt.value() > cast[usize](isize.MAX)) {
        trapCapacityOverflow();
    }
    rtCoreMemMove(ptrCast[*u8](dst), ptrCast[*const u8](src), bytesOpt.value());
}

public func writeBytes(dst: *u8, value: u8, count: usize) -> void {
    if (count == 0) {
        return;
    }
    if (__ink_is_comptime()) {
        for (var i: usize = 0; i < count; i += 1) {
            _ = new[dst.add(cast[isize](i))] u8(value);
        }
        return;
    }
    rtCoreMemSet(dst, value, count);
}

public func compareBytes(a: *const u8, b: *const u8, count: usize) -> i32 {
    if (count == 0) {
        return 0;
    }
    if (__ink_is_comptime()) {
        for (var i: usize = 0; i < count; i += 1) {
            const av = *a.add(cast[isize](i));
            const bv = *b.add(cast[isize](i));
            if (av != bv) {
                return if (av < bv) -1 else 1;
            }
        }
        return 0;
    }
    return rtCoreMemCmp(a, b, count);
}

// ============================================================================
// Foundational protocols, Ordering, Error, Result, MaybeUninit, ManuallyDrop, Cell
// ============================================================================

public enum Ordering {
    case Less = -1, Equal = 0, Greater = 1;
}

extend Ordering {
    public func reverse(&const self) -> Ordering {
        switch (self) {
            case Ordering.Less: { return Ordering.Greater; }
            case Ordering.Equal: { return Ordering.Equal; }
            case Ordering.Greater: { return Ordering.Less; }
        }
    }

    public func isLt(&const self) -> bool { return self == Ordering.Less; }
    public func isEq(&const self) -> bool { return self == Ordering.Equal; }
    public func isGt(&const self) -> bool { return self == Ordering.Greater; }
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
    coreAssert(!(hi < lo));
    if (v < lo) {
        return move(lo);
    }
    if (hi < v) {
        return move(hi);
    }
    return move(v);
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

public interface Error {
    func message(&const self) -> string;
    func code(&const self) -> i32;
}

public struct SimpleError : Error, Display, Debug {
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

    public func formatTo(&const self, out: &TextSink) -> void {
        out.writeStr(self.msg);
    }

    public func debugTo(&const self, out: &TextSink) -> void {
        out.writeStr("SimpleError(code=");
        out.writeStr(self.errCode.toString());
        out.writeStr(", msg=\"");
        out.writeStr(self.msg);
        out.writeStr("\")");
    }

    public func __eq__(&const self, other: &const Self) -> bool {
        return self.errCode == other.errCode && self.msg == other.msg;
    }
}

public struct Utf8Error : Error, Display, Debug {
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

    public func formatTo(&const self, out: &TextSink) -> void {
        out.writeStr(self.message());
    }

    public func debugTo(&const self, out: &TextSink) -> void {
        out.writeStr("Utf8Error(validUpTo=");
        out.writeStr(self.validUpTo.toString());
        out.writeStr(")");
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

private struct ManuallyDropUninitTag {}

template[T: type]
#[noncopyable]
public struct ManuallyDrop {
    private var storage: UninitStorage[T];

    private func __construct__(&self, _: ManuallyDropUninitTag) -> void {
        self.storage = UninitStorage[T]();
    }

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

    template[Args: type...]
    public static func emplace(forward args: Args...) -> Self {
        var out = Self(ManuallyDropUninitTag());
        _ = new[std.builtin.addrOf(out.storage.item)] T(forward(args)...);
        return out;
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

private comptime func validateZeroable(T: type) -> void {
    const info = typeInfo(T);
    if (T == RuntimeTypeInfo || T == RuntimeFieldInfo || T == RuntimeMethodInfo || T == RuntimeVariantInfo || T == RuntimeTagInfo) {
        compileError("zeroed() cannot construct a non-null runtime reflection handle");
    }
    if (info.kind == TypeKind.Ref || info.kind == TypeKind.ConstRef || info.kind == TypeKind.Interface || info.kind == TypeKind.Void || info.kind == TypeKind.Opaque || info.kind == TypeKind.MetaType || info.kind == TypeKind.Code) {
        compileError("zeroed() cannot construct a reference, interface, or non-value type");
    }
    if (info.kind == TypeKind.Enum) {
        var hasZeroDisc = false;
        for (var i: usize = 0; i < info.variants.len(); i += 1) {
            const v = info.variants[i];
            if ((v.discriminant.isSigned && v.discriminant.signedVal == 0) || (!v.discriminant.isSigned && v.discriminant.unsignedVal == 0)) {
                hasZeroDisc = true;
            }
        }
        if (!hasZeroDisc) {
            compileError("zeroed() cannot construct an enum type without a 0 discriminant");
        }
        return;
    }
    if (info.kind == TypeKind.Array) {
        validateZeroable(info.elemType.value());
        return;
    }
    if (info.kind == TypeKind.Tuple) {
        for (var i: usize = 0; i < info.tupleElems.len(); i += 1) {
            validateZeroable(info.tupleElems[i]);
        }
        return;
    }
    if (info.kind == TypeKind.Struct || info.kind == TypeKind.Class) {
        for (var i: usize = 0; i < info.fields.len(); i += 1) {
            validateZeroable(info.fields[i].fieldType);
        }
    }
}

template[T: type] where (isUnmanaged(T))
public func zeroed() -> T {
    comptime {
        validateZeroable(T);
    }
    var slot = MaybeUninit[T].uninit();
    comptime const elemSize: usize = typeInfo(T).size.value();
    if (elemSize > 0) {
        writeBytes(ptrCast[*u8](slot.asMutPtr()), 0, elemSize);
    }
    return move(slot).assumeInit();
}

template[T: type] where (isMovable(T))
public func replace(dst: &T, src: T) -> T {
    var old = move(src);
    swap(dst, old);
    return old;
}

template[T: type] where (isMovable(T))
public func forget(value: T) -> void {
    const _ = ManuallyDrop[T](move(value));
}

// Single-threaded interior-mutable cell (safe replacement for ad-hoc mutable wrappers).
template[T: type] where (isMovable(T))
#[noncopyable]
public struct Cell {
    #[mutable]
    private var value: T;

    public func __construct__(&self, value: T) -> void {
        self.value = move(value);
    }

    comptime if (isCopyConstructible(T)) ${
        public func get(&const self) -> T {
            return self.value;
        }
    }

    #[allow(manual_move)]
    public func set(&const self, value: T) -> void {
        comptime if (isMoveAssignable(T)) ${
            var next = move(value);
            swap(self.value, next);
        } else ${
            const p = std.builtin.addrOf(self.value);
            comptime if (!isUnmanaged(T)) ${
                p->__deinit__();
            }
            _ = new[p] T(move(value));
        }
    }

    #[allow(manual_move)]
    public func replace(&const self, value: T) -> T {
        comptime if (isMoveAssignable(T)) ${
            var old = move(value);
            swap(self.value, old);
            return old;
        } else ${
            const p = std.builtin.addrOf(self.value);
            var old = move(*p);
            _ = new[p] T(move(value));
            return move(old);
        }
    }

    public func getMut(&self) -> &T {
        return self.value;
    }

    public func asPtr(&const self) -> *T {
        return std.builtin.addrOf(self.value);
    }

    public func swap(&const self, other: &const Self) -> void {
        if (std.builtin.addrOf(self) == std.builtin.addrOf(other)) {
            return;
        }
        swap(self.value, other.value);
    }

    comptime if (isCopyConstructible(T) && !typeInfo(T).isComptimeOnly) ${
        public func update(&const self, f: func(T) -> T) -> void {
            self.set(f(self.get()));
        }
    }

    public func intoInner(self) -> T {
        return move(self).value;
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
        #[inline("always")]
        public static func ok(value: T) -> Self {
            var r = Self();
            _ = new[std.builtin.addrOf(r.storage.okVal)] T(move(value));
            r.state = 1;
            return r;
        }

        #[allow(manual_move)]
        #[inline("always")]
        public func take(&self) -> T {
            _ = checkCast[*T](self.asMutPtr());
            comptime if (isUnmanaged(ResultStorage[T, E])) ${
                const result = self.storage.okVal;
                self.state = 0;
                return result;
            } else ${
                const slot = std.builtin.addrOf(self.storage);
                const result = move(*slot).okVal;
                _ = new[slot] ResultStorage[T, E]();
                self.state = 0;
                return move(result);
            }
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

        public func intoOk(self) -> T {
            var owned = move(self);
            return owned.take();
        }

        public func expect(self, msg: &const string) -> T {
            var owned = move(self);
            if (owned.state != 1) {
                corePanic(msg);
            }
            return owned.take();
        }
    }

    comptime if (isCopyConstructible(T)) ${
        public func copiedOr(&const self, fallback: &const T) -> T {
            if (self.state == 1) {
                return self.storage.okVal;
            }
            return fallback;
        }
    }

    comptime if (isMovable(E)) ${
        #[inline("always")]
        public static func err(error: E) -> Self {
            var r = Self();
            _ = new[std.builtin.addrOf(r.storage.errVal)] E(move(error));
            r.state = 2;
            return r;
        }

        #[allow(manual_move)]
        #[inline("always")]
        public func takeError(&self) -> E {
            _ = checkCast[*E](self.asErrMutPtr());
            comptime if (isUnmanaged(ResultStorage[T, E])) ${
                const result = self.storage.errVal;
                self.state = 0;
                return result;
            } else ${
                const slot = std.builtin.addrOf(self.storage);
                const result = move(*slot).errVal;
                _ = new[slot] ResultStorage[T, E]();
                self.state = 0;
                return move(result);
            }
        }

        public func errOpt(self) -> optional[E] {
            var owned = move(self);
            if (owned.state == 2) {
                return optional[E](owned.takeError());
            }
            return optional[E]();
        }

        public func intoErr(self) -> E {
            var owned = move(self);
            return owned.takeError();
        }

        public func expectErr(self, msg: &const string) -> E {
            var owned = move(self);
            if (owned.state != 2) {
                corePanic(msg);
            }
            return owned.takeError();
        }
    }

    comptime if (isMovable(T) && isMovable(E)) ${
        public func or(self, fallback: Self) -> Self {
            if (self.state == 1) {
                return move(self);
            }
            return move(fallback);
        }

        comptime if (!typeInfo(T).isComptimeOnly && !typeInfo(E).isComptimeOnly) ${
            public func inspect(self, f: func(&const T) -> void) -> Self {
                if (self.state == 1) {
                    f(self.storage.okVal);
                }
                return move(self);
            }

            public func inspectErr(self, f: func(&const E) -> void) -> Self {
                if (self.state == 2) {
                    f(self.storage.errVal);
                }
                return move(self);
            }
        }
    }

    comptime if (hasEq(T)) ${
        public func contains(&const self, target: &const T) -> bool {
            return self.state == 1 && self.storage.okVal == target;
        }
    }

    comptime if (hasEq(E)) ${
        public func containsErr(&const self, target: &const E) -> bool {
            return self.state == 2 && self.storage.errVal == target;
        }
    }

    #[inline("always")]
    public func isOk(&const self) -> bool {
        return self.state == 1;
    }

    #[inline("always")]
    public func isErr(&const self) -> bool {
        return self.state == 2;
    }

    #[inline("always")]
    public func asPtr(&const self) -> *const T {
        if (self.state == 1) {
            return std.builtin.addrOf(self.storage.okVal);
        }
        return nullptr;
    }

    #[inline("always")]
    public func asMutPtr(&self) -> *T {
        if (self.state == 1) {
            return std.builtin.addrOf(self.storage.okVal);
        }
        return nullptr;
    }

    #[inline("always")]
    public func asErrPtr(&const self) -> *const E {
        if (self.state == 2) {
            return std.builtin.addrOf(self.storage.errVal);
        }
        return nullptr;
    }

    #[inline("always")]
    public func asErrMutPtr(&self) -> *E {
        if (self.state == 2) {
            return std.builtin.addrOf(self.storage.errVal);
        }
        return nullptr;
    }

    #[inline("always")]
    public func value(&const self) -> &const T {
        return *checkCast[*const T](self.asPtr());
    }

    #[inline("always")]
    public func valueMut(&self) -> &T {
        return *checkCast[*T](self.asMutPtr());
    }

    #[inline("always")]
    public func error(&const self) -> &const E {
        return *checkCast[*const E](self.asErrPtr());
    }

    #[inline("always")]
    public func errorMut(&self) -> &E {
        return *checkCast[*E](self.asErrMutPtr());
    }

    private func reset(&self) -> void {
        if (self.state == 1) {
            comptime if (!isUnmanaged(T)) ${
                self.storage.okVal.__deinit__();
                _ = new[&self.storage.empty] u8(0);
            }
            self.state = 0;
        } elif (self.state == 2) {
            comptime if (!isUnmanaged(E)) ${
                self.storage.errVal.__deinit__();
                _ = new[&self.storage.empty] u8(0);
            }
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

    template[U: type] where (isMovable(T) && isMovable(U) && isMovable(E) && !typeInfo(T).isComptimeOnly && !typeInfo(E).isComptimeOnly && !typeInfo(U).isComptimeOnly)
    public func andThen(self, f: func(T) -> Result[U, E]) -> Result[U, E] {
        var owned = move(self);
        if (owned.state == 1) {
            return f(owned.take());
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

    template[F: type] where (isMovable(T) && isMovable(E) && isMovable(F) && !typeInfo(T).isComptimeOnly && !typeInfo(E).isComptimeOnly && !typeInfo(F).isComptimeOnly)
    public func orElse(self, f: func(E) -> Result[T, F]) -> Result[T, F] {
        var owned = move(self);
        if (owned.state == 1) {
            return Result[T, F].ok(owned.take());
        }
        return f(owned.takeError());
    }

    template[U: type] where (isMovable(T) && isMovable(U) && !typeInfo(T).isComptimeOnly && !typeInfo(U).isComptimeOnly)
    public func mapOr(self, fallback: U, f: func(T) -> U) -> U {
        var owned = move(self);
        if (owned.state == 1) {
            return f(owned.take());
        }
        return move(fallback);
    }

    template[U: type] where (isMovable(T) && isMovable(E) && isMovable(U) && !typeInfo(T).isComptimeOnly && !typeInfo(E).isComptimeOnly && !typeInfo(U).isComptimeOnly)
    public func mapOrElse(self, fallbackFn: func(E) -> U, f: func(T) -> U) -> U {
        var owned = move(self);
        if (owned.state == 1) {
            return f(owned.take());
        }
        return fallbackFn(owned.takeError());
    }

    comptime if (!(isUnmanaged(ResultStorage[T, E]) && isCopyAssignable(T) && isCopyAssignable(E) && isMoveAssignable(T) && isMoveAssignable(E))) ${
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

            public func __assign__(&self, other: &const Self) -> void {
                if (std.builtin.addrOf(self) == std.builtin.addrOf(other)) {
                    return;
                }
                if (other.state == 1) {
                    comptime if (isMovable(T)) ${
                        var tmp: T = other.storage.okVal;
                        self.reset();
                        _ = new[std.builtin.addrOf(self.storage.okVal)] T(move(tmp));
                        self.state = 1;
                    } else ${
                        self.reset();
                        _ = new[std.builtin.addrOf(self.storage.okVal)] T(other.storage.okVal);
                        self.state = 1;
                    }
                } elif (other.state == 2) {
                    comptime if (isMovable(E)) ${
                        var tmp: E = other.storage.errVal;
                        self.reset();
                        _ = new[std.builtin.addrOf(self.storage.errVal)] E(move(tmp));
                        self.state = 2;
                    } else ${
                        self.reset();
                        _ = new[std.builtin.addrOf(self.storage.errVal)] E(other.storage.errVal);
                        self.state = 2;
                    }
                } else {
                    self.reset();
                }
            }
        }

        comptime if (isMovable(T) && isMovable(E)) ${
            public func __move_assign__(&self, other: &Self) -> void {
                if (std.builtin.addrOf(self) == std.builtin.addrOf(other)) {
                    return;
                }
                if (other.state == 1) {
                    var tmp = other.take();
                    self.reset();
                    _ = new[std.builtin.addrOf(self.storage.okVal)] T(move(tmp));
                    self.state = 1;
                } elif (other.state == 2) {
                    var tmp = other.takeError();
                    self.reset();
                    _ = new[std.builtin.addrOf(self.storage.errVal)] E(move(tmp));
                    self.state = 2;
                } else {
                    self.reset();
                }
            }
        }

        public func __deinit__(&self) -> void {
            self.reset();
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
}

template[T: type] where (!typeInfo(T).isComptimeOnly)
extend optional[T] {
    public func expect(&const self, msg: &const string) -> &const T {
        if (!self.hasValue()) {
            corePanic(msg);
        }
        return self.value();
    }

    public func expectMut(&self, msg: &const string) -> &T {
        if (!self.hasValue()) {
            corePanic(msg);
        }
        return self.valueMut();
    }

    comptime if (isMovable(T)) ${
        public func valueOrElse(self, f: func() -> T) -> T {
            var owned = move(self);
            if (owned.hasValue()) {
                return owned.take();
            }
            return f();
        }

        public func orElse(self, f: func() -> optional[T]) -> optional[T] {
            if (self.hasValue()) {
                return move(self);
            }
            return f();
        }

        public func getOrInsertWith(&self, f: func() -> T) -> &T {
            if (!self.hasValue()) {
                return self.insert(f());
            }
            return self.valueMut();
        }

        public func inspect(self, f: func(&const T) -> void) -> Self {
            if (self.hasValue()) {
                f(self.value());
            }
            return move(self);
        }

        template[E: type] where (isMovable(E) && !typeInfo(E).isComptimeOnly)
        public func okOr(self, err: E) -> Result[T, E] {
            var owned = move(self);
            if (owned.hasValue()) {
                return Result[T, E].ok(owned.take());
            }
            return Result[T, E].err(move(err));
        }

        template[E: type] where (isMovable(E) && !typeInfo(E).isComptimeOnly)
        public func okOrElse(self, errFn: func() -> E) -> Result[T, E] {
            var owned = move(self);
            if (owned.hasValue()) {
                return Result[T, E].ok(owned.take());
            }
            return Result[T, E].err(errFn());
        }

        template[U: type] where (isMovable(U) && !typeInfo(U).isComptimeOnly)
        public func zip(self, other: optional[U]) -> optional[tuple[T, U]] {
            var lhs = move(self);
            var rhs = move(other);
            if (lhs.hasValue() && rhs.hasValue()) {
                return optional[tuple[T, U]]((lhs.take(), rhs.take()));
            }
            return optional[tuple[T, U]]();
        }

        template[U: type] where (isMovable(U) && !typeInfo(U).isComptimeOnly)
        public func mapOwned(self, f: func(T) -> U) -> optional[U] {
            var owned = move(self);
            if (owned.hasValue()) {
                return optional[U](f(owned.take()));
            }
            return optional[U]();
        }

        template[U: type] where (isMovable(U) && !typeInfo(U).isComptimeOnly)
        public func andThenOwned(self, f: func(T) -> optional[U]) -> optional[U] {
            var owned = move(self);
            if (owned.hasValue()) {
                return f(owned.take());
            }
            return optional[U]();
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
    public func mapOr(&const self, fallback: U, f: func(&const T) -> U) -> U {
        if (self.hasValue()) {
            return f(self.value());
        }
        return move(fallback);
    }

    template[U: type] where (isMovable(U) && !typeInfo(U).isComptimeOnly)
    public func mapOrElse(&const self, fallbackFn: func() -> U, f: func(&const T) -> U) -> U {
        if (self.hasValue()) {
            return f(self.value());
        }
        return fallbackFn();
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
// Numerics and char extensions (comptime-generated full method matrix)
// ============================================================================

comptime for (T in (i8, i16, i32, i64, isize)) ${
    extend T {
        public static comptime const BITS: u32 = cast[u32](typeInfo(T).size.value() * 8);
        public static comptime const MAX: T = (comptime if (T == i8) cast[T](127) elif (T == i16) cast[T](32767) elif (T == i32) cast[T](2147483647) elif (T == i64) cast[T](9223372036854775807) else cast[T]((~cast[usize](0)) >> 1));
        public static comptime const MIN: T = -T.MAX - 1;

        #[inline("always")]
        public func abs(&const self) -> T {
            if (self < 0) {
                return -self;
            }
            return self;
        }

        #[inline("always")]
        public func checkedAbs(&const self) -> optional[T] {
            if (self == T.MIN) {
                return optional[T]();
            }
            return optional[T](if (self < 0) -self else self);
        }

        #[inline("always")]
        public func saturatingAbs(&const self) -> T {
            if (self == T.MIN) {
                return T.MAX;
            }
            return if (self < 0) -self else self;
        }

        #[inline("always")]
        public func countOnes(&const self) -> u32 {
            return __ink_count_ones[T](self);
        }

        #[inline("always")]
        public func leadingZeros(&const self) -> u32 {
            return __ink_leading_zeros[T](self);
        }

        #[inline("always")]
        public func trailingZeros(&const self) -> u32 {
            return __ink_trailing_zeros[T](self);
        }

        #[inline("always")]
        public func swapBytes(&const self) -> T {
            return __ink_swap_bytes[T](self);
        }

        #[inline("always")]
        public func rotateLeft(&const self, n: u32) -> T {
            return __ink_rotate_left[T](self, n);
        }

        #[inline("always")]
        public func rotateRight(&const self, n: u32) -> T {
            return __ink_rotate_right[T](self, n);
        }

        #[inline("always")]
        public func checkedAdd(&const self, rhs: T) -> optional[T] {
            const (res, overflow) = __ink_overflow_add[T](self, rhs);
            if (overflow) {
                return optional[T]();
            }
            return optional[T](res);
        }

        #[inline("always")]
        public func checkedSub(&const self, rhs: T) -> optional[T] {
            const (res, overflow) = __ink_overflow_sub[T](self, rhs);
            if (overflow) {
                return optional[T]();
            }
            return optional[T](res);
        }

        #[inline("always")]
        public func checkedMul(&const self, rhs: T) -> optional[T] {
            const (res, overflow) = __ink_overflow_mul[T](self, rhs);
            if (overflow) {
                return optional[T]();
            }
            return optional[T](res);
        }

        #[inline("always")]
        public func checkedDiv(&const self, rhs: T) -> optional[T] {
            if (rhs == 0 || (self == T.MIN && rhs == -1)) {
                return optional[T]();
            }
            return optional[T](self / rhs);
        }

        #[inline("always")]
        public func checkedRem(&const self, rhs: T) -> optional[T] {
            if (rhs == 0 || (self == T.MIN && rhs == -1)) {
                return optional[T]();
            }
            return optional[T](self % rhs);
        }

        #[inline("always")]
        public func checkedNeg(&const self) -> optional[T] {
            if (self == T.MIN) {
                return optional[T]();
            }
            return optional[T](-self);
        }

        #[inline("always")]
        public func checkedShl(&const self, rhs: u32) -> optional[T] {
            if (rhs >= T.BITS) {
                return optional[T]();
            }
            return optional[T](self << rhs);
        }

        #[inline("always")]
        public func checkedShr(&const self, rhs: u32) -> optional[T] {
            if (rhs >= T.BITS) {
                return optional[T]();
            }
            return optional[T](self >> rhs);
        }

        #[inline("always")]
        public func overflowingAdd(&const self, rhs: T) -> tuple[T, bool] {
            return __ink_overflow_add[T](self, rhs);
        }

        #[inline("always")]
        public func overflowingSub(&const self, rhs: T) -> tuple[T, bool] {
            return __ink_overflow_sub[T](self, rhs);
        }

        #[inline("always")]
        public func overflowingMul(&const self, rhs: T) -> tuple[T, bool] {
            return __ink_overflow_mul[T](self, rhs);
        }

        #[inline("always")]
        public func saturatingAdd(&const self, rhs: T) -> T {
            const (res, overflow) = __ink_overflow_add[T](self, rhs);
            if (overflow) {
                return if (rhs < 0) T.MIN else T.MAX;
            }
            return res;
        }

        #[inline("always")]
        public func saturatingSub(&const self, rhs: T) -> T {
            const (res, overflow) = __ink_overflow_sub[T](self, rhs);
            if (overflow) {
                return if (rhs > 0) T.MIN else T.MAX;
            }
            return res;
        }

        #[inline("always")]
        public func saturatingMul(&const self, rhs: T) -> T {
            const (res, overflow) = __ink_overflow_mul[T](self, rhs);
            if (overflow) {
                return if ((self < 0) != (rhs < 0)) T.MIN else T.MAX;
            }
            return res;
        }

        #[inline("always")]
        public func leadingOnes(&const self) -> u32 {
            return (~self).leadingZeros();
        }

        #[inline("always")]
        public func trailingOnes(&const self) -> u32 {
            return (~self).trailingZeros();
        }

        public func reverseBits(&const self) -> T {
            var x: u64 = cast[u64](self);
            var out: u64 = 0;
            for (var i: u32 = 0; i < T.BITS; i += 1) {
                out = (out << 1) | (x & 1);
                x = x >> 1;
            }
            return cast[T](out);
        }

        public func divEuclid(&const self, rhs: T) -> T {
            const q = self / rhs;
            const r = self % rhs;
            if (r < 0) {
                return if (rhs > 0) (q - 1) else (q + 1);
            }
            return q;
        }

        public func remEuclid(&const self, rhs: T) -> T {
            const r = self % rhs;
            if (r < 0) {
                return if (rhs > 0) (r + rhs) else (r - rhs);
            }
            return r;
        }

        public func absDiff(&const self, other: T) -> (comptime if (T == i8) u8 elif (T == i16) u16 elif (T == i32) u32 elif (T == i64) u64 else usize) {
            comptime const U: type = (comptime if (T == i8) u8 elif (T == i16) u16 elif (T == i32) u32 elif (T == i64) u64 else usize);
            if (self >= other) {
                return cast[$(U)](self).wrappingSub(cast[$(U)](other));
            }
            return cast[$(U)](other).wrappingSub(cast[$(U)](self));
        }

        #[inline("always")]
        public func wrappingAdd(&const self, rhs: T) -> T { return self + rhs; }
        #[inline("always")]
        public func wrappingSub(&const self, rhs: T) -> T { return self - rhs; }
        #[inline("always")]
        public func wrappingMul(&const self, rhs: T) -> T { return self * rhs; }

        public func toString(&const self) -> string {
            var buf: array[u8, 21] = [0; 21];
            const out: mut_slice[u8] = buf;
            const start = formatSignedDecimalBytes(cast[i64](self), out);
            const view: slice[u8] = buf;
            return __ink_string_from_utf8(view[start..21]);
        }
    }
}

comptime for (T in (u8, u16, u32, u64, usize)) ${
    extend T {
        public static comptime const BITS: u32 = cast[u32](typeInfo(T).size.value() * 8);
        public static comptime const MIN: T = 0;
        public static comptime const MAX: T = ~cast[T](0);

        #[inline("always")]
        public func countOnes(&const self) -> u32 {
            return __ink_count_ones[T](self);
        }

        #[inline("always")]
        public func leadingZeros(&const self) -> u32 {
            return __ink_leading_zeros[T](self);
        }

        #[inline("always")]
        public func trailingZeros(&const self) -> u32 {
            return __ink_trailing_zeros[T](self);
        }

        #[inline("always")]
        public func swapBytes(&const self) -> T {
            return __ink_swap_bytes[T](self);
        }

        #[inline("always")]
        public func rotateLeft(&const self, n: u32) -> T {
            return __ink_rotate_left[T](self, n);
        }

        #[inline("always")]
        public func rotateRight(&const self, n: u32) -> T {
            return __ink_rotate_right[T](self, n);
        }

        #[inline("always")]
        public func checkedAdd(&const self, rhs: T) -> optional[T] {
            const (res, overflow) = __ink_overflow_add[T](self, rhs);
            if (overflow) { return optional[T](); }
            return optional[T](res);
        }

        #[inline("always")]
        public func checkedSub(&const self, rhs: T) -> optional[T] {
            const (res, overflow) = __ink_overflow_sub[T](self, rhs);
            if (overflow) { return optional[T](); }
            return optional[T](res);
        }

        #[inline("always")]
        public func checkedMul(&const self, rhs: T) -> optional[T] {
            const (res, overflow) = __ink_overflow_mul[T](self, rhs);
            if (overflow) { return optional[T](); }
            return optional[T](res);
        }

        #[inline("always")]
        public func checkedDiv(&const self, rhs: T) -> optional[T] {
            if (rhs == 0) { return optional[T](); }
            return optional[T](self / rhs);
        }

        #[inline("always")]
        public func checkedRem(&const self, rhs: T) -> optional[T] {
            if (rhs == 0) { return optional[T](); }
            return optional[T](self % rhs);
        }

        #[inline("always")]
        public func checkedShl(&const self, rhs: u32) -> optional[T] {
            if (rhs >= T.BITS) { return optional[T](); }
            return optional[T](self << rhs);
        }

        #[inline("always")]
        public func checkedShr(&const self, rhs: u32) -> optional[T] {
            if (rhs >= T.BITS) { return optional[T](); }
            return optional[T](self >> rhs);
        }

        #[inline("always")]
        public func overflowingAdd(&const self, rhs: T) -> tuple[T, bool] {
            return __ink_overflow_add[T](self, rhs);
        }

        #[inline("always")]
        public func overflowingSub(&const self, rhs: T) -> tuple[T, bool] {
            return __ink_overflow_sub[T](self, rhs);
        }

        #[inline("always")]
        public func overflowingMul(&const self, rhs: T) -> tuple[T, bool] {
            return __ink_overflow_mul[T](self, rhs);
        }

        #[inline("always")]
        public func saturatingAdd(&const self, rhs: T) -> T {
            const (res, overflow) = __ink_overflow_add[T](self, rhs);
            if (overflow) { return T.MAX; }
            return res;
        }

        #[inline("always")]
        public func saturatingSub(&const self, rhs: T) -> T {
            const (res, overflow) = __ink_overflow_sub[T](self, rhs);
            if (overflow) { return 0; }
            return res;
        }

        #[inline("always")]
        public func saturatingMul(&const self, rhs: T) -> T {
            const (res, overflow) = __ink_overflow_mul[T](self, rhs);
            if (overflow) { return T.MAX; }
            return res;
        }

        #[inline("always")]
        public func leadingOnes(&const self) -> u32 {
            return (~self).leadingZeros();
        }

        #[inline("always")]
        public func trailingOnes(&const self) -> u32 {
            return (~self).trailingZeros();
        }

        public func reverseBits(&const self) -> T {
            var x: u64 = cast[u64](self);
            var out: u64 = 0;
            for (var i: u32 = 0; i < T.BITS; i += 1) {
                out = (out << 1) | (x & 1);
                x = x >> 1;
            }
            return cast[T](out);
        }

        #[inline("always")]
        public func absDiff(&const self, other: T) -> T {
            return if (self >= other) (self - other) else (other - self);
        }

        #[inline("always")]
        public func divCeil(&const self, rhs: T) -> T {
            const q = self / rhs;
            const r = self % rhs;
            return if (r > 0) (q + 1) else q;
        }

        #[inline("always")]
        public func wrappingAdd(&const self, rhs: T) -> T { return self + rhs; }
        #[inline("always")]
        public func wrappingSub(&const self, rhs: T) -> T { return self - rhs; }
        #[inline("always")]
        public func wrappingMul(&const self, rhs: T) -> T { return self * rhs; }

        public func isPowerOfTwo(&const self) -> bool {
            return self != 0 && (self & (self - 1)) == 0;
        }

        public func checkedNextPowerOfTwo(&const self) -> optional[T] {
            if (self <= 1) { return optional[T](1); }
            const maxPow2: T = cast[T](1) << (T.BITS - 1);
            if (self > maxPow2) {
                return optional[T]();
            }
            const shift: u32 = T.BITS - (self - 1).leadingZeros();
            return optional[T](cast[T](1) << shift);
        }

        public func nextPowerOfTwo(&const self) -> T {
            const res = self.checkedNextPowerOfTwo();
            if (!res.hasValue()) {
                trapCapacityOverflow();
            }
            return res.value();
        }

        public func toString(&const self) -> string {
            var buf: array[u8, 21] = [0; 21];
            const out: mut_slice[u8] = buf;
            const start = formatUnsignedDecimalBytes(cast[u64](self), out);
            const view: slice[u8] = buf;
            return __ink_string_from_utf8(view[start..21]);
        }
    }
}

comptime for (F in (f32, f64)) ${
    extend F {
        public static comptime const INF: F = cast[F](1.0) / 0.0;
        public static comptime const NEG_INF: F = cast[F](-1.0) / 0.0;
        public static comptime const NAN: F = cast[F](0.0) / 0.0;
        public static comptime const EPSILON: F = (comptime if (F == f32) cast[F](1.1920929e-7) else cast[F](2.2204460492503131e-16));
        public static comptime const MIN_POSITIVE: F = (comptime if (F == f32) cast[F](1.17549435e-38) else cast[F](2.2250738585072014e-308));
        public static comptime const MAX: F = (comptime if (F == f32) cast[F](3.40282347e38) else cast[F](1.7976931348623157e308));
        public static comptime const MIN: F = (comptime if (F == f32) cast[F](-3.40282347e38) else cast[F](-1.7976931348623157e308));

        comptime if (F == f32) ${
            public func toBits(&const self) -> u32 {
                return bitCast[u32](self);
            }

            public static func fromBits(bits: u32) -> f32 {
                return bitCast[f32](bits);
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

            public func isSubnormal(&const self) -> bool {
                const bits = self.toBits();
                return (bits & 0x7F800000) == 0 && (bits & 0x007FFFFF) != 0;
            }

            public func totalCmp(&const self, other: f32) -> Ordering {
                var a = cast[i32](self.toBits());
                var b = cast[i32](other.toBits());
                a ^= cast[i32](cast[u32](a >> 31) >> 1);
                b ^= cast[i32](cast[u32](b >> 31) >> 1);
                if (a < b) { return Ordering.Less; }
                if (a > b) { return Ordering.Greater; }
                return Ordering.Equal;
            }

            public func isSignNegative(&const self) -> bool {
                return (self.toBits() & 0x80000000) != 0;
            }

            public func abs(&const self) -> f32 {
                return f32.fromBits(self.toBits() & 0x7FFFFFFF);
            }
        } else ${
            public func toBits(&const self) -> u64 {
                return bitCast[u64](self);
            }

            public static func fromBits(bits: u64) -> f64 {
                return bitCast[f64](bits);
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

            public func isSubnormal(&const self) -> bool {
                const bits = self.toBits();
                return (bits & 0x7FF0000000000000) == 0 && (bits & 0x000FFFFFFFFFFFFF) != 0;
            }

            public func totalCmp(&const self, other: f64) -> Ordering {
                var a = cast[i64](self.toBits());
                var b = cast[i64](other.toBits());
                a ^= cast[i64](cast[u64](a >> 63) >> 1);
                b ^= cast[i64](cast[u64](b >> 63) >> 1);
                if (a < b) { return Ordering.Less; }
                if (a > b) { return Ordering.Greater; }
                return Ordering.Equal;
            }

            public func isSignNegative(&const self) -> bool {
                return (self.toBits() & 0x8000000000000000) != 0;
            }

            public func abs(&const self) -> f64 {
                return f64.fromBits(self.toBits() & 0x7FFFFFFFFFFFFFFF);
            }
        }

        public func isNan(&const self) -> bool {
            return self != self;
        }

        public func isSignPositive(&const self) -> bool {
            return !self.isSignNegative();
        }

        public func signum(&const self) -> F {
            if (self.isNan()) {
                return F.NAN;
            }
            if (self.isSignNegative()) {
                return -1.0;
            }
            return 1.0;
        }

        public func min(&const self, other: F) -> F {
            if (self.isNan()) { return other; }
            if (other.isNan()) { return self; }
            if (self < other) { return self; }
            if (other < self) { return other; }
            return if (self.isSignNegative()) self else other;
        }

        public func max(&const self, other: F) -> F {
            if (self.isNan()) { return other; }
            if (other.isNan()) { return self; }
            if (self > other) { return self; }
            if (other > self) { return other; }
            return if (self.isSignPositive()) self else other;
        }

        public func recip(&const self) -> F {
            return cast[F](1.0) / self;
        }

        public func clamp(&const self, lo: F, hi: F) -> F {
            coreAssert(!(lo > hi) && !lo.isNan() && !hi.isNan());
            if (self.isNan()) { return F.NAN; }
            if (self < lo) { return lo; }
            if (self > hi) { return hi; }
            return self;
        }

        public func toString(&const self) -> string {
            return __ink_float_to_string[F](self);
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

    public func isAsciiGraphic(&const self) -> bool {
        const c = cast[u32](self);
        return c >= 0x21 && c <= 0x7E;
    }

    public func isAsciiPunctuation(&const self) -> bool {
        const c = cast[u32](self);
        return (c >= 0x21 && c <= 0x2F) || (c >= 0x3A && c <= 0x40) || (c >= 0x5B && c <= 0x60) || (c >= 0x7B && c <= 0x7E);
    }

    public func toDigit(&const self, radix: u32) -> optional[u32] {
        if (radix < 2 || radix > 36) {
            return optional[u32]();
        }
        const c = cast[u32](self);
        var d: u32 = 99;
        if (c >= 48 && c <= 57) {
            d = c - 48;
        } elif (c >= 65 && c <= 90) {
            d = c - 55;
        } elif (c >= 97 && c <= 122) {
            d = c - 87;
        }
        if (d < radix) {
            return optional[u32](d);
        }
        return optional[u32]();
    }

    public static func fromDigit(num: u32, radix: u32) -> optional[char] {
        if (radix < 2 || radix > 36 || num >= radix) {
            return optional[char]();
        }
        if (num < 10) {
            return char.fromU32(48 + num);
        }
        return char.fromU32(87 + num);
    }

    public func encodeUtf8(&const self, dst: mut_slice[u8]) -> usize {
        const needed = utf8ScalarByteLen(self);
        if (dst.len() < needed) {
            trapBoundsCheck();
        }
        return encodeUtf8Scalar(self, dst);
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

    public func toString(&const self) -> string {
        var buf: array[u8, 4] = [0; 4];
        const out: mut_slice[u8] = buf;
        const len = encodeUtf8Scalar(self, out);
        const view: slice[u8] = buf;
        return __ink_string_from_utf8(view[0..len]);
    }
}

// ============================================================================
// Slot swap and dynamic heap arrays (prelude exports)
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
    comptime if (!isCopyConstructible(T)) ${
        compileError("allocArray(len, initVal) requires a copy-constructible element type");
    }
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
// Pointer arithmetic extensions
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

    comptime if (isCopyConstructible(T) && isMovable(T) && !typeInfo(T).isComptimeOnly) ${
        public func iter(&const self) -> std.core.Iter[T] {
            const s: slice[T] = self;
            return std.core.Iter[T].fromSlice(s);
        }
    }

    comptime if (!typeInfo(T).isComptimeOnly) ${
        public func iterRef(&const self) -> std.core.Iter[*const T] {
            return std.core.iterFromRef[std.core.SliceRefIterator[T], T](self.__iter_ref__());
        }

        public func iterMut(&self) -> std.core.Iter[*T] {
            return std.core.iterFromMut[std.core.SliceMutIterator[T], T](self.__iter_mut__());
        }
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

    public func splitAt(&const self, mid: usize) -> tuple[slice[T], slice[T]] {
        if (mid > self.len()) {
            trapBoundsCheck();
        }
        return (self[0..mid], self[mid..self.len()]);
    }

    public func splitFirst(&const self) -> optional[tuple[*const T, slice[T]]] {
        const n = self.len();
        if (n == 0) {
            return optional[tuple[*const T, slice[T]]]();
        }
        return optional[tuple[*const T, slice[T]]]((&self.getUnchecked(0), self[1..n]));
    }

    public func splitLast(&const self) -> optional[tuple[*const T, slice[T]]] {
        const n = self.len();
        if (n == 0) {
            return optional[tuple[*const T, slice[T]]]();
        }
        return optional[tuple[*const T, slice[T]]]((&self.getUnchecked(n - 1), self[0..(n - 1)]));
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

    comptime if (isCopyConstructible(T) && isMovable(T) && !typeInfo(T).isComptimeOnly) ${
        public func iter(&const self) -> std.core.Iter[T] {
            return std.core.Iter[T].fromSlice(self);
        }
    }

    comptime if (!typeInfo(T).isComptimeOnly) ${
        public func iterRef(&const self) -> std.core.Iter[*const T] {
            return std.core.iterFromRef[std.core.SliceRefIterator[T], T](self.__iter_ref__());
        }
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

    public func splitAt(&const self, mid: usize) -> tuple[slice[T], slice[T]] {
        if (mid > self.len()) {
            trapBoundsCheck();
        }
        return (self[0..mid], self[mid..self.len()]);
    }

    public func splitFirst(&const self) -> optional[tuple[*const T, slice[T]]] {
        const n = self.len();
        if (n == 0) {
            return optional[tuple[*const T, slice[T]]]();
        }
        return optional[tuple[*const T, slice[T]]]((&self.getUnchecked(0), self[1..n]));
    }

    public func splitLast(&const self) -> optional[tuple[*const T, slice[T]]] {
        const n = self.len();
        if (n == 0) {
            return optional[tuple[*const T, slice[T]]]();
        }
        return optional[tuple[*const T, slice[T]]]((&self.getUnchecked(n - 1), self[0..(n - 1)]));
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

    public func splitAt(&const self, mid: usize) -> tuple[slice[T], slice[T]] {
        const s: slice[T] = self;
        return s.splitAt(mid);
    }

    public func splitAtMut(&const self, mid: usize) -> tuple[mut_slice[T], mut_slice[T]] {
        if (mid > self.len()) {
            trapBoundsCheck();
        }
        return (self[0..mid], self[mid..self.len()]);
    }

    comptime if (isCopyAssignable(T)) ${
        public func fill(&const self, value: &const T) -> void {
            const n = self.len();
            if (n == 0) {
                return;
            }
            comptime if (T == u8 || T == i8) ${
                if (!__ink_is_comptime()) {
                    rtCoreMemSet(ptrCast[*u8](self.asMutPtr()), cast[u8](value), n);
                    return;
                }
            } elif (T == bool) ${
                if (!__ink_is_comptime()) {
                    rtCoreMemSet(ptrCast[*u8](self.asMutPtr()), if (value) cast[u8](1) else cast[u8](0), n);
                    return;
                }
            }
            for (var i: usize = 0; i < n; i += 1) {
                self.getUnchecked(i) = value;
            }
        }

        public func copyFrom(&const self, src: slice[T]) -> void {
            coreAssert(self.len() == src.len());
            const n = self.len();
            if (n == 0) {
                return;
            }
            if (__ink_is_comptime()) {
                comptime if (isCopyConstructible(T)) ${
                    const tmp = allocBuffer[T](n);
                    const tmpBase = tmp.asMutPtr();
                    for (var i: usize = 0; i < n; i += 1) {
                        _ = new[tmpBase.add(cast[isize](i))] T(src.getUnchecked(i));
                    }
                    for (var i: usize = 0; i < n; i += 1) {
                        self.getUnchecked(i) = *tmpBase.add(cast[isize](i));
                        comptime if (!isUnmanaged(T)) ${
                            tmpBase.add(cast[isize](i))->__deinit__();
                        }
                    }
                    freeBuffer[T](tmp);
                    return;
                } else ${
                    for (var i: usize = 0; i < n; i += 1) {
                        self.getUnchecked(i) = src.getUnchecked(i);
                    }
                    return;
                }
            }
            const dstAddr = ptrAddr(self.asPtr());
            const srcAddr = ptrAddr(src.asPtr());
            if (dstAddr == srcAddr) {
                return;
            }
            comptime const elemSize: usize = typeInfo(T).size.value();
            comptime if (isUnmanaged(T)) ${
                rtCoreMemMove(ptrCast[*u8](self.asMutPtr()), ptrCast[*const u8](src.asPtr()), n * elemSize);
                return;
            }
            const spanBytes = n * elemSize;
            if (dstAddr > srcAddr && dstAddr - srcAddr < spanBytes) {
                var i = n;
                while (i > 0) {
                    i -= 1;
                    self.getUnchecked(i) = src.getUnchecked(i);
                }
            } else {
                for (var i: usize = 0; i < n; i += 1) {
                    self.getUnchecked(i) = src.getUnchecked(i);
                }
            }
        }

        public func copyWithin(&const self, srcStart: usize, srcEnd: usize, dstStart: usize) -> void {
            const n = self.len();
            if (srcStart > srcEnd || srcEnd > n) {
                trapBoundsCheck();
            }
            const count = srcEnd - srcStart;
            if (count > n || dstStart > n - count) {
                trapBoundsCheck();
            }
            if (count == 0 || srcStart == dstStart) {
                return;
            }
            comptime if (isUnmanaged(T)) ${
                copyOverlapping[T](self.asMutPtr().add(cast[isize](dstStart)), self.asPtr().add(cast[isize](srcStart)), count);
            } else ${
                if (dstStart > srcStart) {
                    var i = count;
                    while (i > 0) {
                        i -= 1;
                        self.getUnchecked(dstStart + i) = self.getUnchecked(srcStart + i);
                    }
                } else {
                    for (var i: usize = 0; i < count; i += 1) {
                        self.getUnchecked(dstStart + i) = self.getUnchecked(srcStart + i);
                    }
                }
            }
        }
    }

    comptime if (isMovable(T)) ${
        public func swapAt(&const self, a: usize, b: usize) -> void {
            coreAssert(a < self.len() && b < self.len());
            if (a != b) {
                swap(self.getUnchecked(a), self.getUnchecked(b));
            }
        }

        public func reverse(&const self) -> void {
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

    comptime if (isCopyConstructible(T) && isMovable(T) && !typeInfo(T).isComptimeOnly) ${
        public func iter(&const self) -> std.core.Iter[T] {
            const s: slice[T] = self;
            return std.core.Iter[T].fromSlice(s);
        }
    }

    comptime if (!typeInfo(T).isComptimeOnly) ${
        public func iterRef(&const self) -> std.core.Iter[*const T] {
            return std.core.iterFromRef[std.core.SliceRefIterator[T], T](self.__iter_ref__());
        }

        public func iterMut(&const self) -> std.core.Iter[*T] {
            return std.core.iterFromMut[std.core.SliceMutIterator[T], T](self.__iter_mut__());
        }
    }
}

template[T: type, N: usize] where (hasEq(T))
extend array[T, N] {
    public func __contains__(&const self, item: &const T) -> bool {
        const s: slice[T] = self;
        return s.__contains__(item);
    }

    public func equals(&const self, other: slice[T]) -> bool {
        const s: slice[T] = self;
        return s.equals(other);
    }

    public func startsWith(&const self, prefix: slice[T]) -> bool {
        const s: slice[T] = self;
        return s.startsWith(prefix);
    }

    public func endsWith(&const self, suffix: slice[T]) -> bool {
        const s: slice[T] = self;
        return s.endsWith(suffix);
    }

    public func indexOf(&const self, item: &const T) -> optional[usize] {
        const s: slice[T] = self;
        return s.indexOf(item);
    }

    public func rindexOf(&const self, item: &const T) -> optional[usize] {
        const s: slice[T] = self;
        return s.rindexOf(item);
    }

    public func countOf(&const self, item: &const T) -> usize {
        const s: slice[T] = self;
        return s.countOf(item);
    }
}

private comptime func isExactByteComparable(T: type) -> bool {
    return T == u8 || T == i8 || T == u16 || T == i16 || T == u32 || T == i32 || T == u64 || T == i64 || T == usize || T == isize || T == bool || T == char;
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
        if (n == 0) {
            return true;
        }
        comptime if (isExactByteComparable(T)) ${
            if (!__ink_is_comptime()) {
                comptime const elemSize: usize = typeInfo(T).size.value();
                return rtCoreMemCmp(ptrCast[*const u8](self.asPtr()), ptrCast[*const u8](other.asPtr()), n * elemSize) == 0;
            }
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
        if (pn == 0) {
            return true;
        }
        comptime if (isExactByteComparable(T)) ${
            if (!__ink_is_comptime()) {
                comptime const elemSize: usize = typeInfo(T).size.value();
                return rtCoreMemCmp(ptrCast[*const u8](self.asPtr()), ptrCast[*const u8](prefix.asPtr()), pn * elemSize) == 0;
            }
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
        if (sn == 0) {
            return true;
        }
        const off = n - sn;
        comptime if (isExactByteComparable(T)) ${
            if (!__ink_is_comptime()) {
                comptime const elemSize: usize = typeInfo(T).size.value();
                return rtCoreMemCmp(ptrCast[*const u8](self.asPtr().add(cast[isize](off))), ptrCast[*const u8](suffix.asPtr()), sn * elemSize) == 0;
            }
        }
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

    public func stripPrefix(&const self, prefix: slice[T]) -> optional[slice[T]] {
        if (!self.startsWith(prefix)) {
            return optional[slice[T]]();
        }
        return optional[slice[T]](self[prefix.len()..self.len()]);
    }

    public func stripSuffix(&const self, suffix: slice[T]) -> optional[slice[T]] {
        if (!self.endsWith(suffix)) {
            return optional[slice[T]]();
        }
        return optional[slice[T]](self[0..(self.len() - suffix.len())]);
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

    public func startsWith(&const self, prefix: slice[T]) -> bool {
        const s: slice[T] = self;
        return s.startsWith(prefix);
    }

    public func endsWith(&const self, suffix: slice[T]) -> bool {
        const s: slice[T] = self;
        return s.endsWith(suffix);
    }

    public func indexOf(&const self, item: &const T) -> optional[usize] {
        const s: slice[T] = self;
        return s.indexOf(item);
    }

    public func rindexOf(&const self, item: &const T) -> optional[usize] {
        const s: slice[T] = self;
        return s.rindexOf(item);
    }

    public func countOf(&const self, item: &const T) -> usize {
        const s: slice[T] = self;
        return s.countOf(item);
    }
}

template[T: type] where (hasLt(T))
extend slice[T] {
    public func isSorted(&const self) -> bool {
        const n = self.len();
        for (var i: usize = 1; i < n; i += 1) {
            if (self.getUnchecked(i) < self.getUnchecked(i - 1)) {
                return false;
            }
        }
        return true;
    }

    public func binarySearch(&const self, target: &const T) -> Result[usize, usize] {
        const n = self.len();
        comptime if (T == f32 || T == f64) ${
            if (target != target) {
                return Result[usize, usize].err(n);
            }
        }
        var lo: usize = 0;
        var hi: usize = n;
        while (lo < hi) {
            const mid = lo + ((hi - lo) >> 1);
            if (self.getUnchecked(mid) < target) {
                lo = mid + 1;
            } else {
                hi = mid;
            }
        }
        if (lo < n && !(target < self.getUnchecked(lo))) {
            return Result[usize, usize].ok(lo);
        }
        return Result[usize, usize].err(lo);
    }
}

template[T: type] where (hasLt(T))
extend mut_slice[T] {
    public func isSorted(&const self) -> bool {
        const s: slice[T] = self;
        return s.isSorted();
    }

    public func binarySearch(&const self, target: &const T) -> Result[usize, usize] {
        const s: slice[T] = self;
        return s.binarySearch(target);
    }
}

template[T: type, N: usize] where (hasLt(T))
extend array[T, N] {
    public func isSorted(&const self) -> bool {
        const s: slice[T] = self;
        return s.isSorted();
    }

    public func binarySearch(&const self, target: &const T) -> Result[usize, usize] {
        const s: slice[T] = self;
        return s.binarySearch(target);
    }
}

// ============================================================================
// Range types, range contains, and range iteration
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

        public func iter(&const self) -> std.core.Iter[T] {
            return std.core.iterFrom[std.core.RangeIterator[T], T](self.__iter__());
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

        public func iter(&const self) -> std.core.Iter[T] {
            return std.core.iterFrom[std.core.RangeIterator[T], T](self.__iter__());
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

        public func iter(&const self) -> std.core.Iter[T] {
            return std.core.iterFrom[std.core.RangeIterator[T], T](self.__iter__());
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
    public func isEmpty(&const self) -> bool {
        return !(self.start < self.end);
    }

    public func __contains__(&const self, x: &const T) -> bool {
        return self.start <= x && x < self.end;
    }
}

template[T: type] where (hasLe(T))
extend RangeInclusive[T] {
    public func isEmpty(&const self) -> bool {
        return !(self.start <= self.end);
    }

    public func __contains__(&const self, x: &const T) -> bool {
        return self.start <= x && x <= self.end;
    }
}

template[T: type] where (hasEq(T))
extend Range[T] {
    public func __eq__(&const self, other: &const Self) -> bool {
        return self.start == other.start && self.end == other.end;
    }
}

template[T: type] where (hasEq(T))
extend RangeInclusive[T] {
    public func __eq__(&const self, other: &const Self) -> bool {
        return self.start == other.start && self.end == other.end;
    }
}

template[T: type] where (hasEq(T))
extend RangeFrom[T] {
    public func __eq__(&const self, other: &const Self) -> bool {
        return self.start == other.start;
    }
}

template[T: type] where (hasEq(T))
extend RangeTo[T] {
    public func __eq__(&const self, other: &const Self) -> bool {
        return self.end == other.end;
    }
}

template[T: type] where (hasEq(T))
extend RangeToInclusive[T] {
    public func __eq__(&const self, other: &const Self) -> bool {
        return self.end == other.end;
    }
}

extend RangeFull {
    public func __eq__(&const self, _: &const Self) -> bool {
        return true;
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
// String extensions, CharIterator, CharIndicesIterator, and UTF-8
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

    public func iter(&const self) -> std.core.Iter[char] {
        return std.core.iterFrom[std.core.CharIterator, char](std.core.CharIterator(self.view, self.offset));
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

    public func iter(&const self) -> std.core.Iter[tuple[usize, char]] {
        return std.core.iterFrom[std.core.CharIndicesIterator, tuple[usize, char]](std.core.CharIndicesIterator(self.view, self.offset));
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

private func ensureU8Cap(buf: &mut_slice[u8], len: usize, extra: usize) -> void {
    const needOpt = len.checkedAdd(extra);
    if (!needOpt.hasValue() || needOpt.value() > StringMaxLen) {
        trapCapacityOverflow();
    }
    const need = needOpt.value();
    if (need <= buf.len()) {
        return;
    }
    var newCap = buf.len();
    if (newCap == 0) {
        newCap = 32;
    }
    while (newCap < need) {
        if (newCap > (StringMaxLen >> 1)) {
            newCap = need;
            break;
        }
        newCap = newCap * 2;
    }
    const next = allocBuffer[u8](newCap);
    if (len > 0) {
        copyNonOverlapping[u8](next.asMutPtr(), buf.asPtr(), len);
    }
    if (buf.len() > 0) {
        freeBuffer[u8](buf);
    }
    buf = next;
}

public func fromUtf8(bytes: slice[u8]) -> Result[string, Utf8Error] {
    const bad = findInvalidUtf8Byte(bytes);
    if (bad.hasValue()) {
        return Result[string, Utf8Error].err(Utf8Error(bad.value()));
    }
    return Result[string, Utf8Error].ok(__ink_string_from_utf8(bytes));
}

public func fromUtf8Unchecked(bytes: slice[u8]) -> string {
    return __ink_string_from_utf8(bytes);
}

public func fromUtf8Lossy(bytes: slice[u8]) -> string {
    const bad = findInvalidUtf8Byte(bytes);
    if (!bad.hasValue()) {
        return __ink_string_from_utf8(bytes);
    }
    const n = bytes.len();
    const firstBad = bad.value();
    const initCap = n.saturatingAdd(16);
    var out = allocBuffer[u8](initCap);
    var outLen: usize = firstBad;
    if (firstBad > 0) {
        copyNonOverlapping[u8](out.asMutPtr(), bytes.asPtr(), firstBad);
    }
    var pos: usize = firstBad;
    while (pos < n) {
        const decoded = decodeUtf8Scalar(bytes, pos);
        if (decoded.hasValue()) {
            const (_, step) = decoded.value();
            ensureU8Cap(out, outLen, step);
            copyNonOverlapping[u8](out.asMutPtr().add(cast[isize](outLen)), bytes.asPtr().add(cast[isize](pos)), step);
            outLen += step;
            pos += step;
        } else {
            // Unicode-standard maximal subpart replacement with U+FFFD (EF BF BD).
            ensureU8Cap(out, outLen, 3);
            const dst = out.asMutPtr().add(cast[isize](outLen));
            _ = new[dst] u8(0xEF);
            _ = new[dst.add(1)] u8(0xBF);
            _ = new[dst.add(2)] u8(0xBD);
            outLen += 3;
            const badLen = utf8MaximalSubpartLen(bytes, pos);
            pos += if (badLen == 0) cast[usize](1) else badLen;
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
        if (start > n || end > n) {
            return Result[string, Utf8Error].err(Utf8Error(n));
        }
        if (start > end) {
            return Result[string, Utf8Error].err(Utf8Error(start));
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

    public func charsIter(&const self) -> std.core.Iter[char] {
        return std.core.iterFrom[std.core.CharIterator, char](self.chars());
    }

    public func charIndicesIter(&const self) -> std.core.Iter[tuple[usize, char]] {
        return std.core.iterFrom[std.core.CharIndicesIterator, tuple[usize, char]](self.charIndices());
    }

    public func bytesIter(&const self) -> std.core.Iter[u8] {
        return self.bytes().iter();
    }

    public func charCount(&const self) -> usize {
        const b = self.bytes();
        const n = b.len();
        var count: usize = 0;
        for (var i: usize = 0; i < n; i += 1) {
            if ((b.getUnchecked(i) & 0xC0) != 0x80) {
                count += 1;
            }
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
        const firstByte = needle.getUnchecked(0);
        if (nLen == 1) {
            for (var i: usize = 0; i < hLen; i += 1) {
                if (hay.getUnchecked(i) == firstByte) {
                    return optional[usize](i);
                }
            }
            return optional[usize]();
        }
        const lastIdx = nLen - 1;
        const lastByte = needle.getUnchecked(lastIdx);
        const limit = hLen - nLen;
        const hayPtr = hay.asPtr();
        const needlePtr = needle.asPtr();
        for (var i: usize = 0; i <= limit; i += 1) {
            if (hay.getUnchecked(i) == firstByte && hay.getUnchecked(i + lastIdx) == lastByte) {
                if (nLen == 2 || compareBytes(hayPtr.add(cast[isize](i + 1)), needlePtr.add(1), nLen - 2) == 0) {
                    return optional[usize](i);
                }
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
        const firstByte = needle.getUnchecked(0);
        if (nLen == 1) {
            var i: usize = hLen;
            while (i > 0) {
                i -= 1;
                if (hay.getUnchecked(i) == firstByte) {
                    return optional[usize](i);
                }
            }
            return optional[usize]();
        }
        const lastIdx = nLen - 1;
        const lastByte = needle.getUnchecked(lastIdx);
        const hayPtr = hay.asPtr();
        const needlePtr = needle.asPtr();
        var i: usize = hLen - nLen + 1;
        while (i > 0) {
            i -= 1;
            if (hay.getUnchecked(i) == firstByte && hay.getUnchecked(i + lastIdx) == lastByte) {
                if (nLen == 2 || compareBytes(hayPtr.add(cast[isize](i + 1)), needlePtr.add(1), nLen - 2) == 0) {
                    return optional[usize](i);
                }
            }
        }
        return optional[usize]();
    }

    public func findChar(&const self, target: char) -> optional[usize] {
        const hay = self.bytes();
        const hLen = hay.len();
        const cp = cast[u32](target);
        if (cp <= 0x7F) {
            const b = cast[u8](cp);
            for (var i: usize = 0; i < hLen; i += 1) {
                if (hay.getUnchecked(i) == b) {
                    return optional[usize](i);
                }
            }
            return optional[usize]();
        }
        var pat: array[u8, 4] = [0; 4];
        const patMut: mut_slice[u8] = pat;
        const pLen = encodeUtf8Scalar(target, patMut);
        if (pLen > hLen) {
            return optional[usize]();
        }
        const firstByte = pat[0];
        const lastByte = pat[pLen - 1];
        const limit = hLen - pLen;
        for (var i: usize = 0; i <= limit; i += 1) {
            if (hay.getUnchecked(i) == firstByte && hay.getUnchecked(i + pLen - 1) == lastByte) {
                var ok = true;
                for (var j: usize = 1; j + 1 < pLen; j += 1) {
                    if (hay.getUnchecked(i + j) != pat[j]) {
                        ok = false;
                        break;
                    }
                }
                if (ok) {
                    return optional[usize](i);
                }
            }
        }
        return optional[usize]();
    }

    public func rfindChar(&const self, target: char) -> optional[usize] {
        const hay = self.bytes();
        const hLen = hay.len();
        const cp = cast[u32](target);
        if (cp <= 0x7F) {
            const b = cast[u8](cp);
            var i = hLen;
            while (i > 0) {
                i -= 1;
                if (hay.getUnchecked(i) == b) {
                    return optional[usize](i);
                }
            }
            return optional[usize]();
        }
        var pat: array[u8, 4] = [0; 4];
        const patMut: mut_slice[u8] = pat;
        const pLen = encodeUtf8Scalar(target, patMut);
        if (pLen > hLen) {
            return optional[usize]();
        }
        const firstByte = pat[0];
        const lastByte = pat[pLen - 1];
        var i: usize = hLen - pLen + 1;
        while (i > 0) {
            i -= 1;
            if (hay.getUnchecked(i) == firstByte && hay.getUnchecked(i + pLen - 1) == lastByte) {
                var ok = true;
                for (var j: usize = 1; j + 1 < pLen; j += 1) {
                    if (hay.getUnchecked(i + j) != pat[j]) {
                        ok = false;
                        break;
                    }
                }
                if (ok) {
                    return optional[usize](i);
                }
            }
        }
        return optional[usize]();
    }

    public func isAscii(&const self) -> bool {
        const b = self.bytes();
        const n = b.len();
        for (var i: usize = 0; i < n; i += 1) {
            if (b.getUnchecked(i) >= 0x80) {
                return false;
            }
        }
        return true;
    }

    public func stripPrefix(&const self, prefix: &const string) -> optional[string] {
        if (!self.startsWith(prefix)) {
            return optional[string]();
        }
        const b = self.bytes();
        return optional[string](__ink_string_from_utf8(b[prefix.len()..b.len()]));
    }

    public func stripSuffix(&const self, suffix: &const string) -> optional[string] {
        if (!self.endsWith(suffix)) {
            return optional[string]();
        }
        const b = self.bytes();
        return optional[string](__ink_string_from_utf8(b[0..(b.len() - suffix.len())]));
    }

    public func splitOnce(&const self, delim: &const string) -> optional[tuple[string, string]] {
        const idxOpt = self.find(delim);
        if (!idxOpt.hasValue()) {
            return optional[tuple[string, string]]();
        }
        const idx = idxOpt.value();
        const b = self.bytes();
        const lhs = __ink_string_from_utf8(b[0..idx]);
        const rhs = __ink_string_from_utf8(b[(idx + delim.len())..b.len()]);
        return optional[tuple[string, string]]((move(lhs), move(rhs)));
    }

    public func rsplitOnce(&const self, delim: &const string) -> optional[tuple[string, string]] {
        const idxOpt = self.rfind(delim);
        if (!idxOpt.hasValue()) {
            return optional[tuple[string, string]]();
        }
        const idx = idxOpt.value();
        const b = self.bytes();
        const lhs = __ink_string_from_utf8(b[0..idx]);
        const rhs = __ink_string_from_utf8(b[(idx + delim.len())..b.len()]);
        return optional[tuple[string, string]]((move(lhs), move(rhs)));
    }

    public func trimAsciiStart(&const self) -> string {
        return self.trimStart();
    }

    public func trimAsciiEnd(&const self) -> string {
        return self.trimEnd();
    }

    public func trimAscii(&const self) -> string {
        return self.trim();
    }

    public func trimStart(&const self) -> string {
        const b = self.bytes();
        const n = b.len();
        var start: usize = 0;
        while (start < n && isAsciiWsByte(b.getUnchecked(start))) {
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
        while (end > 0 && isAsciiWsByte(b.getUnchecked(end - 1))) {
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
        while (start < n && isAsciiWsByte(b.getUnchecked(start))) {
            start += 1;
        }
        var end: usize = n;
        while (end > start && isAsciiWsByte(b.getUnchecked(end - 1))) {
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
        var firstUpper = n;
        for (var i: usize = 0; i < n; i += 1) {
            const c = b.getUnchecked(i);
            if (c >= 65 && c <= 90) {
                firstUpper = i;
                break;
            }
        }
        if (firstUpper == n) {
            return self;
        }
        if (n <= 256) {
            var stackBuf: array[u8, 256] = [0; 256];
            for (var i: usize = 0; i < n; i += 1) {
                var c = b.getUnchecked(i);
                if (c >= 65 && c <= 90) { c = c + 32; }
                stackBuf[i] = c;
            }
            const view: slice[u8] = stackBuf;
            return __ink_string_from_utf8(view[0..n]);
        }
        const buf = allocBuffer[u8](n);
        const dst = buf.asMutPtr();
        for (var i: usize = 0; i < n; i += 1) {
            var c = b.getUnchecked(i);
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
        var firstLower = n;
        for (var i: usize = 0; i < n; i += 1) {
            const c = b.getUnchecked(i);
            if (c >= 97 && c <= 122) {
                firstLower = i;
                break;
            }
        }
        if (firstLower == n) {
            return self;
        }
        if (n <= 256) {
            var stackBuf: array[u8, 256] = [0; 256];
            for (var i: usize = 0; i < n; i += 1) {
                var c = b.getUnchecked(i);
                if (c >= 97 && c <= 122) { c = c - 32; }
                stackBuf[i] = c;
            }
            const view: slice[u8] = stackBuf;
            return __ink_string_from_utf8(view[0..n]);
        }
        const buf = allocBuffer[u8](n);
        const dst = buf.asMutPtr();
        for (var i: usize = 0; i < n; i += 1) {
            var c = b.getUnchecked(i);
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
            var ca = a.getUnchecked(i);
            var cb = b.getUnchecked(i);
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
        const totalOpt = n.checkedMul(times);
        if (!totalOpt.hasValue() || totalOpt.value() > StringMaxLen) {
            trapCapacityOverflow();
        }
        const total = totalOpt.value();
        const buf = allocBuffer[u8](total);
        const dst = buf.asMutPtr();
        copyNonOverlapping[u8](dst, b.asPtr(), n);
        var filled = n;
        while (filled < total) {
            const rem = total - filled;
            const chunk = if (filled < rem) filled else rem;
            copyNonOverlapping[u8](dst.add(cast[isize](filled)), ptrCast[*const u8](dst), chunk);
            filled += chunk;
        }
        const view: slice[u8] = buf;
        const out = __ink_string_from_utf8(view);
        freeBuffer[u8](buf);
        return out;
    }

    public func __contains__(&const self, item: char) -> bool {
        return self.findChar(item).hasValue();
    }

    public func __contains__(&const self, item: &const string) -> bool {
        return self.find(item).hasValue();
    }

    public func toString(&const self) -> string {
        return self;
    }
}

// ============================================================================
// Lazy functional iterator pipeline: Iter[T] & generic factories
// ============================================================================

private comptime func hasPublicStaticMethod(C: type, name: string) -> bool {
    const ti = typeInfo(C);
    for (var i: usize = 0; i < ti.methods.len(); i += 1) {
        if (ti.methods[i].isPublic && ti.methods[i].isStatic && ti.methods[i].name == name) {
            return true;
        }
    }
    return false;
}

template[T: type] where (isMovable(T) && !typeInfo(T).isComptimeOnly)
public struct IterCursor {
    private const source: &const Iter[T];

    func __construct__(&self, source: &const Iter[T]) -> void {
        self.source = source;
    }

    public func __next__(&self) -> optional[T] {
        return self.source.stepNext();
    }
}

template[T: type] where (isMovable(T) && !typeInfo(T).isComptimeOnly)
#[noncopyable]
public struct Iter {
    private var stepFn: func() -> optional[T];

    public func __construct__(&self, stepFn: func() -> optional[T]) -> void {
        self.stepFn = move(stepFn);
    }

    public static func fromFn(stepFn: func() -> optional[T]) -> Self {
        return Self(move(stepFn));
    }

    public static func empty() -> Self {
        return Self(lambda() -> optional[T] {
            return optional[T]();
        });
    }

    public static func once(value: T) -> Self {
        return Self(lambda[cell = Cell[optional[T]](optional[T](move(value)))]() -> optional[T] {
            return cell.replace(optional[T]());
        });
    }

    comptime if (isCopyConstructible(T)) ${
        public static func fromSlice(s: slice[T]) -> Self {
            return Self(lambda[s, idx = Cell[usize](cast[usize](0))]() -> optional[T] {
                const cur = idx.get();
                if (cur >= s.len()) {
                    return optional[T]();
                }
                idx.set(cur + 1);
                return optional[T](s.getUnchecked(cur));
            });
        }

        public static func repeat(value: T, count: usize) -> Self {
            return Self(lambda[value = move(value), rem = Cell[usize](count)]() -> optional[T] {
                const cur = rem.get();
                if (cur == 0) {
                    return optional[T]();
                }
                rem.set(cur - 1);
                return optional[T](value);
            });
        }
    }

    private func stepNext(&const self) -> optional[T] {
        return (self.stepFn)();
    }

    public func next(&self) -> optional[T] {
        return (self.stepFn)();
    }

    public func __next__(&self) -> optional[T] {
        return (self.stepFn)();
    }

    public func __iter__(&const self) -> IterCursor[T] {
        return IterCursor[T](self);
    }

    // ---- Lazy adapters ----

    template[U: type] where (isMovable(U) && !typeInfo(U).isComptimeOnly)
    public func map(self, f: func(T) -> U) -> Iter[U] {
        return Iter[U](lambda[src = move(self).stepFn, f = move(f)]() -> optional[U] {
            var item = src();
            if (!item.hasValue()) {
                return optional[U]();
            }
            return optional[U](f(item.take()));
        });
    }

    public func filter(self, pred: func(&const T) -> bool) -> Iter[T] {
        return Iter[T](lambda[src = move(self).stepFn, pred = move(pred)]() -> optional[T] {
            while (true) {
                var item = src();
                if (!item.hasValue()) {
                    return optional[T]();
                }
                if (pred(item.value())) {
                    return item;
                }
            }
        });
    }

    template[U: type] where (isMovable(U) && !typeInfo(U).isComptimeOnly)
    public func filterMap(self, f: func(T) -> optional[U]) -> Iter[U] {
        return Iter[U](lambda[src = move(self).stepFn, f = move(f)]() -> optional[U] {
            while (true) {
                var item = src();
                if (!item.hasValue()) {
                    return optional[U]();
                }
                var mapped = f(item.take());
                if (mapped.hasValue()) {
                    return mapped;
                }
            }
        });
    }

    public func take(self, n: usize) -> Iter[T] {
        return Iter[T](lambda[src = move(self).stepFn, rem = Cell[usize](n)]() -> optional[T] {
            const cur = rem.get();
            if (cur == 0) {
                return optional[T]();
            }
            rem.set(cur - 1);
            return src();
        });
    }

    public func skip(self, n: usize) -> Iter[T] {
        return Iter[T](lambda[src = move(self).stepFn, toSkip = Cell[usize](n)]() -> optional[T] {
            var rem = toSkip.get();
            while (rem > 0) {
                rem -= 1;
                toSkip.set(rem);
                if (!src().hasValue()) {
                    return optional[T]();
                }
            }
            return src();
        });
    }

    public func takeWhile(self, pred: func(&const T) -> bool) -> Iter[T] {
        return Iter[T](lambda[src = move(self).stepFn, pred = move(pred), done = Cell[bool](false)]() -> optional[T] {
            if (done.get()) {
                return optional[T]();
            }
            var item = src();
            if (!item.hasValue() || !pred(item.value())) {
                done.set(true);
                return optional[T]();
            }
            return item;
        });
    }

    public func skipWhile(self, pred: func(&const T) -> bool) -> Iter[T] {
        return Iter[T](lambda[src = move(self).stepFn, pred = move(pred), skipping = Cell[bool](true)]() -> optional[T] {
            while (true) {
                var item = src();
                if (!item.hasValue()) {
                    return optional[T]();
                }
                if (!skipping.get() || !pred(item.value())) {
                    skipping.set(false);
                    return item;
                }
            }
        });
    }

    public func stepBy(self, step: usize) -> Iter[T] {
        coreAssert(step != 0);
        return Iter[T](lambda[src = move(self).stepFn, step, first = Cell[bool](true)]() -> optional[T] {
            if (first.get()) {
                first.set(false);
                return src();
            }
            for (var i: usize = 1; i < step; i += 1) {
                if (!src().hasValue()) {
                    return optional[T]();
                }
            }
            return src();
        });
    }

    template[Idx: type = usize]
    public func enumerate(self) -> Iter[tuple[Idx, T]] {
        return Iter[tuple[Idx, T]](lambda[src = move(self).stepFn, idx = Cell[usize](cast[usize](0))]() -> optional[tuple[Idx, T]] {
            var item = src();
            if (!item.hasValue()) {
                return optional[tuple[Idx, T]]();
            }
            const cur = idx.get();
            idx.set(cur + 1);
            return optional[tuple[Idx, T]]((cast[Idx](cur), item.take()));
        });
    }

    template[U: type] where (isMovable(U) && !typeInfo(U).isComptimeOnly)
    public func zip(self, other: Iter[U]) -> Iter[tuple[T, U]] {
        return Iter[tuple[T, U]](lambda[a = move(self).stepFn, b = move(other).stepFn]() -> optional[tuple[T, U]] {
            var lhs = a();
            if (!lhs.hasValue()) {
                return optional[tuple[T, U]]();
            }
            var rhs = b();
            if (!rhs.hasValue()) {
                return optional[tuple[T, U]]();
            }
            return optional[tuple[T, U]]((lhs.take(), rhs.take()));
        });
    }

    public func chain(self, other: Iter[T]) -> Iter[T] {
        return Iter[T](lambda[a = move(self).stepFn, b = move(other).stepFn, onSecond = Cell[bool](false)]() -> optional[T] {
            if (!onSecond.get()) {
                var item = a();
                if (item.hasValue()) {
                    return item;
                }
                onSecond.set(true);
            }
            return b();
        });
    }

    public func inspect(self, f: func(&const T) -> void) -> Iter[T] {
        return Iter[T](lambda[src = move(self).stepFn, f = move(f)]() -> optional[T] {
            var item = src();
            if (item.hasValue()) {
                f(item.value());
            }
            return item;
        });
    }

    public func fuse(self) -> Iter[T] {
        return Iter[T](lambda[src = move(self).stepFn, done = Cell[bool](false)]() -> optional[T] {
            if (done.get()) {
                return optional[T]();
            }
            var item = src();
            if (!item.hasValue()) {
                done.set(true);
            }
            return item;
        });
    }

    template[U: type] where (isMovable(U) && !typeInfo(U).isComptimeOnly)
    public func flatMap(self, f: func(T) -> Iter[U]) -> Iter[U] {
        return Iter[U](lambda[src = move(self).stepFn, f = move(f), inner = Cell[optional[Iter[U]]](optional[Iter[U]]())]() -> optional[U] {
            while (true) {
                const curPtr = inner.asPtr();
                if (curPtr->hasValue()) {
                    var nextVal = curPtr->asMutPtr()->next();
                    if (nextVal.hasValue()) {
                        return nextVal;
                    }
                    inner.set(optional[Iter[U]]());
                }
                var outerItem = src();
                if (!outerItem.hasValue()) {
                    return optional[U]();
                }
                inner.set(optional[Iter[U]](f(outerItem.take())));
            }
        });
    }

    // ---- Consumers ----

    public func forEach(self, f: func(T) -> void) -> void {
        while (true) {
            var item = (self.stepFn)();
            if (!item.hasValue()) {
                break;
            }
            f(item.take());
        }
    }

    template[Acc: type] where (isMovable(Acc) && !typeInfo(Acc).isComptimeOnly)
    public func fold(self, init: Acc, f: func(Acc, T) -> Acc) -> Acc {
        var acc = move(init);
        while (true) {
            var item = (self.stepFn)();
            if (!item.hasValue()) {
                break;
            }
            acc = f(move(acc), item.take());
        }
        return acc;
    }

    template[Acc: type, E: type] where (isMovable(Acc) && isMovable(E) && !typeInfo(Acc).isComptimeOnly && !typeInfo(E).isComptimeOnly)
    public func tryFold(self, init: Acc, f: func(Acc, T) -> Result[Acc, E]) -> Result[Acc, E] {
        var acc = move(init);
        while (true) {
            var item = (self.stepFn)();
            if (!item.hasValue()) {
                return Result[Acc, E].ok(move(acc));
            }
            var step = f(move(acc), item.take());
            if (step.isErr()) {
                return Result[Acc, E].err(step.takeError());
            }
            acc = step.take();
        }
    }

    public func reduce(self, f: func(T, T) -> T) -> optional[T] {
        var first = (self.stepFn)();
        if (!first.hasValue()) {
            return optional[T]();
        }
        var acc = first.take();
        while (true) {
            var item = (self.stepFn)();
            if (!item.hasValue()) {
                break;
            }
            acc = f(move(acc), item.take());
        }
        return optional[T](move(acc));
    }

    public func count(self) -> usize {
        var n: usize = 0;
        while ((self.stepFn)().hasValue()) {
            n += 1;
        }
        return n;
    }

    public func any(self, pred: func(&const T) -> bool) -> bool {
        while (true) {
            var item = (self.stepFn)();
            if (!item.hasValue()) {
                return false;
            }
            if (pred(item.value())) {
                return true;
            }
        }
    }

    public func all(self, pred: func(&const T) -> bool) -> bool {
        while (true) {
            var item = (self.stepFn)();
            if (!item.hasValue()) {
                return true;
            }
            if (!pred(item.value())) {
                return false;
            }
        }
    }

    public func find(self, pred: func(&const T) -> bool) -> optional[T] {
        while (true) {
            var item = (self.stepFn)();
            if (!item.hasValue()) {
                return optional[T]();
            }
            if (pred(item.value())) {
                return item;
            }
        }
    }

    template[U: type] where (isMovable(U) && !typeInfo(U).isComptimeOnly)
    public func findMap(self, f: func(T) -> optional[U]) -> optional[U] {
        while (true) {
            var item = (self.stepFn)();
            if (!item.hasValue()) {
                return optional[U]();
            }
            var mapped = f(item.take());
            if (mapped.hasValue()) {
                return mapped;
            }
        }
    }

    public func position(self, pred: func(&const T) -> bool) -> optional[usize] {
        var idx: usize = 0;
        while (true) {
            var item = (self.stepFn)();
            if (!item.hasValue()) {
                return optional[usize]();
            }
            if (pred(item.value())) {
                return optional[usize](idx);
            }
            idx += 1;
        }
    }

    public func first(self) -> optional[T] {
        return (self.stepFn)();
    }

    public func single(self) -> optional[T] {
        var firstItem = (self.stepFn)();
        if (!firstItem.hasValue()) {
            return optional[T]();
        }
        if ((self.stepFn)().hasValue()) {
            return optional[T]();
        }
        return firstItem;
    }

    public func nth(self, n: usize) -> optional[T] {
        var i: usize = 0;
        while (true) {
            var item = (self.stepFn)();
            if (!item.hasValue()) {
                return optional[T]();
            }
            if (i == n) {
                return item;
            }
            i += 1;
        }
    }

    public func last(self) -> optional[T] {
        var result = optional[T]();
        while (true) {
            var item = (self.stepFn)();
            if (!item.hasValue()) {
                return result;
            }
            result = move(item);
        }
    }

    public func minBy(self, cmp: func(&const T, &const T) -> Ordering) -> optional[T] {
        var best = (self.stepFn)();
        if (!best.hasValue()) {
            return best;
        }
        while (true) {
            var item = (self.stepFn)();
            if (!item.hasValue()) {
                return best;
            }
            if (cmp(item.value(), best.value()) == Ordering.Less) {
                best = move(item);
            }
        }
    }

    public func maxBy(self, cmp: func(&const T, &const T) -> Ordering) -> optional[T] {
        var best = (self.stepFn)();
        if (!best.hasValue()) {
            return best;
        }
        while (true) {
            var item = (self.stepFn)();
            if (!item.hasValue()) {
                return best;
            }
            if (cmp(best.value(), item.value()) == Ordering.Less) {
                best = move(item);
            }
        }
    }

    template[K: type] where (isMovable(K) && hasLt(K) && !typeInfo(K).isComptimeOnly)
    public func minByKey(self, keyFn: func(&const T) -> K) -> optional[T] {
        var best = (self.stepFn)();
        if (!best.hasValue()) {
            return best;
        }
        var bestKey = optional[K](keyFn(best.value()));
        while (true) {
            var item = (self.stepFn)();
            if (!item.hasValue()) {
                return best;
            }
            var k = keyFn(item.value());
            if (k < bestKey.value()) {
                best = move(item);
                bestKey = optional[K](move(k));
            }
        }
    }

    template[K: type] where (isMovable(K) && hasLt(K) && !typeInfo(K).isComptimeOnly)
    public func maxByKey(self, keyFn: func(&const T) -> K) -> optional[T] {
        var best = (self.stepFn)();
        if (!best.hasValue()) {
            return best;
        }
        var bestKey = optional[K](keyFn(best.value()));
        while (true) {
            var item = (self.stepFn)();
            if (!item.hasValue()) {
                return best;
            }
            var k = keyFn(item.value());
            if (bestKey.value() < k) {
                best = move(item);
                bestKey = optional[K](move(k));
            }
        }
    }

    comptime if (hasLt(T)) ${
        public func min(self) -> optional[T] {
            var best = (self.stepFn)();
            if (!best.hasValue()) {
                return best;
            }
            while (true) {
                var item = (self.stepFn)();
                if (!item.hasValue()) {
                    return best;
                }
                if (item.value() < best.value()) {
                    best = move(item);
                }
            }
        }

        public func max(self) -> optional[T] {
            var best = (self.stepFn)();
            if (!best.hasValue()) {
                return best;
            }
            while (true) {
                var item = (self.stepFn)();
                if (!item.hasValue()) {
                    return best;
                }
                if (best.value() < item.value()) {
                    best = move(item);
                }
            }
        }
    }

    comptime if (typeInfo(T).kind == TypeKind.Int || typeInfo(T).kind == TypeKind.UInt || typeInfo(T).kind == TypeKind.Float) ${
        public func sum(self) -> T {
            var total: T = cast[T](0);
            while (true) {
                var item = (self.stepFn)();
                if (!item.hasValue()) {
                    return total;
                }
                total = total + item.take();
            }
        }

        public func product(self) -> T {
            var total: T = cast[T](1);
            while (true) {
                var item = (self.stepFn)();
                if (!item.hasValue()) {
                    return total;
                }
                total = total * item.take();
            }
        }
    }

    template[C: type] where (isMovable(C) && !typeInfo(C).isComptimeOnly)
    public func collect(self) -> C {
        comptime if (hasPublicStaticMethod(C, "__list_builder__")) ${
            var builder = C.__list_builder__(cast[usize](0));
            while (true) {
                var item = (self.stepFn)();
                if (!item.hasValue()) {
                    return builder.__list_finish__();
                }
                builder.__list_push__(item.take());
            }
        } elif (hasPublicStaticMethod(C, "__map_builder__")) ${
            comptime if (typeInfo(T).kind != TypeKind.Tuple || typeInfo(T).tupleElems.len() != 2) ${
                compileError("collect into a map builder requires Iter[tuple[K, V]]");
            } else ${
                var builder = C.__map_builder__(cast[usize](0));
                while (true) {
                    var item = (self.stepFn)();
                    if (!item.hasValue()) {
                        return builder.__map_finish__();
                    }
                    var (k, v) = item.take();
                    builder.__map_insert__(move(k), move(v));
                }
            }
        } else ${
            compileError("collect target type must implement __list_builder__ or __map_builder__ protocol");
        }
    }
}

template[It: type, T: type] where (isMovable(It) && isMovable(T) && !typeInfo(It).isComptimeOnly && !typeInfo(T).isComptimeOnly)
public func iterFrom(it: It) -> Iter[T] {
    return Iter[T](lambda[cell = Cell[It](move(it))]() -> optional[T] {
        return cell.asPtr()->__next__();
    });
}

template[It: type, T: type] where (isMovable(It) && !typeInfo(It).isComptimeOnly && !typeInfo(T).isComptimeOnly)
public func iterFromRef(it: It) -> Iter[*const T] {
    return Iter[*const T](lambda[cell = Cell[It](move(it))]() -> optional[*const T] {
        const p: *const T = cell.asPtr()->__next__();
        if (p == nullptr) {
            return optional[*const T]();
        }
        return optional[*const T](p);
    });
}

template[It: type, T: type] where (isMovable(It) && !typeInfo(It).isComptimeOnly && !typeInfo(T).isComptimeOnly)
public func iterFromMut(it: It) -> Iter[*T] {
    return Iter[*T](lambda[cell = Cell[It](move(it))]() -> optional[*T] {
        const p: *T = cell.asPtr()->__next__();
        if (p == nullptr) {
            return optional[*T]();
        }
        return optional[*T](p);
    });
}

template[T: type] where (isCopyConstructible(T) && isMovable(T) && !typeInfo(T).isComptimeOnly)
public func iterSlice(s: slice[T]) -> Iter[T] {
    return Iter[T].fromSlice(s);
}

public func iterRange(start: i64, end: i64) -> Iter[i64] {
    return Iter[i64](lambda[cur = Cell[i64](start), end]() -> optional[i64] {
        const v = cur.get();
        if (v >= end) {
            return optional[i64]();
        }
        cur.set(v + 1);
        return optional[i64](v);
    });
}

public func iterRangeStep(start: i64, end: i64, step: i64) -> Iter[i64] {
    coreAssert(step != 0);
    const initialDone = (step > 0 && start >= end) || (step < 0 && start <= end);
    return Iter[i64](lambda[state = Cell[tuple[i64, bool]]((start, initialDone)), end, step]() -> optional[i64] {
        const (cur, done) = state.get();
        if (done) {
            return optional[i64]();
        }
        const nextOpt = cur.checkedAdd(step);
        if (!nextOpt.hasValue()) {
            state.set((cur, true));
        } else {
            const next = nextOpt.value();
            const nextDone = (step > 0 && next >= end) || (step < 0 && next <= end);
            state.set((next, nextDone));
        }
        return optional[i64](cur);
    });
}
