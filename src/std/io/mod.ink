// std.io — Reader, Writer, Seeker, Closer, BufReader, BufWriter, ByteBuffer, Cursor, standard streams, and print helpers.

from std.core import Error, Result, TextSink, fromUtf8, fromUtf8Lossy;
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

#[abi("C"), linkImport("__ink_mem_copy")]
private func rtMemCopy(dst: *u8, src: *const u8, len: usize) -> void;

// ============================================================================
// IoErrorKind & IoError
// ============================================================================

public enum IoErrorKind {
    case NotFound = 0, PermissionDenied = 1, ConnectionRefused = 2, ConnectionReset = 3;
    case ConnectionAborted = 4, NotConnected = 5, AddrInUse = 6, AddrNotAvailable = 7;
    case BrokenPipe = 8, AlreadyExists = 9, WouldBlock = 10, InvalidInput = 11;
    case InvalidData = 12, TimedOut = 13, WriteZero = 14, Interrupted = 15;
    case UnexpectedEof = 16, Unsupported = 17, OutOfMemory = 18, Other = 19;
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
        default: { return IoErrorKind.Other; }
    }
}

public struct IoError : Error {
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
        var buf: array[u8, 256] = [0; 256];
        const out: mut_slice[u8] = buf;
        const len = rtOsErrMessage(osErr, out.asMutPtr(), 256);
        const view: slice[u8] = buf;
        var text = fromUtf8Lossy(view[0..len]);
        if (text.isEmpty()) {
            text = "os error " + osErr.toString();
        }
        return Self(kind, move(text), osErr);
    }

    public func message(&const self) -> string {
        return self.msg;
    }

    public func code(&const self) -> i32 {
        if (self.osCode != 0) {
            return self.osCode;
        }
        return cast[i32](self.kind) + 1;
    }

    public func __eq__(&const self, other: &const Self) -> bool {
        return self.kind == other.kind && self.osCode == other.osCode && self.msg == other.msg;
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

    public static func start(pos: u64) -> Self {
        return Self(origin = SeekOrigin.Start, offset = cast[i64](pos));
    }

    public static func current(delta: i64) -> Self {
        return Self(origin = SeekOrigin.Current, offset = delta);
    }

    public static func end(delta: i64) -> Self {
        return Self(origin = SeekOrigin.End, offset = delta);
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
    var chunk: array[u8, 4096] = [0; 4096];
    const chunkMut: mut_slice[u8] = chunk;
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
        out.reserve(out.len() + n);
        for (var i: usize = 0; i < n; i += 1) {
            out.push(chunk[i]);
        }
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
        const chunkView: slice[u8] = chunk;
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
        if (n < 0) {
            return Result[usize, IoError].err(IoError.fromOsError(err));
        }
        return Result[usize, IoError].ok(cast[usize](n));
    }

    public func isTty(&const self) -> bool {
        return rtIsTty(0);
    }
}

public struct Stdout : Writer, TextSink {
    public func __construct__(&self) -> void {}

    public func write(&self, buf: slice[u8]) -> Result[usize, IoError] {
        if (buf.len() == 0) {
            return Result[usize, IoError].ok(0);
        }
        var err: i32 = 0;
        const n = rtStdoutWrite(buf.asPtr(), buf.len(), addrOf(err));
        if (n < 0) {
            return Result[usize, IoError].err(IoError.fromOsError(err));
        }
        return Result[usize, IoError].ok(cast[usize](n));
    }

    public func flush(&self) -> Result[tuple[], IoError] {
        var err: i32 = 0;
        if (rtStdoutFlush(addrOf(err)) != 0) {
            return Result[tuple[], IoError].err(IoError.fromOsError(err));
        }
        return Result[tuple[], IoError].ok(());
    }

    public func writeBytes(&self, bytes: slice[u8]) -> void {
        _ = writeAll(self, bytes);
    }

    public func writeStr(&self, s: &const string) -> void {
        _ = writeAll(self, s.bytes());
    }

    public func isTty(&const self) -> bool {
        return rtIsTty(1);
    }
}

public struct Stderr : Writer, TextSink {
    public func __construct__(&self) -> void {}

    public func write(&self, buf: slice[u8]) -> Result[usize, IoError] {
        if (buf.len() == 0) {
            return Result[usize, IoError].ok(0);
        }
        var err: i32 = 0;
        const n = rtStderrWrite(buf.asPtr(), buf.len(), addrOf(err));
        if (n < 0) {
            return Result[usize, IoError].err(IoError.fromOsError(err));
        }
        return Result[usize, IoError].ok(cast[usize](n));
    }

    public func flush(&self) -> Result[tuple[], IoError] {
        var err: i32 = 0;
        if (rtStderrFlush(addrOf(err)) != 0) {
            return Result[tuple[], IoError].err(IoError.fromOsError(err));
        }
        return Result[tuple[], IoError].ok(());
    }

    public func writeBytes(&self, bytes: slice[u8]) -> void {
        _ = writeAll(self, bytes);
    }

    public func writeStr(&self, s: &const string) -> void {
        _ = writeAll(self, s.bytes());
    }

    public func isTty(&const self) -> bool {
        return rtIsTty(2);
    }
}

public func stdin() -> Stdin {
    return Stdin();
}

public func stdout() -> Stdout {
    return Stdout();
}

public func stderr() -> Stderr {
    return Stderr();
}

public func print(s: &const string) -> void {
    var out = Stdout();
    _ = writeAll(out, s.bytes());
}

public func println(s: &const string) -> void {
    var out = Stdout();
    _ = writeAll(out, s.bytes());
    const nl = "\n";
    _ = writeAll(out, nl.bytes());
    _ = out.flush();
}

public func eprint(s: &const string) -> void {
    var err = Stderr();
    _ = writeAll(err, s.bytes());
}

public func eprintln(s: &const string) -> void {
    var err = Stderr();
    _ = writeAll(err, s.bytes());
    const nl = "\n";
    _ = writeAll(err, nl.bytes());
    _ = err.flush();
}

template[Ts: type...]
public func printFmt(fmtStr: &const string, args: &const Ts...) -> void {
    var sb = StringBuilder.withCapacity(fmtStr.len() + 32);
    formatTo[Ts...](sb, fmtStr, args...);
    print(sb.toString());
}

template[Ts: type...]
public func printlnFmt(fmtStr: &const string, args: &const Ts...) -> void {
    var sb = StringBuilder.withCapacity(fmtStr.len() + 32);
    formatTo[Ts...](sb, fmtStr, args...);
    sb.pushByte(10);
    var out = Stdout();
    _ = writeAll(out, sb.asBytes());
    _ = out.flush();
}

template[Ts: type...]
public func eprintlnFmt(fmtStr: &const string, args: &const Ts...) -> void {
    var sb = StringBuilder.withCapacity(fmtStr.len() + 32);
    formatTo[Ts...](sb, fmtStr, args...);
    sb.pushByte(10);
    var err = Stderr();
    _ = writeAll(err, sb.asBytes());
    _ = err.flush();
}

// ============================================================================
// In-memory streams & adapters: ByteBuffer, Cursor, BufReader, BufWriter, Discard, Empty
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
        for (var i: usize = 0; i < bytes.len(); i += 1) {
            b.data.push(bytes.getUnchecked(i));
        }
        return b;
    }

    public func len(&const self) -> usize {
        return self.data.len();
    }

    public func isEmpty(&const self) -> bool {
        return self.data.isEmpty();
    }

    public func position(&const self) -> usize {
        return self.pos;
    }

    public func asBytes(&const self) -> slice[u8] {
        return self.data.asSlice();
    }

    public func asSlice(&const self) -> slice[u8] {
        return self.data.asSlice();
    }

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
        rtMemCopy(buf.asMutPtr(), src.asPtr().add(cast[isize](self.pos)), n);
        self.pos += n;
        return Result[usize, IoError].ok(n);
    }

    public func write(&self, buf: slice[u8]) -> Result[usize, IoError] {
        const n = buf.len();
        if (n == 0) {
            return Result[usize, IoError].ok(0);
        }
        if (self.pos == self.data.len()) {
            self.data.reserve(self.data.len() + n);
            for (var i: usize = 0; i < n; i += 1) {
                self.data.push(buf.getUnchecked(i));
            }
            self.pos += n;
            return Result[usize, IoError].ok(n);
        }
        for (var i: usize = 0; i < n; i += 1) {
            const idx = self.pos + i;
            if (idx < self.data.len()) {
                self.data[idx] = buf.getUnchecked(i);
            } else {
                self.data.push(buf.getUnchecked(i));
            }
        }
        self.pos += n;
        return Result[usize, IoError].ok(n);
    }

    public func flush(&self) -> Result[tuple[], IoError] {
        return Result[tuple[], IoError].ok(());
    }

    public func seek(&self, pos: SeekFrom) -> Result[u64, IoError] {
        var next: i64 = 0;
        switch (pos.origin) {
            case SeekOrigin.Start: { next = pos.offset; }
            case SeekOrigin.Current: { next = cast[i64](self.pos) + pos.offset; }
            case SeekOrigin.End: { next = cast[i64](self.data.len()) + pos.offset; }
        }
        if (next < 0) {
            return Result[u64, IoError].err(IoError(IoErrorKind.InvalidInput, "seek before start of ByteBuffer"));
        }
        self.pos = cast[usize](next);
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

    public func position(&const self) -> usize {
        return self.pos;
    }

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
        rtMemCopy(buf.asMutPtr(), self.view.asPtr().add(cast[isize](self.pos)), n);
        self.pos += n;
        return Result[usize, IoError].ok(n);
    }

    public func seek(&self, pos: SeekFrom) -> Result[u64, IoError] {
        var next: i64 = 0;
        switch (pos.origin) {
            case SeekOrigin.Start: { next = pos.offset; }
            case SeekOrigin.Current: { next = cast[i64](self.pos) + pos.offset; }
            case SeekOrigin.End: { next = cast[i64](self.view.len()) + pos.offset; }
        }
        if (next < 0) {
            return Result[u64, IoError].err(IoError(IoErrorKind.InvalidInput, "seek before start of Cursor"));
        }
        self.pos = cast[usize](next);
        return Result[u64, IoError].ok(cast[u64](self.pos));
    }
}

#[noncopyable]
public struct BufReader : BufRead {
    private var inner: *Reader;
    private var buf: mut_slice[u8];
    private var pos: usize;
    private var filled: usize;

    public func __construct__(&self, inner: &Reader, capacity: usize = 8192) -> void {
        self.inner = &inner;
        const cap = if (capacity == 0) cast[usize](8192) else capacity;
        self.buf = allocBuffer[u8](cap);
        self.pos = 0;
        self.filled = 0;
    }

    private func refill(&self) -> Result[usize, IoError] {
        self.pos = 0;
        self.filled = 0;
        var r = self.inner->read(self.buf);
        if (r.isErr()) {
            return Result[usize, IoError].err(r.takeError());
        }
        self.filled = r.value();
        return Result[usize, IoError].ok(self.filled);
    }

    public func read(&self, buf: mut_slice[u8]) -> Result[usize, IoError] {
        if (buf.len() == 0) {
            return Result[usize, IoError].ok(0);
        }
        if (self.pos >= self.filled) {
            if (buf.len() >= self.buf.len()) {
                return self.inner->read(buf);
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
        rtMemCopy(buf.asMutPtr(), self.buf.asPtr().add(cast[isize](self.pos)), n);
        self.pos += n;
        return Result[usize, IoError].ok(n);
    }

    public func readLine(&self) -> Result[optional[string], IoError] {
        var line = List[u8]();
        while (true) {
            if (self.pos >= self.filled) {
                var r = self.refill();
                if (r.isErr()) {
                    return Result[optional[string], IoError].err(r.takeError());
                }
                if (r.value() == 0) {
                    if (line.isEmpty()) {
                        return Result[optional[string], IoError].ok(optional[string]());
                    }
                    break;
                }
            }
            var foundNl = false;
            while (self.pos < self.filled) {
                const b = self.buf[self.pos];
                self.pos += 1;
                if (b == 10) {
                    foundNl = true;
                    break;
                }
                line.push(b);
            }
            if (foundNl) {
                if (line.len() > 0 && line[line.len() - 1] == 13) {
                    _ = line.pop();
                }
                break;
            }
        }
        var parsed = fromUtf8(line.asSlice());
        if (parsed.isErr()) {
            return Result[optional[string], IoError].err(IoError(IoErrorKind.InvalidData, parsed.error().message()));
        }
        return Result[optional[string], IoError].ok(optional[string](parsed.take()));
    }

    public func __deinit__(&self) -> void {
        if (self.buf.len() > 0) {
            freeBuffer[u8](self.buf);
            self.buf = allocBuffer[u8](0);
        }
    }
}

#[noncopyable]
public struct BufWriter : Writer {
    private var inner: *Writer;
    private var buf: mut_slice[u8];
    private var len: usize;

    public func __construct__(&self, inner: &Writer, capacity: usize = 8192) -> void {
        self.inner = &inner;
        const cap = if (capacity == 0) cast[usize](8192) else capacity;
        self.buf = allocBuffer[u8](cap);
        self.len = 0;
    }

    private func flushBuffer(&self) -> Result[tuple[], IoError] {
        if (self.len == 0) {
            return Result[tuple[], IoError].ok(());
        }
        const view: slice[u8] = self.buf;
        var res = writeAll(*self.inner, view[0..self.len]);
        self.len = 0;
        return res;
    }

    public func write(&self, buf: slice[u8]) -> Result[usize, IoError] {
        const n = buf.len();
        if (n == 0) {
            return Result[usize, IoError].ok(0);
        }
        if (self.len + n > self.buf.len()) {
            var fl = self.flushBuffer();
            if (fl.isErr()) {
                return Result[usize, IoError].err(fl.takeError());
            }
            if (n >= self.buf.len()) {
                var direct = writeAll(*self.inner, buf);
                if (direct.isErr()) {
                    return Result[usize, IoError].err(direct.takeError());
                }
                return Result[usize, IoError].ok(n);
            }
        }
        rtMemCopy(self.buf.asMutPtr().add(cast[isize](self.len)), buf.asPtr(), n);
        self.len += n;
        return Result[usize, IoError].ok(n);
    }

    public func flush(&self) -> Result[tuple[], IoError] {
        var fl = self.flushBuffer();
        if (fl.isErr()) {
            return fl;
        }
        return self.inner->flush();
    }

    public func __deinit__(&self) -> void {
        if (self.buf.len() > 0) {
            _ = self.flushBuffer();
            freeBuffer[u8](self.buf);
            self.buf = allocBuffer[u8](0);
        }
    }
}

public struct LimitReader : Reader {
    private var inner: *Reader;
    private var remaining: u64;

    public func __construct__(&self, inner: &Reader, limit: u64) -> void {
        self.inner = &inner;
        self.remaining = limit;
    }

    public func limit(&const self) -> u64 {
        return self.remaining;
    }

    public func read(&self, buf: mut_slice[u8]) -> Result[usize, IoError] {
        if (self.remaining == 0 || buf.len() == 0) {
            return Result[usize, IoError].ok(0);
        }
        const maxLen = if (cast[u64](buf.len()) > self.remaining) cast[usize](self.remaining) else buf.len();
        var r = self.inner->read(buf[0..maxLen]);
        if (r.isOk()) {
            self.remaining -= cast[u64](r.value());
        }
        return r;
    }
}

public struct Discard : Writer {
    public func __construct__(&self) -> void {}

    public func write(&self, buf: slice[u8]) -> Result[usize, IoError] {
        return Result[usize, IoError].ok(buf.len());
    }

    public func flush(&self) -> Result[tuple[], IoError] {
        return Result[tuple[], IoError].ok(());
    }
}

public struct Empty : Reader {
    public func __construct__(&self) -> void {}

    public func read(&self, buf: mut_slice[u8]) -> Result[usize, IoError] {
        _ = buf;
        return Result[usize, IoError].ok(0);
    }
}
