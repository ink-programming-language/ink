// std.ffi — Portable C ABI aliases, canonical NUL-terminated CStr/CString, OsString, UTF-16 helpers (via std.unicode), and DynamicLibrary.

from std.core import Debug, Display, Error, Hashable, Hasher, Result, TextSink, compareBytes, fromUtf8, fromUtf8Lossy, trapContractAssertion;
from std.collections import List;
from std.unicode import decodeUtf16, encodeUtf16;
from std.io import IoError, IoErrorKind, ioErrorKindFromCode;

#[abi("C"), linkImport("__ink_os_err_to_io_kind")]
private func rtFfiOsErrToIoKind(osErr: i32) -> u32;

#[abi("C"), linkImport("__ink_dylib_open")]
private func rtDylibOpen(pathPtr: *const u8, pathLen: usize, outErr: *i32) -> *u8;

#[abi("C"), linkImport("__ink_dylib_symbol")]
private func rtDylibSymbol(lib: *u8, namePtr: *const u8, nameLen: usize) -> *u8;

#[abi("C"), linkImport("__ink_dylib_symbol_checked")]
private func rtDylibSymbolChecked(lib: *u8, namePtr: *const u8, nameLen: usize, outSym: **u8, outErr: *i32) -> i32;

#[abi("C"), linkImport("__ink_dylib_last_error")]
private func rtDylibLastError(outBuf: *u8, outCap: usize) -> usize;

#[abi("C"), linkImport("__ink_dylib_close")]
private func rtDylibClose(lib: *u8) -> void;

private func dylibErrorFromOs(osErr: i32) -> IoError {
    var buf: array[u8, 512] = [0; 512];
    const out: mut_slice[u8] = buf;
    const len = rtDylibLastError(out.asMutPtr(), 512);
    if (len > 0) {
        const view: slice[u8] = buf;
        const kind = if (osErr != 0) ioErrorKindFromCode(rtFfiOsErrToIoKind(osErr)) else IoErrorKind.Other;
        return IoError(kind, fromUtf8Lossy(view[0..len]), osErr);
    }
    return IoError.fromOsError(osErr);
}

// ============================================================================
// Target-accurate C ABI type aliases
// ============================================================================

#if ((target.os == TargetOS.Linux && target.arch == TargetArch.AArch64) || target.arch == TargetArch.RiscV32 || target.arch == TargetArch.RiscV64 || (target.os == TargetOS.None && target.arch == TargetArch.AArch64))
public using CChar = u8;
#else
public using CChar = i8;
#endif

public using CSChar = i8;
public using CUChar = u8;
public using CShort = i16;
public using CUShort = u16;
public using CInt = i32;
public using CUInt = u32;

#if (target.os == TargetOS.Windows)
public using CLong = i32;
public using CULong = u32;
public using CWChar = u16;
#elif (target.pointerWidth == 64)
public using CLong = i64;
public using CULong = u64;
public using CWChar = i32;
#else
public using CLong = i32;
public using CULong = u32;
public using CWChar = i32;
#endif

public using CLongLong = i64;
public using CULongLong = u64;
public using CFloat = f32;
public using CDouble = f64;
public using CBool = bool;
public using CSize = usize;
public using CSSize = isize;
public using CIntPtr = isize;
public using CUIntPtr = usize;
public using CPtrDiff = isize;
public using CVoidPtr = *u8;
public using CConstVoidPtr = *const u8;

// ============================================================================
// NulError, CStr, CString, and OsString
// ============================================================================

public struct NulError : Error, Display, Debug {
    public const nulPosition: usize;

    public func __construct__(&self, nulPosition: usize) -> void {
        self.nulPosition = nulPosition;
    }

    public func message(&const self) -> string {
        return "interior NUL byte found at offset " + self.nulPosition.toString();
    }

    public func code(&const self) -> i32 { return 1; }

    public func formatTo(&const self, out: &TextSink) -> void {
        out.writeStr(self.message());
    }

    public func debugTo(&const self, out: &TextSink) -> void {
        out.writeStr("NulError(nulPosition=");
        out.writeStr(self.nulPosition.toString());
        out.writeStr(")");
    }

    public func __eq__(&const self, other: &const Self) -> bool {
        return self.nulPosition == other.nulPosition;
    }
}

public struct CStr : Display, Debug, Hashable {
    private var ptr: *const u8;
    private var byteLen: usize;

    func __construct__(&self, ptr: *const u8, byteLen: usize) -> void {
        self.ptr = ptr;
        self.byteLen = byteLen;
    }

    // Traps if ptr is null; use CStr.fromPtrChecked(ptr) for nullable C pointers.
    public static func fromPtr(ptr: *const u8) -> Self {
        if (ptr == nullptr) {
            trapContractAssertion();
        }
        var n: usize = 0;
        while (*ptr.add(cast[isize](n)) != 0) {
            n += 1;
        }
        return Self(ptr, n);
    }

    public static func fromPtrChecked(ptr: *const u8) -> optional[Self] {
        if (ptr == nullptr) {
            return optional[Self]();
        }
        var n: usize = 0;
        while (*ptr.add(cast[isize](n)) != 0) {
            n += 1;
        }
        return optional[Self](Self(ptr, n));
    }

    public func asPtr(&const self) -> *const u8 { return self.ptr; }
    public func len(&const self) -> usize { return self.byteLen; }
    public func isEmpty(&const self) -> bool { return self.byteLen == 0; }

    public func toBytes(&const self) -> slice[u8] {
        if (self.ptr == nullptr || self.byteLen == 0) {
            return slice[u8].fromRawParts(nullptr, 0);
        }
        return slice[u8].fromRawParts(self.ptr, self.byteLen);
    }

    public func asBytes(&const self) -> slice[u8] {
        return self.toBytes();
    }

    public func toBytesWithNul(&const self) -> slice[u8] {
        if (self.ptr == nullptr) {
            return slice[u8].fromRawParts(nullptr, 0);
        }
        return slice[u8].fromRawParts(self.ptr, self.byteLen + 1);
    }

    public func toString(&const self) -> Result[string, IoError] {
        var r = fromUtf8(self.toBytes());
        if (r.isErr()) {
            return Result[string, IoError].err(IoError(IoErrorKind.InvalidData, r.error().message()));
        }
        return Result[string, IoError].ok(r.take());
    }

    public func toStringLossy(&const self) -> string {
        return fromUtf8Lossy(self.toBytes());
    }

    public func formatTo(&const self, out: &TextSink) -> void {
        out.writeStr(self.toStringLossy());
    }

    public func debugTo(&const self, out: &TextSink) -> void {
        out.writeStr("CStr(\"");
        out.writeStr(self.toStringLossy());
        out.writeStr("\")");
    }

    public func hash(&const self, hasher: &Hasher) -> void {
        hasher.write(self.toBytes());
    }

    public func __eq__(&const self, other: &const Self) -> bool {
        if (self.byteLen != other.byteLen) {
            return false;
        }
        if (self.byteLen == 0) {
            return true;
        }
        return compareBytes(self.ptr, other.ptr, self.byteLen) == 0;
    }
}

#[noncopyable]
public struct CString : Display, Debug, Hashable {
    private var buf: List[u8];

    private func __construct__(&self, buf: List[u8]) -> void {
        self.buf = move(buf);
    }

    public static func fromBytes(bytes: slice[u8]) -> Result[CString, NulError] {
        const n = bytes.len();
        for (var i: usize = 0; i < n; i += 1) {
            if (bytes.getUnchecked(i) == 0) {
                return Result[CString, NulError].err(NulError(i));
            }
        }
        var out = List[u8].withCapacity(n + 1);
        out.extendFromSlice(bytes);
        out.push(0);
        return Result[CString, NulError].ok(CString(move(out)));
    }

    public static func fromString(s: &const string) -> Result[CString, NulError] {
        return Self.fromBytes(s.bytes());
    }

    public func asPtr(&const self) -> *const u8 {
        return self.buf.asSlice().asPtr();
    }

    // O(1) view using stored length without rescanning for NUL.
    public func asCStr(&const self) -> CStr {
        return CStr(self.asPtr(), self.len());
    }

    public func len(&const self) -> usize {
        return if (self.buf.len() > 0) (self.buf.len() - 1) else cast[usize](0);
    }

    public func isEmpty(&const self) -> bool {
        return self.len() == 0;
    }

    public func toBytes(&const self) -> slice[u8] {
        const n = self.len();
        if (n == 0) {
            return slice[u8].fromRawParts(nullptr, 0);
        }
        return self.buf.asSlice()[0..n];
    }

    public func asBytes(&const self) -> slice[u8] {
        return self.toBytes();
    }

    public func toBytesWithNul(&const self) -> slice[u8] {
        return self.buf.asSlice();
    }

    public func toString(&const self) -> Result[string, IoError] {
        return self.asCStr().toString();
    }

    public func toStringLossy(&const self) -> string {
        return fromUtf8Lossy(self.toBytes());
    }

    public func clone(&const self) -> Self {
        return Self(self.buf.clone());
    }

    public func formatTo(&const self, out: &TextSink) -> void {
        out.writeStr(self.toStringLossy());
    }

    public func debugTo(&const self, out: &TextSink) -> void {
        out.writeStr("CString(\"");
        out.writeStr(self.toStringLossy());
        out.writeStr("\")");
    }

    public func hash(&const self, hasher: &Hasher) -> void {
        hasher.write(self.toBytes());
    }

    public func __eq__(&const self, other: &const Self) -> bool {
        return self.asCStr() == other.asCStr();
    }
}

// Owned platform-native OS string capable of preserving arbitrary non-UTF-8 byte sequences.
#[noncopyable]
public struct OsString : Display, Debug, Hashable {
    private var bytes: List[u8];

    public func __construct__(&self) -> void {
        self.bytes = List[u8]();
    }

    public static func fromBytes(data: slice[u8]) -> Self {
        var out = Self();
        out.bytes.extendFromSlice(data);
        return out;
    }

    public static func fromString(s: &const string) -> Self {
        return Self.fromBytes(s.bytes());
    }

    public func len(&const self) -> usize { return self.bytes.len(); }
    public func isEmpty(&const self) -> bool { return self.bytes.isEmpty(); }
    public func asBytes(&const self) -> slice[u8] { return self.bytes.asSlice(); }

    public func pushBytes(&self, data: slice[u8]) -> void {
        self.bytes.extendFromSlice(data);
    }

    public func pushStr(&self, s: &const string) -> void {
        self.bytes.extendFromSlice(s.bytes());
    }

    public func toString(&const self) -> Result[string, IoError] {
        var r = fromUtf8(self.bytes.asSlice());
        if (r.isErr()) {
            return Result[string, IoError].err(IoError(IoErrorKind.InvalidData, r.error().message()));
        }
        return Result[string, IoError].ok(r.take());
    }

    public func toStringLossy(&const self) -> string {
        return fromUtf8Lossy(self.bytes.asSlice());
    }

    public func clone(&const self) -> Self {
        var out = Self();
        out.bytes = self.bytes.clone();
        return out;
    }

    public func formatTo(&const self, out: &TextSink) -> void {
        out.writeStr(self.toStringLossy());
    }

    public func debugTo(&const self, out: &TextSink) -> void {
        out.writeStr("OsString(\"");
        out.writeStr(self.toStringLossy());
        out.writeStr("\")");
    }

    public func hash(&const self, hasher: &Hasher) -> void {
        hasher.write(self.bytes.asSlice());
    }

    public func __eq__(&const self, other: &const Self) -> bool {
        return self.bytes == other.bytes;
    }
}

// ============================================================================
// UTF-16 FFI conversion helpers (backed by std.unicode, zero C PAL duplication)
// ============================================================================

public func toUtf16(s: &const string) -> Result[List[u16], IoError] {
    return Result[List[u16], IoError].ok(encodeUtf16(s));
}

public func toUtf16Z(s: &const string) -> Result[List[u16], IoError] {
    const bytes = s.bytes();
    for (var i: usize = 0; i < bytes.len(); i += 1) {
        if (bytes.getUnchecked(i) == 0) {
            return Result[List[u16], IoError].err(IoError(IoErrorKind.InvalidInput, "interior NUL code unit in UTF-16 string"));
        }
    }
    var out = List[u16].withCapacity(bytes.len() + 1);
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
    out.push(0);
    return Result[List[u16], IoError].ok(move(out));
}

public func fromUtf16(units: slice[u16]) -> Result[string, IoError] {
    var decoded = decodeUtf16(units);
    if (decoded.isErr()) {
        return Result[string, IoError].err(IoError(IoErrorKind.InvalidData, decoded.error().message()));
    }
    return Result[string, IoError].ok(decoded.take());
}

// ============================================================================
// DynamicLibrary — RAII runtime shared-library loader (LoadLibrary / dlopen)
// ============================================================================

#[noncopyable]
public struct DynamicLibrary {
    private var handle: *u8;

    private func __construct__(&self, handle: *u8) -> void {
        self.handle = handle;
    }

    public static func open(path: &const string) -> Result[DynamicLibrary, IoError] {
        const pb = path.bytes();
        var err: i32 = 0;
        const h = rtDylibOpen(pb.asPtr(), pb.len(), addrOf(err));
        if (h == nullptr) {
            return Result[DynamicLibrary, IoError].err(dylibErrorFromOs(err));
        }
        return Result[DynamicLibrary, IoError].ok(DynamicLibrary(h));
    }

    public func isOpen(&const self) -> bool { return self.handle != nullptr; }

    public func symbolRaw(&const self, name: &const string) -> *u8 {
        if (self.handle == nullptr) {
            return nullptr;
        }
        const nb = name.bytes();
        return rtDylibSymbol(self.handle, nb.asPtr(), nb.len());
    }

    public func symbolChecked(&const self, name: &const string) -> Result[*u8, IoError] {
        if (self.handle == nullptr) {
            return Result[*u8, IoError].err(IoError(IoErrorKind.InvalidInput, "dynamic library is closed"));
        }
        const nb = name.bytes();
        var sym: *u8 = nullptr;
        var err: i32 = 0;
        if (rtDylibSymbolChecked(self.handle, nb.asPtr(), nb.len(), addrOf(sym), addrOf(err)) != 0) {
            return Result[*u8, IoError].err(dylibErrorFromOs(err));
        }
        return Result[*u8, IoError].ok(sym);
    }

    template[Fn: type]
    public func symbol(&const self, name: &const string) -> Result[Fn, IoError] {
        comptime if (typeInfo(Fn).kind != TypeKind.Func || !typeInfo(Fn).isFuncPtr) ${
            compileError("DynamicLibrary.symbol[Fn] requires Fn to be a function pointer type");
        }
        var raw = self.symbolChecked(name);
        if (raw.isErr()) {
            return Result[Fn, IoError].err(raw.takeError());
        }
        return Result[Fn, IoError].ok(bitCast[Fn](raw.value()));
    }

    public func close(&self) -> void {
        if (self.handle != nullptr) {
            rtDylibClose(self.handle);
            self.handle = nullptr;
        }
    }

    public func __move_assign__(&self, other: &Self) -> void {
        if (addrOf(self) == addrOf(other)) {
            return;
        }
        self.close();
        self.handle = other.handle;
        other.handle = nullptr;
    }

    public func __deinit__(&self) -> void {
        self.close();
    }
}
