// std.debug — Panic, assertions, panic hooks, stack backtrace capture, and debug helpers.

from std.core import fromUtf8Lossy;

public using NativePanicHook = #[abi("C")] func(*const u8, usize, *const u8, usize, u32, *u8) -> void;

#[abi("C"), linkImport("__ink_panic")]
private func rtPanic(msgPtr: *const u8, msgLen: usize, filePtr: *const u8, fileLen: usize, line: u32) -> void;

#[abi("C"), linkImport("__ink_set_panic_hook")]
private func rtSetPanicHook(hook: NativePanicHook, userData: *u8) -> void;

#[abi("C"), linkImport("__ink_backtrace_capture")]
private func rtBacktraceCapture(outFrames: *usize, maxFrames: usize, skipFrames: usize) -> usize;

#[abi("C"), linkImport("__ink_backtrace_resolve")]
private func rtBacktraceResolve(addr: usize, symBuf: *u8, symCap: usize, outSymLen: *usize, fileBuf: *u8, fileCap: usize, outFileLen: *usize, outLine: *u32) -> bool;

#[abi("C"), linkImport("__ink_io_stderr_write")]
private func rtStderrWrite(buf: *const u8, len: usize, outErr: *i32) -> isize;

#[abi("C"), linkImport("__ink_io_stderr_flush")]
private func rtStderrFlush(outErr: *i32) -> i32;

public func panic(msg: &const string) -> void {
    const b = msg.bytes();
    rtPanic(b.asPtr(), b.len(), nullptr, 0, 0);
}

public func panicAt(msg: &const string, file: &const string, line: u32) -> void {
    const mb = msg.bytes();
    const fb = file.bytes();
    rtPanic(mb.asPtr(), mb.len(), fb.asPtr(), fb.len(), line);
}

public func assert(cond: bool) -> void {
    if (!cond) {
        panic("assertion failed");
    }
}

public func assertMsg(cond: bool, msg: &const string) -> void {
    if (!cond) {
        panic(msg);
    }
}

public func debugAssert(cond: bool, msg: &const string = "debug assertion failed") -> void {
    if (!cond) {
        panic("debug assertion failed: " + msg);
    }
}

public func unreachable() -> void {
    panic("entered unreachable code");
}

public func unreachableMsg(msg: &const string) -> void {
    panic("unreachable: " + msg);
}

public func todo() -> void {
    panic("not yet implemented");
}

public func todoMsg(msg: &const string) -> void {
    panic("not yet implemented: " + msg);
}

public func setPanicHook(hook: NativePanicHook, userData: *u8 = nullptr) -> void {
    rtSetPanicHook(hook, userData);
}

public func clearPanicHook() -> void {
    rtSetPanicHook(nullptr, nullptr);
}

public struct StackFrame {
    public var address: usize;
    public var symbol: string;
    public var file: string;
    public var line: u32;

    public func __construct__(&self, address: usize, symbol: string, file: string, line: u32) -> void {
        self.address = address;
        self.symbol = move(symbol);
        self.file = move(file);
        self.line = line;
    }

    public func toString(&const self) -> string {
        var out: string = "0x" + formatHexUsize(self.address);
        if (!self.symbol.isEmpty()) {
            out += " " + self.symbol;
        }
        if (!self.file.isEmpty()) {
            out += " (" + self.file + ":" + self.line.toString() + ")";
        }
        return out;
    }
}

private func formatHexUsize(v: usize) -> string {
    var buf: array[u8, 16] = [48; 16];
    var cur: u64 = cast[u64](v);
    var pos: usize = 16;
    if (cur == 0) {
        return "0";
    }
    while (cur > 0 && pos > 0) {
        pos -= 1;
        const d: u8 = cast[u8](cur & 15);
        if (d < 10) {
            buf[pos] = cast[u8](48) + d;
        } else {
            buf[pos] = cast[u8](87) + d;
        }
        cur = cur >> 4;
    }
    const view: slice[u8] = buf;
    return fromUtf8Lossy(view[pos..16]);
}

#[noncopyable]
public struct Backtrace {
    private var frames: mut_slice[usize];
    private var count: usize;

    public func __construct__(&self) -> void {
        self.frames = allocBuffer[usize](0);
        self.count = 0;
    }

    public func __move_assign__(&self, other: &Self) -> void {
        if (addrOf(self) == addrOf(other)) {
            return;
        }
        if (self.frames.len() > 0) {
            freeBuffer[usize](self.frames);
        }
        self.frames = other.frames;
        self.count = other.count;
        other.frames = allocBuffer[usize](0);
        other.count = 0;
    }

    public static func capture(maxFrames: usize = 64) -> Self {
        return Self.captureSkip(maxFrames, 1);
    }

    public static func captureSkip(maxFrames: usize, skipFrames: usize) -> Self {
        var bt = Self();
        if (maxFrames == 0) {
            return bt;
        }
        bt.frames = allocBuffer[usize](maxFrames);
        for (var i: usize = 0; i < maxFrames; i += 1) {
            _ = new[bt.frames.asMutPtr().add(cast[isize](i))] usize(0);
        }
        bt.count = rtBacktraceCapture(bt.frames.asMutPtr(), maxFrames, skipFrames);
        return bt;
    }

    public func len(&const self) -> usize {
        return self.count;
    }

    public func isEmpty(&const self) -> bool {
        return self.count == 0;
    }

    public func frameAddress(&const self, index: usize) -> optional[usize] {
        if (index >= self.count) {
            return optional[usize]();
        }
        return optional[usize](self.frames[index]);
    }

    public func resolveFrame(&const self, index: usize) -> optional[StackFrame] {
        if (index >= self.count) {
            return optional[StackFrame]();
        }
        const addr = self.frames[index];
        var symBuf: array[u8, 256] = [0; 256];
        var fileBuf: array[u8, 512] = [0; 512];
        var symLen: usize = 0;
        var fileLen: usize = 0;
        var line: u32 = 0;
        const symSlice: mut_slice[u8] = symBuf;
        const fileSlice: mut_slice[u8] = fileBuf;
        _ = rtBacktraceResolve(addr, symSlice.asMutPtr(), 256, addrOf(symLen), fileSlice.asMutPtr(), 512, addrOf(fileLen), addrOf(line));
        var symStr: string = "";
        if (symLen > 0) {
            const clamped = if (symLen > 256) cast[usize](256) else symLen;
            const sv: slice[u8] = symBuf;
            symStr = fromUtf8Lossy(sv[0..clamped]);
        }
        var fileStr: string = "";
        if (fileLen > 0) {
            const clamped = if (fileLen > 512) cast[usize](512) else fileLen;
            const fv: slice[u8] = fileBuf;
            fileStr = fromUtf8Lossy(fv[0..clamped]);
        }
        return optional[StackFrame](StackFrame(addr, move(symStr), move(fileStr), line));
    }

    public func toString(&const self) -> string {
        var out: string = "";
        for (var i: usize = 0; i < self.count; i += 1) {
            const frame = self.resolveFrame(i);
            if (frame.hasValue()) {
                out += "  #" + i.toString() + " " + frame.value().toString() + "\n";
            }
        }
        return out;
    }

    public func __deinit__(&self) -> void {
        if (self.frames.len() > 0) {
            freeBuffer[usize](self.frames);
            self.frames = allocBuffer[usize](0);
        }
        self.count = 0;
    }
}

public func dbgPrint(label: &const string, rendered: &const string) -> void {
    const line = "[dbg] " + label + " = " + rendered + "\n";
    const b = line.bytes();
    var err: i32 = 0;
    _ = rtStderrWrite(b.asPtr(), b.len(), addrOf(err));
    _ = rtStderrFlush(addrOf(err));
}
