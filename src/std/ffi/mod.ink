// std.ffi — Portable C ABI aliases, NUL-terminated CStr/CString, UTF-16 conversions, and DynamicLibrary.

from std.core import Error, Result, fromUtf8, fromUtf8Lossy;
from std.collections import List;
from std.io import IoError, IoErrorKind;

#[abi("C"), linkImport("__ink_cstr_len")]
private func rtCStrLen(ptr: *const u8) -> usize;

#[abi("C"), linkImport("__ink_dylib_open")]
private func rtDylibOpen(pathPtr: *const u8, pathLen: usize, outErr: *i32) -> *u8;

#[abi("C"), linkImport("__ink_dylib_symbol")]
private func rtDylibSymbol(lib: *u8, namePtr: *const u8, nameLen: usize) -> *u8;

#[abi("C"), linkImport("__ink_dylib_close")]
private func rtDylibClose(lib: *u8) -> void;

#[abi("C"), linkImport("__ink_utf8_to_utf16")]
private func rtUtf8ToUtf16(srcPtr: *const u8, srcLen: usize, outBuf: *u16, outCap: usize, outLen: *usize) -> i32;

#[abi("C"), linkImport("__ink_utf16_to_utf8")]
private func rtUtf16ToUtf8(srcPtr: *const u16, srcLen: usize, outBuf: *u8, outCap: usize, outLen: *usize) -> i32;

// ============================================================================
// Portable C ABI type aliases
// ============================================================================

public using CChar = i8;
public using CSChar = i8;
public using CUChar = u8;
public using CShort = i16;
public using CUShort = u16;
public using CInt = i32;
public using CUInt = u32;
public using CLongLong = i64;
public using CULongLong = u64;
public using CSize = usize;
public using CSSize = isize;
public using CPtrDiff = isize;
public using CVoidPtr = *u8;
public using CConstVoidPtr = *const u8;

// ============================================================================
// NulError, CStr, and CString
// ============================================================================

public struct NulError : Error {
    public var nulPosition: usize;

    public func __construct__(&self, nulPosition: usize) -> void {
        self.nulPosition = nulPosition;
    }

    public func message(&const self) -> string {
        return "interior NUL byte found at offset " + self.nulPosition.toString();
    }

    public func code(&const self) -> i32 {
        return 1;
    }
}

public struct CStr {
    private var ptr: *const u8;
    private var byteLen: usize;

    private func __construct__(&self, ptr: *const u8, byteLen: usize) -> void {
        self.ptr = ptr;
        self.byteLen = byteLen;
    }

    public static func fromPtr(ptr: *const u8) -> Self {
        if (ptr == nullptr) {
            return Self(nullptr, 0);
        }
        return Self(ptr, rtCStrLen(ptr));
    }

    public func asPtr(&const self) -> *const u8 {
        return self.ptr;
    }

    public func len(&const self) -> usize {
        return self.byteLen;
    }

    public func isEmpty(&const self) -> bool {
        return self.byteLen == 0;
    }

    public func toBytes(&const self) -> slice[u8] {
        if (self.ptr == nullptr || self.byteLen == 0) {
            return slice[u8].fromRawParts(nullptr, 0);
        }
        return slice[u8].fromRawParts(self.ptr, self.byteLen);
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
}

#[noncopyable]
public struct CString {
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

    public func asCStr(&const self) -> CStr {
        return CStr.fromPtr(self.asPtr());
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

    public func toBytesWithNul(&const self) -> slice[u8] {
        return self.buf.asSlice();
    }

    public func toStringLossy(&const self) -> string {
        return fromUtf8Lossy(self.toBytes());
    }
}

// ============================================================================
// UTF-16 FFI conversion helpers (for Windows Wide-char APIs)
// ============================================================================

public func toUtf16(s: &const string) -> Result[List[u16], IoError] {
    const sb = s.bytes();
    if (sb.len() == 0) {
        return Result[List[u16], IoError].ok(List[u16]());
    }
    var needed: usize = 0;
    const probe = rtUtf8ToUtf16(sb.asPtr(), sb.len(), nullptr, 0, addrOf(needed));
    if (probe == 0) {
        return Result[List[u16], IoError].err(IoError(IoErrorKind.InvalidData, "invalid UTF-8 input"));
    }
    const raw = allocBuffer[u16](needed);
    var written: usize = 0;
    const ok = rtUtf8ToUtf16(sb.asPtr(), sb.len(), raw.asMutPtr(), needed, addrOf(written));
    if (ok != 1) {
        freeBuffer[u16](raw);
        return Result[List[u16], IoError].err(IoError(IoErrorKind.InvalidData, "UTF-8 to UTF-16 conversion failed"));
    }
    var out = List[u16].withCapacity(written);
    for (var i: usize = 0; i < written; i += 1) {
        out.push(raw.getUnchecked(i));
    }
    freeBuffer[u16](raw);
    return Result[List[u16], IoError].ok(move(out));
}

public func toUtf16Z(s: &const string) -> Result[List[u16], IoError] {
    var r = toUtf16(s);
    if (r.isErr()) {
        return r;
    }
    var out = r.take();
    out.push(0);
    return Result[List[u16], IoError].ok(move(out));
}

public func fromUtf16(units: slice[u16]) -> Result[string, IoError] {
    if (units.len() == 0) {
        return Result[string, IoError].ok("");
    }
    var needed: usize = 0;
    const probe = rtUtf16ToUtf8(units.asPtr(), units.len(), nullptr, 0, addrOf(needed));
    if (probe == 0) {
        return Result[string, IoError].err(IoError(IoErrorKind.InvalidData, "invalid UTF-16 surrogate sequence"));
    }
    const raw = allocBuffer[u8](needed);
    var written: usize = 0;
    const ok = rtUtf16ToUtf8(units.asPtr(), units.len(), raw.asMutPtr(), needed, addrOf(written));
    if (ok != 1) {
        freeBuffer[u8](raw);
        return Result[string, IoError].err(IoError(IoErrorKind.InvalidData, "UTF-16 to UTF-8 conversion failed"));
    }
    const view: slice[u8] = raw;
    const s = fromUtf8Lossy(view[0..written]);
    freeBuffer[u8](raw);
    return Result[string, IoError].ok(move(s));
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
            return Result[DynamicLibrary, IoError].err(IoError.fromOsError(err));
        }
        return Result[DynamicLibrary, IoError].ok(DynamicLibrary(h));
    }

    public func isOpen(&const self) -> bool {
        return self.handle != nullptr;
    }

    public func symbolRaw(&const self, name: &const string) -> *u8 {
        if (self.handle == nullptr) {
            return nullptr;
        }
        const nb = name.bytes();
        return rtDylibSymbol(self.handle, nb.asPtr(), nb.len());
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
