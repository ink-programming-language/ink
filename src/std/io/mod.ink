// std.io — Reader, Writer, Seeker, Closer, BufReader[R], BufWriter[W], LineWriter[W], LimitReader[R], ByteBuffer, Cursor, standard streams, PAL helpers, and print helpers.

from std.core import Debug, Display, Error, Result, TextSink, copyNonOverlapping, copyOverlapping, fromUtf8, fromUtf8Lossy;
from std.collections import List;
from std.fmt import StringBuilder, formatTo;

#[abi("C"), linkImport("__ink_os_err_to_io_kind")]
private func rtOsErrToIoKind(osErr: i32) -> u32;

#[abi("C"), linkImport("__ink_os_err_message")]
private func rtOsErrMessage(osErr: i32, outBuf: *u8, outCap: usize) -> usize;

#[abi("C"), linkImport("__ink_io_stdin_read")]
private func rtStdinRead(buf: *u8, len: usize, outErr: *i32) -> isize;

#[abi("C"), linkImport("__ink_io_stdout_write")]
private func rtStdoutWrite(buf: *const u8, len: usize, outErr: *i32) -> isize;

#[abi("C"), linkImport("__ink_io_stdout_flush")]
private func rtStdoutFlush(outErr: *i32) -> i32;

#[abi("C"), linkImport("__ink_io_stderr_write")]
private func rtStderrWrite(buf: *const u8, len: usize, outErr: *i32) -> isize;

#[abi("C"), linkImport("__ink_io_stderr_flush")]
private func rtStderrFlush(outErr: *i32) -> i32;

#[abi("C"), linkImport("__ink_io_is_tty")]
private func rtIsTty(streamId: u32) -> bool;

// ============================================================================
// IoErrorKind & IoError
// ============================================================================

public enum IoErrorKind {
    case NotFound = 0, PermissionDenied = 1, ConnectionRefused = 2, ConnectionReset = 3;
    case ConnectionAborted = 4, NotConnected = 5, AddrInUse = 6, AddrNotAvailable = 7;
    case BrokenPipe = 8, AlreadyExists = 9, WouldBlock = 10, InvalidInput = 11;
    case InvalidData = 12, TimedOut = 13, WriteZero = 14, Interrupted = 15;
    case UnexpectedEof = 16, Unsupported = 17, OutOfMemory = 18, Other = 19;
    case DirectoryNotEmpty = 20, IsADirectory = 21, NotADirectory = 22, StorageFull = 23;
    case ReadOnlyFilesystem = 24, FileTooLarge = 25, CrossesDevices = 26;
}

public func ioErrorKindFromCode(code: u32) -> IoErrorKind {
    switch (code) {
        case 0: { return IoErrorKind.NotFound; }
        case 1: { return IoErrorKind.PermissionDenied; }
        case 2: { return IoErrorKind.ConnectionRefused; }
        case 3: { return IoErrorKind.ConnectionReset; }
        case 4: { return IoErrorKind.ConnectionAborted; }
        case 5: { return IoErrorKind.NotConnected; }
        case 6: { return IoErrorKind.AddrInUse; }
        case 7: { return IoErrorKind.AddrNotAvailable; }
        case 8: { return IoErrorKind.BrokenPipe; }
        case 9: { return IoErrorKind.AlreadyExists; }
        case 10: { return IoErrorKind.WouldBlock; }
        case 11: { return IoErrorKind.InvalidInput; }
        case 12: { return IoErrorKind.InvalidData; }
        case 13: { return IoErrorKind.TimedOut; }
        case 14: { return IoErrorKind.WriteZero; }
        case 15: { return IoErrorKind.Interrupted; }
        case 16: { return IoErrorKind.UnexpectedEof; }
        case 17: { return IoErrorKind.Unsupported; }
        case 18: { return IoErrorKind.OutOfMemory; }
        case 20: { return IoErrorKind.DirectoryNotEmpty; }
        case 21: { return IoErrorKind.IsADirectory; }
        case 22: { return IoErrorKind.NotADirectory; }
        case 23: { return IoErrorKind.StorageFull; }
        case 24: { return IoErrorKind.ReadOnlyFilesystem; }
        case 25: { return IoErrorKind.FileTooLarge; }
        case 26: { return IoErrorKind.CrossesDevices; }
        default: { return IoErrorKind.Other; }
    }
}

private func ioErrorKindName(kind: IoErrorKind) -> string {
    switch (kind) {
        case IoErrorKind.NotFound: { return "NotFound"; }
        case IoErrorKind.PermissionDenied: { return "PermissionDenied"; }
        case IoErrorKind.ConnectionRefused: { return "ConnectionRefused"; }
        case IoErrorKind.ConnectionReset: { return "ConnectionReset"; }
        case IoErrorKind.ConnectionAborted: { return "ConnectionAborted"; }
        case IoErrorKind.NotConnected: { return "NotConnected"; }
        case IoErrorKind.AddrInUse: { return "AddrInUse"; }
        case IoErrorKind.AddrNotAvailable: { return "AddrNotAvailable"; }
        case IoErrorKind.BrokenPipe: { return "BrokenPipe"; }
        case IoErrorKind.AlreadyExists: { return "AlreadyExists"; }
        case IoErrorKind.WouldBlock: { return "WouldBlock"; }
        case IoErrorKind.InvalidInput: { return "InvalidInput"; }
        case IoErrorKind.InvalidData: { return "InvalidData"; }
        case IoErrorKind.TimedOut: { return "TimedOut"; }
        case IoErrorKind.WriteZero: { return "WriteZero"; }
        case IoErrorKind.Interrupted: { return "Interrupted"; }
        case IoErrorKind.UnexpectedEof: { return "UnexpectedEof"; }
        case IoErrorKind.Unsupported: { return "Unsupported"; }
        case IoErrorKind.OutOfMemory: { return "OutOfMemory"; }
        case IoErrorKind.Other: { return "Other"; }
        case IoErrorKind.DirectoryNotEmpty: { return "DirectoryNotEmpty"; }
        case IoErrorKind.IsADirectory: { return "IsADirectory"; }
        case IoErrorKind.NotADirectory: { return "NotADirectory"; }
        case IoErrorKind.StorageFull: { return "StorageFull"; }
        case IoErrorKind.ReadOnlyFilesystem: { return "ReadOnlyFilesystem"; }
        case IoErrorKind.FileTooLarge: { return "FileTooLarge"; }
        case IoErrorKind.CrossesDevices: { return "CrossesDevices"; }
    }
}

public struct IoError : Error, Display, Debug {
    public var kind: IoErrorKind;
    public var osCode: i32;
    public var msg: string;

    public func __construct__(&self, kind: IoErrorKind, msg: string, osCode: i32 = 0) -> void {
        self.kind = kind;
        self.osCode = osCode;
        self.msg = move(msg);
    }

    public static func fromOsError(osErr: i32) -> Self {
        const kind = ioErrorKindFromCode(rtOsErrToIoKind(osErr));
        var buf: array[u8, 512] = [0; 512];
        const out: mut_slice[u8] = buf;
        const len = rtOsErrMessage(osErr, out.asMutPtr(), 512);
        const view: slice[u8] = buf;
        var text = fromUtf8Lossy(view[0..len]);
        if (text.isEmpty()) {
            text = "os error " + osErr.toString();
        }
        return Self(kind, move(text), osErr);
    }

    public func rawOsError(&const self) -> optional[i32] {
        if (self.osCode != 0) {
            return optional[i32](self.osCode);
        }
        return optional[i32]();
    }

    public func message(&const self) -> string {
        return self.msg;
    }

    // Positive codes are raw OS error numbers; negative codes identify synthetic IoErrorKind values without collision.
    public func code(&const self) -> i32 {
        if (self.osCode != 0) {
            return self.osCode;
        }
        return -(cast[i32](self.kind) + 1);
    }

    public func formatTo(&const self, out: &TextSink) -> void {
        out.writeStr(self.msg);
    }

    public func debugTo(&const self, out: &TextSink) -> void {
        out.writeStr("IoError(kind=");
        out.writeStr(ioErrorKindName(self.kind));
        if (self.osCode != 0) {
            out.writeStr(", osCode=");
            out.writeStr(self.osCode.toString());
        }
        out.writeStr(", msg=\"");
        out.writeStr(self.msg);
        out.writeStr("\")");
    }

    public func __eq__(&const self, other: &const Self) -> bool {
        return self.kind == other.kind && self.osCode == other.osCode && self.msg == other.msg;
    }
}

// ============================================================================
// Shared PAL result & probe-grow-retry helpers (reused by std.fs, std.env, etc.)
// ============================================================================

public func checkOsUnit(rc: i32, osErr: i32) -> Result[tuple[], IoError] {
    if (rc != 0) {
        return Result[tuple[], IoError].err(IoError.fromOsError(osErr));
    }
    return Result[tuple[], IoError].ok(());
}

public func checkOsSize(rc: isize, osErr: i32) -> Result[usize, IoError] {
    if (rc < 0) {
        return Result[usize, IoError].err(IoError.fromOsError(osErr));
    }
    return Result[usize, IoError].ok(cast[usize](rc));
}

public func queryPalString(probe: func(*u8, usize, *usize, *i32) -> i32, initialCap: usize = 512) -> Result[string, IoError] {
    var stackBuf: array[u8, 512] = [0; 512];
    const stackMut: mut_slice[u8] = stackBuf;
    var outLen: usize = 0;
    var err: i32 = 0;
    const fastStatus = probe(stackMut.asMutPtr(), 512, addrOf(outLen), addrOf(err));
    if (fastStatus == 1) {
        const view: slice[u8] = stackBuf;
        return Result[string, IoError].ok(fromUtf8Lossy(view[0..outLen]));
    }
    if (!(fastStatus == -1 && outLen > 512)) {
        return Result[string, IoError].err(IoError.fromOsError(err));
    }
    var cap = if (outLen.saturatingAdd(16) > initialCap) outLen.saturatingAdd(16) else initialCap;
    while (true) {
        const buf = allocBuffer[u8](cap);
        outLen = 0;
        err = 0;
        const status = probe(buf.asMutPtr(), cap, addrOf(outLen), addrOf(err));
        if (status == -1 && outLen > cap) {
            freeBuffer[u8](buf);
            cap = outLen.saturatingAdd(16);
            continue;
        }
        if (status != 1) {
            freeBuffer[u8](buf);
            return Result[string, IoError].err(IoError.fromOsError(err));
        }
        const view: slice[u8] = buf;
        const s = fromUtf8Lossy(view[0..outLen]);
        freeBuffer[u8](buf);
        return Result[string, IoError].ok(move(s));
    }
}

public func queryPalOptionalString(probe: func(*u8, usize, *usize) -> i32, initialCap: usize = 256) -> optional[string] {
    var stackBuf: array[u8, 256] = [0; 256];
    const stackMut: mut_slice[u8] = stackBuf;
    var outLen: usize = 0;
    const fastStatus = probe(stackMut.asMutPtr(), 256, addrOf(outLen));
    if (fastStatus == 1) {
        const view: slice[u8] = stackBuf;
        return optional[string](fromUtf8Lossy(view[0..outLen]));
    }
    if (!(fastStatus == -1 && outLen > 256)) {
        return optional[string]();
    }
    var cap = if (outLen.saturatingAdd(16) > initialCap) outLen.saturatingAdd(16) else initialCap;
    while (true) {
        const buf = allocBuffer[u8](cap);
        outLen = 0;
        const status = probe(buf.asMutPtr(), cap, addrOf(outLen));
        if (status == -1 && outLen > cap) {
            freeBuffer[u8](buf);
            cap = outLen.saturatingAdd(16);
            continue;
        }
        if (status != 1) {
            freeBuffer[u8](buf);
            return optional[string]();
        }
        const view: slice[u8] = buf;
        const s = fromUtf8Lossy(view[0..outLen]);
        freeBuffer[u8](buf);
        return optional[string](move(s));
    }
}

// ============================================================================
// Core I/O interfaces
// ============================================================================

public enum SeekOrigin {
    case Start = 0, Current = 1, End = 2;
}

public struct SeekFrom {
    public var origin: SeekOrigin;
    public var offset: i64;
    public var startPos: u64;

    public static func start(pos: u64) -> Self {
        return Self(origin = SeekOrigin.Start, offset = if (pos <= cast[u64](i64.MAX)) cast[i64](pos) else i64.MAX, startPos = pos);
    }

    public static func current(delta: i64) -> Self {
        return Self(origin = SeekOrigin.Current, offset = delta, startPos = 0);
    }

    public static func end(delta: i64) -> Self {
        return Self(origin = SeekOrigin.End, offset = delta, startPos = 0);
    }
}

private func computeSeekTarget(currentPos: usize, totalLen: usize, pos: SeekFrom) -> Result[usize, IoError] {
    switch (pos.origin) {
        case SeekOrigin.Start: {
            if (pos.startPos > cast[u64](usize.MAX)) {
                return Result[usize, IoError].err(IoError(IoErrorKind.InvalidInput, "seek position exceeds address space"));
            }
            return Result[usize, IoError].ok(cast[usize](pos.startPos));
        }
        case SeekOrigin.Current: {
            if (currentPos > cast[usize](i64.MAX)) {
                return Result[usize, IoError].err(IoError(IoErrorKind.InvalidInput, "seek position overflow"));
            }
            const base = cast[i64](currentPos);
            const nextOpt = base.checkedAdd(pos.offset);
            if (!nextOpt.hasValue() || nextOpt.value() < 0 || cast[u64](nextOpt.value()) > cast[u64](usize.MAX)) {
                return Result[usize, IoError].err(IoError(IoErrorKind.InvalidInput, "seek before start or overflow"));
            }
            return Result[usize, IoError].ok(cast[usize](nextOpt.value()));
        }
        case SeekOrigin.End: {
            if (totalLen > cast[usize](i64.MAX)) {
                return Result[usize, IoError].err(IoError(IoErrorKind.InvalidInput, "seek position overflow"));
            }
            const base = cast[i64](totalLen);
            const nextOpt = base.checkedAdd(pos.offset);
            if (!nextOpt.hasValue() || nextOpt.value() < 0 || cast[u64](nextOpt.value()) > cast[u64](usize.MAX)) {
                return Result[usize, IoError].err(IoError(IoErrorKind.InvalidInput, "seek before start or overflow"));
            }
            return Result[usize, IoError].ok(cast[usize](nextOpt.value()));
        }
    }
}

public interface Reader {
    func read(&self, buf: mut_slice[u8]) -> Result[usize, IoError];
}

public interface Writer {
    func write(&self, buf: slice[u8]) -> Result[usize, IoError];
    func flush(&self) -> Result[tuple[], IoError];
}

public interface Seeker {
    func seek(&self, pos: SeekFrom) -> Result[u64, IoError];
}

public interface Closer {
    func close(&self) -> Result[tuple[], IoError];
}

public interface BufRead : Reader {
    func readLine(&self) -> Result[optional[string], IoError];
}

// Non-owning adapters allowing BufReader/BufWriter/LimitReader to wrap borrowed &Reader / &Writer.
public struct BorrowedReader : Reader {
    private var inner: *Reader;

    public func __construct__(&self, inner: &Reader) -> void {
        self.inner = &inner;
    }

    public func read(&self, buf: mut_slice[u8]) -> Result[usize, IoError] {
        return self.inner->read(buf);
    }
}

public struct BorrowedWriter : Writer {
    private var inner: *Writer;

    public func __construct__(&self, inner: &Writer) -> void {
        self.inner = &inner;
    }

    public func write(&self, buf: slice[u8]) -> Result[usize, IoError] {
        return self.inner->write(buf);
    }

    public func flush(&self) -> Result[tuple[], IoError] {
        return self.inner->flush();
    }
}

// ============================================================================
// Stream helper functions
// ============================================================================

public func writeAll(dst: &Writer, data: slice[u8]) -> Result[tuple[], IoError] {
    var offset: usize = 0;
    const total = data.len();
    while (offset < total) {
        var r = dst.write(data[offset..total]);
        if (r.isErr()) {
            const err = r.takeError();
            if (err.kind == IoErrorKind.Interrupted) {
                continue;
            }
            return Result[tuple[], IoError].err(move(err));
        }
        const n = r.value();
        if (n == 0) {
            return Result[tuple[], IoError].err(IoError(IoErrorKind.WriteZero, "failed to write whole buffer"));
        }
        offset += n;
    }
    return Result[tuple[], IoError].ok(());
}

public func readExact(src: &Reader, buf: mut_slice[u8]) -> Result[tuple[], IoError] {
    var offset: usize = 0;
    const total = buf.len();
    while (offset < total) {
        var r = src.read(buf[offset..total]);
        if (r.isErr()) {
            const err = r.takeError();
            if (err.kind == IoErrorKind.Interrupted) {
                continue;
            }
            return Result[tuple[], IoError].err(move(err));
        }
        const n = r.value();
        if (n == 0) {
            return Result[tuple[], IoError].err(IoError(IoErrorKind.UnexpectedEof, "unexpected end of stream"));
        }
        offset += n;
    }
    return Result[tuple[], IoError].ok(());
}

public func readAll(src: &Reader) -> Result[List[u8], IoError] {
    var out = List[u8]();
    var chunk: array[u8, 16384] = [0; 16384];
    const chunkMut: mut_slice[u8] = chunk;
    const chunkView: slice[u8] = chunk;
    while (true) {
        var r = src.read(chunkMut);
        if (r.isErr()) {
            const err = r.takeError();
            if (err.kind == IoErrorKind.Interrupted) {
                continue;
            }
            return Result[List[u8], IoError].err(move(err));
        }
        const n = r.value();
        if (n == 0) {
            break;
        }
        out.extendFromSlice(chunkView[0..n]);
    }
    return Result[List[u8], IoError].ok(move(out));
}

public func readToString(src: &Reader) -> Result[string, IoError] {
    var raw = readAll(src);
    if (raw.isErr()) {
        return Result[string, IoError].err(raw.takeError());
    }
    const bytes = raw.take();
    var parsed = fromUtf8(bytes.asSlice());
    if (parsed.isErr()) {
        return Result[string, IoError].err(IoError(IoErrorKind.InvalidData, parsed.error().message()));
    }
    return Result[string, IoError].ok(parsed.take());
}

public func copy(dst: &Writer, src: &Reader) -> Result[u64, IoError] {
    var total: u64 = 0;
    var chunk: array[u8, 8192] = [0; 8192];
    const chunkMut: mut_slice[u8] = chunk;
    const chunkView: slice[u8] = chunk;
    while (true) {
        var r = src.read(chunkMut);
        if (r.isErr()) {
            const err = r.takeError();
            if (err.kind == IoErrorKind.Interrupted) {
                continue;
            }
            return Result[u64, IoError].err(move(err));
        }
        const n = r.value();
        if (n == 0) {
            break;
        }
        var w = writeAll(dst, chunkView[0..n]);
        if (w.isErr()) {
            return Result[u64, IoError].err(w.takeError());
        }
        total += cast[u64](n);
    }
    return Result[u64, IoError].ok(total);
}

// ============================================================================
// Standard Streams: Stdin, Stdout, Stderr & print / println helpers
// ============================================================================

public struct Stdin : Reader {
    public func __construct__(&self) -> void {}

    public func read(&self, buf: mut_slice[u8]) -> Result[usize, IoError] {
        if (buf.len() == 0) {
            return Result[usize, IoError].ok(0);
        }
        var err: i32 = 0;
        const n = rtStdinRead(buf.asMutPtr(), buf.len(), addrOf(err));
        return checkOsSize(n, err);
    }

    public func isTty(&const self) -> bool {
        return rtIsTty(0);
    }
}

private func stdStreamWrite(isStderr: bool, buf: slice[u8]) -> Result[usize, IoError] {
    if (buf.len() == 0) {
        return Result[usize, IoError].ok(0);
    }
    var err: i32 = 0;
    const n = if (isStderr) rtStderrWrite(buf.asPtr(), buf.len(), addrOf(err)) else rtStdoutWrite(buf.asPtr(), buf.len(), addrOf(err));
    return checkOsSize(n, err);
}

private func stdStreamFlush(isStderr: bool) -> Result[tuple[], IoError] {
    var err: i32 = 0;
    const rc = if (isStderr) rtStderrFlush(addrOf(err)) else rtStdoutFlush(addrOf(err));
    return checkOsUnit(rc, err);
}

public struct Stdout : Writer, TextSink {
    public func __construct__(&self) -> void {}
    public func write(&self, buf: slice[u8]) -> Result[usize, IoError] { return stdStreamWrite(false, buf); }
    public func flush(&self) -> Result[tuple[], IoError] { return stdStreamFlush(false); }
    public func writeBytes(&self, bytes: slice[u8]) -> void { _ = writeAll(self, bytes); }
    public func writeStr(&self, s: &const string) -> void { _ = writeAll(self, s.bytes()); }
    public func isTty(&const self) -> bool { return rtIsTty(1); }
}

public struct Stderr : Writer, TextSink {
    public func __construct__(&self) -> void {}
    public func write(&self, buf: slice[u8]) -> Result[usize, IoError] { return stdStreamWrite(true, buf); }
    public func flush(&self) -> Result[tuple[], IoError] { return stdStreamFlush(true); }
    public func writeBytes(&self, bytes: slice[u8]) -> void { _ = writeAll(self, bytes); }
    public func writeStr(&self, s: &const string) -> void { _ = writeAll(self, s.bytes()); }
    public func isTty(&const self) -> bool { return rtIsTty(2); }
}

public func stdin() -> Stdin { return Stdin(); }
public func stdout() -> Stdout { return Stdout(); }
public func stderr() -> Stderr { return Stderr(); }

public func print(s: &const string) -> void {
    var out = Stdout();
    _ = writeAll(out, s.bytes());
}

public func println(s: &const string) -> void {
    const bytes = s.bytes();
    const n = bytes.len();
    var out = Stdout();
    if (n < 256) {
        var stackBuf: array[u8, 256] = [0; 256];
        const m: mut_slice[u8] = stackBuf;
        if (n > 0) {
            copyNonOverlapping[u8](m.asMutPtr(), bytes.asPtr(), n);
        }
        m.getUnchecked(n) = 10;
        const v: slice[u8] = stackBuf;
        _ = writeAll(out, v[0..(n + 1)]);
        return;
    }
    var sb = StringBuilder.withCapacity(n + 1);
    sb.writeStr(s);
    sb.pushByte(10);
    _ = writeAll(out, sb.asBytes());
}

public func eprint(s: &const string) -> void {
    var err = Stderr();
    _ = writeAll(err, s.bytes());
}

public func eprintln(s: &const string) -> void {
    const bytes = s.bytes();
    const n = bytes.len();
    var err = Stderr();
    if (n < 256) {
        var stackBuf: array[u8, 256] = [0; 256];
        const m: mut_slice[u8] = stackBuf;
        if (n > 0) {
            copyNonOverlapping[u8](m.asMutPtr(), bytes.asPtr(), n);
        }
        m.getUnchecked(n) = 10;
        const v: slice[u8] = stackBuf;
        _ = writeAll(err, v[0..(n + 1)]);
        return;
    }
    var sb = StringBuilder.withCapacity(n + 1);
    sb.writeStr(s);
    sb.pushByte(10);
    _ = writeAll(err, sb.asBytes());
}

template[Ts: type...]
public func printFmt(fmtStr: &const string, args: &const Ts...) -> void {
    var sb = StringBuilder.withCapacity(fmtStr.len() + 32);
    formatTo[Ts...](sb, fmtStr, args...);
    var out = Stdout();
    _ = writeAll(out, sb.asBytes());
}

template[Ts: type...]
public func printlnFmt(fmtStr: &const string, args: &const Ts...) -> void {
    var sb = StringBuilder.withCapacity(fmtStr.len() + 32);
    formatTo[Ts...](sb, fmtStr, args...);
    sb.pushByte(10);
    var out = Stdout();
    _ = writeAll(out, sb.asBytes());
}

template[Ts: type...]
public func eprintFmt(fmtStr: &const string, args: &const Ts...) -> void {
    var sb = StringBuilder.withCapacity(fmtStr.len() + 32);
    formatTo[Ts...](sb, fmtStr, args...);
    var err = Stderr();
    _ = writeAll(err, sb.asBytes());
}

template[Ts: type...]
public func eprintlnFmt(fmtStr: &const string, args: &const Ts...) -> void {
    var sb = StringBuilder.withCapacity(fmtStr.len() + 32);
    formatTo[Ts...](sb, fmtStr, args...);
    sb.pushByte(10);
    var err = Stderr();
    _ = writeAll(err, sb.asBytes());
}

// ============================================================================
// In-memory streams & owning/borrowed adapters
// ============================================================================

#[noncopyable]
public struct ByteBuffer : Reader, Writer, Seeker {
    private var data: List[u8];
    private var pos: usize;

    public func __construct__(&self) -> void {
        self.data = List[u8]();
        self.pos = 0;
    }

    public static func withCapacity(cap: usize) -> Self {
        var b = Self();
        b.data = List[u8].withCapacity(cap);
        return b;
    }

    public static func fromBytes(bytes: slice[u8]) -> Self {
        var b = Self.withCapacity(bytes.len());
        b.data.extendFromSlice(bytes);
        return b;
    }

    public func len(&const self) -> usize { return self.data.len(); }
    public func isEmpty(&const self) -> bool { return self.data.isEmpty(); }
    public func position(&const self) -> usize { return self.pos; }
    public func asBytes(&const self) -> slice[u8] { return self.data.asSlice(); }
    public func asSlice(&const self) -> slice[u8] { return self.data.asSlice(); }

    public func clear(&self) -> void {
        self.data.clear();
        self.pos = 0;
    }

    public func read(&self, buf: mut_slice[u8]) -> Result[usize, IoError] {
        if (self.pos >= self.data.len() || buf.len() == 0) {
            return Result[usize, IoError].ok(0);
        }
        const avail = self.data.len() - self.pos;
        const n = if (buf.len() < avail) buf.len() else avail;
        const src = self.data.asSlice();
        copyNonOverlapping[u8](buf.asMutPtr(), src.asPtr().add(cast[isize](self.pos)), n);
        self.pos += n;
        return Result[usize, IoError].ok(n);
    }

    public func write(&self, buf: slice[u8]) -> Result[usize, IoError] {
        const n = buf.len();
        if (n == 0) {
            return Result[usize, IoError].ok(0);
        }
        // Guard against self-aliasing (e.g. bb.write(bb.asSlice())) before growth or overwrite.
        const curSlice = self.data.asSlice();
        const curLen = curSlice.len();
        if (curLen > 0) {
            const srcAddr = ptrAddr(buf.asPtr());
            const dataAddr = ptrAddr(curSlice.asPtr());
            if (srcAddr >= dataAddr && srcAddr < dataAddr + curLen) {
                const srcOffset = srcAddr - dataAddr;
                var copyBuf = List[u8].withCapacity(n);
                copyBuf.extendFromSlice(curSlice[srcOffset..(srcOffset + n)]);
                return self.write(copyBuf.asSlice());
            }
        }
        const endPosOpt = self.pos.checkedAdd(n);
        if (!endPosOpt.hasValue()) {
            return Result[usize, IoError].err(IoError(IoErrorKind.InvalidInput, "ByteBuffer write offset overflow"));
        }
        const endPos = endPosOpt.value();
        // Zero-fill any seek-past-EOF hole before writing.
        if (self.pos > curLen) {
            self.data.resize(self.pos, 0);
        }
        if (self.pos == self.data.len()) {
            self.data.extendFromSlice(buf);
        } elif (endPos > self.data.len()) {
            const overlap = self.data.len() - self.pos;
            copyNonOverlapping[u8](self.data.asMutSlice().asMutPtr().add(cast[isize](self.pos)), buf.asPtr(), overlap);
            self.data.extendFromSlice(buf[overlap..n]);
        } else {
            copyNonOverlapping[u8](self.data.asMutSlice().asMutPtr().add(cast[isize](self.pos)), buf.asPtr(), n);
        }
        self.pos = endPos;
        return Result[usize, IoError].ok(n);
    }

    public func flush(&self) -> Result[tuple[], IoError] {
        return Result[tuple[], IoError].ok(());
    }

    public func seek(&self, pos: SeekFrom) -> Result[u64, IoError] {
        var next = computeSeekTarget(self.pos, self.data.len(), pos);
        if (next.isErr()) {
            return Result[u64, IoError].err(next.takeError());
        }
        self.pos = next.value();
        return Result[u64, IoError].ok(cast[u64](self.pos));
    }
}

public struct Cursor : Reader, Seeker {
    private var view: slice[u8];
    private var pos: usize;

    public func __construct__(&self, view: slice[u8]) -> void {
        self.view = view;
        self.pos = 0;
    }

    public func position(&const self) -> usize { return self.pos; }

    public func remaining(&const self) -> slice[u8] {
        if (self.pos >= self.view.len()) {
            return slice[u8].fromRawParts(nullptr, 0);
        }
        return self.view[self.pos..self.view.len()];
    }

    public func read(&self, buf: mut_slice[u8]) -> Result[usize, IoError] {
        if (self.pos >= self.view.len() || buf.len() == 0) {
            return Result[usize, IoError].ok(0);
        }
        const avail = self.view.len() - self.pos;
        const n = if (buf.len() < avail) buf.len() else avail;
        copyNonOverlapping[u8](buf.asMutPtr(), self.view.asPtr().add(cast[isize](self.pos)), n);
        self.pos += n;
        return Result[usize, IoError].ok(n);
    }

    public func seek(&self, pos: SeekFrom) -> Result[u64, IoError] {
        var next = computeSeekTarget(self.pos, self.view.len(), pos);
        if (next.isErr()) {
            return Result[u64, IoError].err(next.takeError());
        }
        self.pos = next.value();
        return Result[u64, IoError].ok(cast[u64](self.pos));
    }
}

template[R: type] where (isMovable(R))
#[noncopyable]
public struct BufReader : BufRead {
    private var inner: optional[R];
    private var buf: mut_slice[u8];
    private var pos: usize;
    private var filled: usize;
    private var pendingLine: List[u8];
    private var pendingLinePos: usize;

    public func __construct__(&self, inner: R, capacity: usize = 8192) -> void {
        comptime if (!(R is Reader)) ${
            compileError("BufReader[R] requires R to implement std.io.Reader");
        }
        self.inner = optional[R](move(inner));
        const cap = if (capacity == 0) cast[usize](8192) else capacity;
        self.buf = allocBuffer[u8](cap);
        self.pos = 0;
        self.filled = 0;
        self.pendingLine = List[u8]();
        self.pendingLinePos = 0;
    }

    public func getRef(&const self) -> &const R { return self.inner.value(); }
    public func getMut(&self) -> &R { return self.inner.valueMut(); }
    public func capacity(&const self) -> usize { return self.buf.len(); }

    public func buffer(&const self) -> slice[u8] {
        if (self.pendingLinePos < self.pendingLine.len()) {
            return self.pendingLine.asSlice()[self.pendingLinePos..self.pendingLine.len()];
        }
        if (self.pos >= self.filled) {
            return slice[u8].fromRawParts(nullptr, 0);
        }
        const view: slice[u8] = self.buf;
        return view[self.pos..self.filled];
    }

    public func intoInner(self) -> R {
        var owned = move(self);
        if (owned.buf.len() > 0) {
            freeBuffer[u8](owned.buf);
            owned.buf = mut_slice[u8].fromRawParts(nullptr, 0);
        }
        owned.pos = 0;
        owned.filled = 0;
        owned.pendingLine.clear();
        owned.pendingLinePos = 0;
        return owned.inner.take();
    }

    private func readInnerRetry(&self, dst: mut_slice[u8]) -> Result[usize, IoError] {
        while (true) {
            var r = self.inner.valueMut().read(dst);
            if (r.isErr() && r.error().kind == IoErrorKind.Interrupted) {
                continue;
            }
            return r;
        }
    }

    private func refill(&self) -> Result[usize, IoError] {
        self.pos = 0;
        self.filled = 0;
        var r = self.readInnerRetry(self.buf);
        if (r.isErr()) {
            return Result[usize, IoError].err(r.takeError());
        }
        self.filled = r.value();
        return Result[usize, IoError].ok(self.filled);
    }

    private func compactPendingIfNeeded(&self) -> void {
        if (self.pendingLinePos > 0) {
            if (self.pendingLinePos >= self.pendingLine.len()) {
                self.pendingLine.clear();
                self.pendingLinePos = 0;
            } else {
                const rem = self.pendingLine.len() - self.pendingLinePos;
                const ms = self.pendingLine.asMutSlice();
                copyOverlapping[u8](ms.asMutPtr(), ms.asPtr().add(cast[isize](self.pendingLinePos)), rem);
                self.pendingLine.truncate(rem);
                self.pendingLinePos = 0;
            }
        }
    }

    public func fillBuf(&self) -> Result[slice[u8], IoError] {
        if (self.pendingLinePos < self.pendingLine.len()) {
            return Result[slice[u8], IoError].ok(self.pendingLine.asSlice()[self.pendingLinePos..self.pendingLine.len()]);
        }
        if (self.pos >= self.filled) {
            var r = self.refill();
            if (r.isErr()) {
                return Result[slice[u8], IoError].err(r.takeError());
            }
        }
        const view: slice[u8] = self.buf;
        return Result[slice[u8], IoError].ok(view[self.pos..self.filled]);
    }

    public func consume(&self, amt: usize) -> void {
        if (self.pendingLinePos < self.pendingLine.len()) {
            const avail = self.pendingLine.len() - self.pendingLinePos;
            const take = if (amt < avail) amt else avail;
            self.pendingLinePos += take;
            if (self.pendingLinePos >= self.pendingLine.len()) {
                self.pendingLine.clear();
                self.pendingLinePos = 0;
            }
            return;
        }
        const avail = self.filled - self.pos;
        const take = if (amt < avail) amt else avail;
        self.pos += take;
    }

    public func read(&self, buf: mut_slice[u8]) -> Result[usize, IoError] {
        if (buf.len() == 0) {
            return Result[usize, IoError].ok(0);
        }
        // Drain any partial bytes preserved by a previously interrupted readLine first.
        if (self.pendingLinePos < self.pendingLine.len()) {
            const pending = self.pendingLine.asSlice();
            const avail = pending.len() - self.pendingLinePos;
            const n = if (buf.len() < avail) buf.len() else avail;
            copyNonOverlapping[u8](buf.asMutPtr(), pending.asPtr().add(cast[isize](self.pendingLinePos)), n);
            self.pendingLinePos += n;
            if (self.pendingLinePos >= self.pendingLine.len()) {
                self.pendingLine.clear();
                self.pendingLinePos = 0;
            }
            return Result[usize, IoError].ok(n);
        }
        if (self.pos >= self.filled) {
            if (buf.len() >= self.buf.len()) {
                return self.readInnerRetry(buf);
            }
            var filledRes = self.refill();
            if (filledRes.isErr()) {
                return Result[usize, IoError].err(filledRes.takeError());
            }
            if (filledRes.value() == 0) {
                return Result[usize, IoError].ok(0);
            }
        }
        const avail = self.filled - self.pos;
        const n = if (buf.len() < avail) buf.len() else avail;
        copyNonOverlapping[u8](buf.asMutPtr(), self.buf.asPtr().add(cast[isize](self.pos)), n);
        self.pos += n;
        return Result[usize, IoError].ok(n);
    }

    public func readUntilBounded(&self, delim: u8, maxBytes: usize) -> Result[List[u8], IoError] {
        var out = List[u8]();
        while (true) {
            var chunkRes = self.fillBuf();
            if (chunkRes.isErr()) {
                return Result[List[u8], IoError].err(chunkRes.takeError());
            }
            const chunk = chunkRes.value();
            if (chunk.len() == 0) {
                return Result[List[u8], IoError].ok(move(out));
            }
            var scan: usize = 0;
            var found = false;
            while (scan < chunk.len()) {
                if (chunk.getUnchecked(scan) == delim) {
                    found = true;
                    break;
                }
                scan += 1;
            }
            const takeLen = if (found) (scan + 1) else chunk.len();
            const nextLenOpt = out.len().checkedAdd(takeLen);
            if (!nextLenOpt.hasValue() || nextLenOpt.value() > maxBytes) {
                return Result[List[u8], IoError].err(IoError(IoErrorKind.InvalidData, "input exceeds maximum byte limit"));
            }
            out.extendFromSlice(chunk[0..takeLen]);
            self.consume(takeLen);
            if (found) {
                return Result[List[u8], IoError].ok(move(out));
            }
        }
    }

    public func readUntil(&self, delim: u8) -> Result[List[u8], IoError] {
        return self.readUntilBounded(delim, usize.MAX);
    }

    public func readLineBounded(&self, maxBytes: usize) -> Result[optional[string], IoError] {
        self.compactPendingIfNeeded();
        if (self.pendingLine.len() > maxBytes) {
            return Result[optional[string], IoError].err(IoError(IoErrorKind.InvalidData, "line exceeds maximum byte limit"));
        }
        const bufView: slice[u8] = self.buf;
        while (true) {
            if (self.pos >= self.filled) {
                var r = self.refill();
                if (r.isErr()) {
                    // Retain partial bytes in self.pendingLine so retrying after WouldBlock/TimedOut loses no data.
                    return Result[optional[string], IoError].err(r.takeError());
                }
                if (r.value() == 0) {
                    if (self.pendingLine.isEmpty()) {
                        return Result[optional[string], IoError].ok(optional[string]());
                    }
                    var parsedEof = fromUtf8(self.pendingLine.asSlice());
                    self.pendingLine.clear();
                    self.pendingLinePos = 0;
                    if (parsedEof.isErr()) {
                        return Result[optional[string], IoError].err(IoError(IoErrorKind.InvalidData, parsedEof.error().message()));
                    }
                    return Result[optional[string], IoError].ok(optional[string](parsedEof.take()));
                }
            }
            const start = self.pos;
            var scan = start;
            var foundNl = false;
            while (scan < self.filled) {
                if (self.buf.getUnchecked(scan) == 10) {
                    foundNl = true;
                    break;
                }
                scan += 1;
            }
            const segLen = scan - start;
            const totalOpt = self.pendingLine.len().checkedAdd(segLen);
            if (!totalOpt.hasValue() || totalOpt.value() > maxBytes) {
                return Result[optional[string], IoError].err(IoError(IoErrorKind.InvalidData, "line exceeds maximum byte limit"));
            }
            if (foundNl) {
                self.pos = scan + 1;
                if (self.pendingLine.isEmpty()) {
                    var lineEnd = scan;
                    if (lineEnd > start && self.buf.getUnchecked(lineEnd - 1) == 13) {
                        lineEnd -= 1;
                    }
                    var parsedFast = fromUtf8(bufView[start..lineEnd]);
                    if (parsedFast.isErr()) {
                        return Result[optional[string], IoError].err(IoError(IoErrorKind.InvalidData, parsedFast.error().message()));
                    }
                    return Result[optional[string], IoError].ok(optional[string](parsedFast.take()));
                }
                if (scan > start) {
                    self.pendingLine.extendFromSlice(bufView[start..scan]);
                }
                if (self.pendingLine.len() > 0 && self.pendingLine[self.pendingLine.len() - 1] == 13) {
                    _ = self.pendingLine.pop();
                }
                var parsed = fromUtf8(self.pendingLine.asSlice());
                self.pendingLine.clear();
                self.pendingLinePos = 0;
                if (parsed.isErr()) {
                    return Result[optional[string], IoError].err(IoError(IoErrorKind.InvalidData, parsed.error().message()));
                }
                return Result[optional[string], IoError].ok(optional[string](parsed.take()));
            }
            if (scan > start) {
                self.pendingLine.extendFromSlice(bufView[start..scan]);
            }
            self.pos = self.filled;
        }
    }

    public func readLine(&self) -> Result[optional[string], IoError] {
        return self.readLineBounded(usize.MAX);
    }

    public func lines(&self) -> BufReadLines[R] {
        return BufReadLines[R](self);
    }

    public func __move_assign__(&self, other: &Self) -> void {
        if (addrOf(self) == addrOf(other)) {
            return;
        }
        if (self.buf.len() > 0) {
            freeBuffer[u8](self.buf);
        }
        self.inner = optional[R]();
        swap(self.inner, other.inner);
        self.buf = other.buf;
        self.pos = other.pos;
        self.filled = other.filled;
        self.pendingLine.clear();
        swap(self.pendingLine, other.pendingLine);
        self.pendingLinePos = other.pendingLinePos;
        other.buf = mut_slice[u8].fromRawParts(nullptr, 0);
        other.pos = 0;
        other.filled = 0;
        other.pendingLinePos = 0;
    }

    public func __deinit__(&self) -> void {
        if (self.buf.len() > 0) {
            freeBuffer[u8](self.buf);
            self.buf = mut_slice[u8].fromRawParts(nullptr, 0);
        }
    }
}

template[R: type] where (isMovable(R))
public struct BufReadLines {
    private var reader: *BufReader[R];

    func __construct__(&self, reader: &BufReader[R]) -> void {
        self.reader = &reader;
    }

    public func __next__(&self) -> optional[Result[string, IoError]] {
        var r = self.reader->readLine();
        if (r.isErr()) {
            return optional[Result[string, IoError]](Result[string, IoError].err(r.takeError()));
        }
        var lineOpt = r.take();
        if (!lineOpt.hasValue()) {
            return optional[Result[string, IoError]]();
        }
        return optional[Result[string, IoError]](Result[string, IoError].ok(lineOpt.take()));
    }
}

public func bufReaderRef(inner: &Reader, capacity: usize = 8192) -> BufReader[BorrowedReader] {
    return BufReader[BorrowedReader](BorrowedReader(inner), capacity);
}

template[W: type] where (isMovable(W))
#[noncopyable]
public struct BufWriter : Writer {
    private var inner: optional[W];
    private var buf: mut_slice[u8];
    private var len: usize;

    public func __construct__(&self, inner: W, capacity: usize = 8192) -> void {
        comptime if (!(W is Writer)) ${
            compileError("BufWriter[W] requires W to implement std.io.Writer");
        }
        self.inner = optional[W](move(inner));
        const cap = if (capacity == 0) cast[usize](8192) else capacity;
        self.buf = allocBuffer[u8](cap);
        self.len = 0;
    }

    public func getRef(&const self) -> &const W { return self.inner.value(); }
    public func getMut(&self) -> &W { return self.inner.valueMut(); }
    public func capacity(&const self) -> usize { return self.buf.len(); }

    public func buffer(&const self) -> slice[u8] {
        if (self.len == 0) {
            return slice[u8].fromRawParts(nullptr, 0);
        }
        const view: slice[u8] = self.buf;
        return view[0..self.len];
    }

    public func tryIntoInner(self) -> Result[W, tuple[Self, IoError]] {
        var owned = move(self);
        var fl = owned.flush();
        if (fl.isErr()) {
            const err = fl.takeError();
            return Result[W, tuple[Self, IoError]].err((move(owned), move(err)));
        }
        if (owned.buf.len() > 0) {
            freeBuffer[u8](owned.buf);
            owned.buf = mut_slice[u8].fromRawParts(nullptr, 0);
            owned.len = 0;
        }
        return Result[W, tuple[Self, IoError]].ok(owned.inner.take());
    }

    public func intoInner(self) -> Result[W, IoError] {
        var res = move(self).tryIntoInner();
        if (res.isErr()) {
            var (_, err) = res.takeError();
            return Result[W, IoError].err(move(err));
        }
        return Result[W, IoError].ok(res.take());
    }

    private func flushBuffer(&self) -> Result[tuple[], IoError] {
        if (self.len == 0) {
            return Result[tuple[], IoError].ok(());
        }
        var written: usize = 0;
        const total = self.len;
        const view: slice[u8] = self.buf;
        while (written < total) {
            var r = self.inner.valueMut().write(view[written..total]);
            if (r.isErr()) {
                const err = r.takeError();
                if (err.kind == IoErrorKind.Interrupted) {
                    continue;
                }
                // Retain unwritten tail bytes instead of silently losing buffered data.
                const rem = total - written;
                if (written > 0 && rem > 0) {
                    copyOverlapping[u8](self.buf.asMutPtr(), self.buf.asPtr().add(cast[isize](written)), rem);
                }
                self.len = rem;
                return Result[tuple[], IoError].err(move(err));
            }
            const n = r.value();
            if (n == 0) {
                const rem = total - written;
                if (written > 0 && rem > 0) {
                    copyOverlapping[u8](self.buf.asMutPtr(), self.buf.asPtr().add(cast[isize](written)), rem);
                }
                self.len = rem;
                return Result[tuple[], IoError].err(IoError(IoErrorKind.WriteZero, "failed to write buffered data"));
            }
            written += n;
        }
        self.len = 0;
        return Result[tuple[], IoError].ok(());
    }

    public func write(&self, buf: slice[u8]) -> Result[usize, IoError] {
        const n = buf.len();
        if (n == 0) {
            return Result[usize, IoError].ok(0);
        }
        if (n > self.buf.len() - self.len) {
            var fl = self.flushBuffer();
            if (fl.isErr()) {
                return Result[usize, IoError].err(fl.takeError());
            }
            if (n >= self.buf.len()) {
                return self.inner.valueMut().write(buf);
            }
        }
        copyNonOverlapping[u8](self.buf.asMutPtr().add(cast[isize](self.len)), buf.asPtr(), n);
        self.len += n;
        return Result[usize, IoError].ok(n);
    }

    public func flush(&self) -> Result[tuple[], IoError] {
        var fl = self.flushBuffer();
        if (fl.isErr()) {
            return fl;
        }
        return self.inner.valueMut().flush();
    }

    public func __move_assign__(&self, other: &Self) -> void {
        if (addrOf(self) == addrOf(other)) {
            return;
        }
        if (self.buf.len() > 0) {
            if (self.inner.hasValue()) {
                _ = self.flushBuffer();
            }
            freeBuffer[u8](self.buf);
        }
        self.inner = optional[W]();
        swap(self.inner, other.inner);
        self.buf = other.buf;
        self.len = other.len;
        other.buf = mut_slice[u8].fromRawParts(nullptr, 0);
        other.len = 0;
    }

    public func __deinit__(&self) -> void {
        if (self.buf.len() > 0) {
            if (self.inner.hasValue()) {
                _ = self.flushBuffer();
            }
            freeBuffer[u8](self.buf);
            self.buf = mut_slice[u8].fromRawParts(nullptr, 0);
            self.len = 0;
        }
    }
}

public func bufWriterRef(inner: &Writer, capacity: usize = 8192) -> BufWriter[BorrowedWriter] {
    return BufWriter[BorrowedWriter](BorrowedWriter(inner), capacity);
}

// Line-buffered writer: buffers writes and automatically flushes whenever a '\n' byte is written.
template[W: type] where (isMovable(W))
#[noncopyable]
public struct LineWriter : Writer {
    private var inner: BufWriter[W];

    public func __construct__(&self, inner: W, capacity: usize = 1024) -> void {
        comptime if (!(W is Writer)) ${
            compileError("LineWriter[W] requires W to implement std.io.Writer");
        }
        self.inner = BufWriter[W](move(inner), capacity);
    }

    public func getRef(&const self) -> &const W { return self.inner.getRef(); }
    public func getMut(&self) -> &W { return self.inner.getMut(); }

    public func intoInner(self) -> Result[W, IoError] {
        return move(self).inner.intoInner();
    }

    public func tryIntoInner(self) -> Result[W, tuple[Self, IoError]] {
        var owned = move(self);
        var res = move(owned.inner).tryIntoInner();
        if (res.isErr()) {
            var (bw, err) = res.takeError();
            var restored = Self.__fromBufWriter(move(bw));
            return Result[W, tuple[Self, IoError]].err((move(restored), move(err)));
        }
        return Result[W, tuple[Self, IoError]].ok(res.take());
    }

    private static func __fromBufWriter(bw: BufWriter[W]) -> Self {
        return Self(inner = move(bw));
    }

    public func write(&self, buf: slice[u8]) -> Result[usize, IoError] {
        const n = buf.len();
        if (n == 0) {
            return Result[usize, IoError].ok(0);
        }
        var lastNl: usize = usize.MAX;
        var i = n;
        while (i > 0) {
            i -= 1;
            if (buf.getUnchecked(i) == 10) {
                lastNl = i;
                break;
            }
        }
        if (lastNl == usize.MAX) {
            return self.inner.write(buf);
        }
        const splitPos = lastNl + 1;
        var w1 = writeAll(self.inner, buf[0..splitPos]);
        if (w1.isErr()) {
            return Result[usize, IoError].err(w1.takeError());
        }
        var fl = self.inner.flush();
        if (fl.isErr()) {
            return Result[usize, IoError].err(fl.takeError());
        }
        if (splitPos < n) {
            var w2 = self.inner.write(buf[splitPos..n]);
            if (w2.isErr()) {
                return Result[usize, IoError].ok(splitPos);
            }
            return Result[usize, IoError].ok(splitPos + w2.value());
        }
        return Result[usize, IoError].ok(splitPos);
    }

    public func flush(&self) -> Result[tuple[], IoError] {
        return self.inner.flush();
    }
}

public func lineWriterRef(inner: &Writer, capacity: usize = 1024) -> LineWriter[BorrowedWriter] {
    return LineWriter[BorrowedWriter](BorrowedWriter(inner), capacity);
}

template[R: type] where (isMovable(R))
public struct LimitReader : Reader {
    private var inner: R;
    private var remaining: u64;

    public func __construct__(&self, inner: R, limit: u64) -> void {
        comptime if (!(R is Reader)) ${
            compileError("LimitReader[R] requires R to implement std.io.Reader");
        }
        self.inner = move(inner);
        self.remaining = limit;
    }

    public func limit(&const self) -> u64 { return self.remaining; }
    public func getRef(&const self) -> &const R { return self.inner; }
    public func getMut(&self) -> &R { return self.inner; }

    public func intoInner(self) -> R {
        return move(self).inner;
    }

    public func read(&self, buf: mut_slice[u8]) -> Result[usize, IoError] {
        if (self.remaining == 0 || buf.len() == 0) {
            return Result[usize, IoError].ok(0);
        }
        const maxLen = if (cast[u64](buf.len()) > self.remaining) cast[usize](self.remaining) else buf.len();
        var r = self.inner.read(buf[0..maxLen]);
        if (r.isOk()) {
            const got = cast[u64](r.value());
            self.remaining = if (got >= self.remaining) cast[u64](0) else (self.remaining - got);
        }
        return r;
    }
}

public func limitReaderRef(inner: &Reader, limit: u64) -> LimitReader[BorrowedReader] {
    return LimitReader[BorrowedReader](BorrowedReader(inner), limit);
}

public struct Discard : Writer {
    public func __construct__(&self) -> void {}
    public func write(&self, buf: slice[u8]) -> Result[usize, IoError] { return Result[usize, IoError].ok(buf.len()); }
    public func flush(&self) -> Result[tuple[], IoError] { return Result[tuple[], IoError].ok(()); }
}

public struct Empty : Reader {
    public func __construct__(&self) -> void {}
    public func read(&self, buf: mut_slice[u8]) -> Result[usize, IoError] {
        _ = buf;
        return Result[usize, IoError].ok(0);
    }
}
