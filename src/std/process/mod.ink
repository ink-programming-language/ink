// std.process — Process lifecycle, child process spawning with dedicated piped stdio handles, deadlock-free output draining, exit status, and Ctrl-C hook.

from std.core import Debug, Display, Result, TextSink, fromUtf8Lossy;
from std.collections import List;
from std.io import Closer, IoError, IoErrorKind, Reader, Writer, checkOsSize, checkOsUnit;
from std.path import Path, PathBuf;
from std.platform import isWindowsHost;

#[abi("C"), linkImport("__ink_proc_pid")]
private func rtProcPid() -> u32;

#[abi("C"), linkImport("__ink_proc_exit"), noreturn]
private func rtProcExit(code: i32) -> void;

#[abi("C"), linkImport("__ink_proc_abort"), noreturn]
private func rtProcAbort() -> void;

#[abi("C"), linkImport("__ink_proc_spawn")]
private func rtProcSpawn(
    progPtr: *const u8, progLen: usize,
    argPtrs: *const *const u8, argLens: *const usize, argCount: usize,
    cwdPtr: *const u8, cwdLen: usize,
    envKeyPtrs: *const *const u8, envKeyLens: *const usize,
    envValPtrs: *const *const u8, envValLens: *const usize, envCount: usize,
    clearEnv: u8,
    stdinMode: u32, stdoutMode: u32, stderrMode: u32,
    outStdin: *i64, outStdout: *i64, outStderr: *i64,
    outErr: *i32
) -> *u8;

#[abi("C"), linkImport("__ink_proc_child_id")]
private func rtProcChildId(child: *u8) -> u32;

#[abi("C"), linkImport("__ink_proc_child_wait")]
private func rtProcChildWait(child: *u8, outCode: *i32, outErr: *i32) -> i32;

#[abi("C"), linkImport("__ink_proc_child_try_wait")]
private func rtProcChildTryWait(child: *u8, outDone: *u8, outCode: *i32, outErr: *i32) -> i32;

#[abi("C"), linkImport("__ink_proc_child_kill")]
private func rtProcChildKill(child: *u8, outErr: *i32) -> i32;

#[abi("C"), linkImport("__ink_proc_child_destroy")]
private func rtProcChildDestroy(child: *u8) -> void;

private using DrainPipeCallback = #[abi("C")] func(*u8, u32, *const u8, usize) -> void;

#[abi("C"), linkImport("__ink_proc_drain_pipes")]
private func rtProcDrainPipes(h1: i64, h2: i64, onData: DrainPipeCallback, ctx: *u8, outErr: *i32) -> i32;

#[abi("C"), linkImport("__ink_fs_read")]
private func rtPipeRead(handle: i64, buf: *u8, len: usize, outErr: *i32) -> isize;

#[abi("C"), linkImport("__ink_fs_write")]
private func rtPipeWrite(handle: i64, buf: *const u8, len: usize, outErr: *i32) -> isize;

#[abi("C"), linkImport("__ink_fs_close")]
private func rtPipeClose(handle: i64, outErr: *i32) -> i32;

public using CtrlCHandler = #[abi("C")] func(*u8) -> void;

#[abi("C"), linkImport("__ink_proc_set_ctrlc_handler")]
private func rtProcSetCtrlCHandler(handler: CtrlCHandler, userData: *u8) -> bool;

// ============================================================================
// Current process helpers
// ============================================================================

public func pid() -> u32 { return rtProcPid(); }

#[noreturn]
public func exit(code: i32) -> void { rtProcExit(code); }

#[noreturn]
public func abort() -> void { rtProcAbort(); }

public func setCtrlCHandler(handler: CtrlCHandler, userData: *u8 = nullptr) -> bool {
    return rtProcSetCtrlCHandler(handler, userData);
}

// ============================================================================
// Dedicated child pipe handles (no Seeker/file-only methods on pipes)
// ============================================================================

private func closePipeHandle(handle: &i64) -> Result[tuple[], IoError] {
    if (handle < 0) {
        return Result[tuple[], IoError].ok(());
    }
    const h = handle;
    handle = -1;
    var err: i32 = 0;
    return checkOsUnit(rtPipeClose(h, addrOf(err)), err);
}

#[noncopyable]
public struct ChildStdin : Writer, Closer {
    private var handle: i64;

    func __construct__(&self, handle: i64) -> void { self.handle = handle; }

    public func isOpen(&const self) -> bool { return self.handle >= 0; }
    public func rawHandle(&const self) -> i64 { return self.handle; }

    public func write(&self, buf: slice[u8]) -> Result[usize, IoError] {
        if (self.handle < 0) { return Result[usize, IoError].err(IoError(IoErrorKind.BrokenPipe, "child stdin pipe is closed")); }
        if (buf.len() == 0) { return Result[usize, IoError].ok(0); }
        var err: i32 = 0;
        return checkOsSize(rtPipeWrite(self.handle, buf.asPtr(), buf.len(), addrOf(err)), err);
    }

    public func flush(&self) -> Result[tuple[], IoError] { return Result[tuple[], IoError].ok(()); }
    public func close(&self) -> Result[tuple[], IoError] { return closePipeHandle(self.handle); }

    public func __move_assign__(&self, other: &Self) -> void {
        if (addrOf(self) == addrOf(other)) { return; }
        _ = self.close();
        self.handle = other.handle;
        other.handle = -1;
    }

    public func __deinit__(&self) -> void { _ = self.close(); }
}

#[noncopyable]
public struct ChildStdout : Reader, Closer {
    private var handle: i64;

    func __construct__(&self, handle: i64) -> void { self.handle = handle; }

    public func isOpen(&const self) -> bool { return self.handle >= 0; }
    public func rawHandle(&const self) -> i64 { return self.handle; }

    func intoRawHandle(self) -> i64 {
        var owned = move(self);
        const h = owned.handle;
        owned.handle = -1;
        return h;
    }

    public func read(&self, buf: mut_slice[u8]) -> Result[usize, IoError] {
        if (self.handle < 0) { return Result[usize, IoError].err(IoError(IoErrorKind.BrokenPipe, "child stdout pipe is closed")); }
        if (buf.len() == 0) { return Result[usize, IoError].ok(0); }
        var err: i32 = 0;
        return checkOsSize(rtPipeRead(self.handle, buf.asMutPtr(), buf.len(), addrOf(err)), err);
    }

    public func close(&self) -> Result[tuple[], IoError] { return closePipeHandle(self.handle); }

    public func __move_assign__(&self, other: &Self) -> void {
        if (addrOf(self) == addrOf(other)) { return; }
        _ = self.close();
        self.handle = other.handle;
        other.handle = -1;
    }

    public func __deinit__(&self) -> void { _ = self.close(); }
}

#[noncopyable]
public struct ChildStderr : Reader, Closer {
    private var handle: i64;

    func __construct__(&self, handle: i64) -> void { self.handle = handle; }

    public func isOpen(&const self) -> bool { return self.handle >= 0; }
    public func rawHandle(&const self) -> i64 { return self.handle; }

    func intoRawHandle(self) -> i64 {
        var owned = move(self);
        const h = owned.handle;
        owned.handle = -1;
        return h;
    }

    public func read(&self, buf: mut_slice[u8]) -> Result[usize, IoError] {
        if (self.handle < 0) { return Result[usize, IoError].err(IoError(IoErrorKind.BrokenPipe, "child stderr pipe is closed")); }
        if (buf.len() == 0) { return Result[usize, IoError].ok(0); }
        var err: i32 = 0;
        return checkOsSize(rtPipeRead(self.handle, buf.asMutPtr(), buf.len(), addrOf(err)), err);
    }

    public func close(&self) -> Result[tuple[], IoError] { return closePipeHandle(self.handle); }

    public func __move_assign__(&self, other: &Self) -> void {
        if (addrOf(self) == addrOf(other)) { return; }
        _ = self.close();
        self.handle = other.handle;
        other.handle = -1;
    }

    public func __deinit__(&self) -> void { _ = self.close(); }
}

// ============================================================================
// Stdio, ExitStatus, Output
// ============================================================================

public enum Stdio {
    case Inherit = 0, Null = 1, Piped = 2;
}

public struct ExitStatus : Display, Debug {
    public var exitCode: i32;

    public func __construct__(&self, exitCode: i32 = 0) -> void { self.exitCode = exitCode; }
    public func code(&const self) -> i32 { return self.exitCode; }
    public func success(&const self) -> bool { return self.exitCode == 0; }

    // On POSIX, returns the terminating signal number when the child was killed by a signal (encoded as 128 + sig).
    public func signal(&const self) -> optional[i32] {
        if (!isWindowsHost() && self.exitCode > 128 && self.exitCode <= 255) {
            return optional[i32](self.exitCode - 128);
        }
        return optional[i32]();
    }

    public func formatTo(&const self, out: &TextSink) -> void {
        const sig = self.signal();
        if (sig.hasValue()) {
            out.writeStr("signal: ");
            out.writeStr(sig.value().toString());
        } else {
            out.writeStr("exit status: ");
            out.writeStr(self.exitCode.toString());
        }
    }

    public func debugTo(&const self, out: &TextSink) -> void {
        out.writeStr("ExitStatus(");
        out.writeStr(self.exitCode.toString());
        out.writeStr(")");
    }

    public func __eq__(&const self, other: &const Self) -> bool { return self.exitCode == other.exitCode; }
}

#[noncopyable]
public struct Output {
    public var status: ExitStatus;
    public var stdout: List[u8];
    public var stderr: List[u8];

    public func stdoutString(&const self) -> string { return fromUtf8Lossy(self.stdout.asSlice()); }
    public func stderrString(&const self) -> string { return fromUtf8Lossy(self.stderr.asSlice()); }
}

#[noncopyable]
private struct DrainContext {
    public var outBuf: List[u8];
    public var errBuf: List[u8];

    public func __construct__(&self) -> void {
        self.outBuf = List[u8]();
        self.errBuf = List[u8]();
    }
}

#[abi("C")]
private func onDrainPipeData(rawCtx: *u8, which: u32, data: *const u8, len: usize) -> void {
    if (rawCtx == nullptr || data == nullptr || len == 0) {
        return;
    }
    const ctx = ptrCast[*DrainContext](rawCtx);
    const view = slice[u8].fromRawParts(data, len);
    if (which == 0) {
        ctx->outBuf.extendFromSlice(view);
    } else {
        ctx->errBuf.extendFromSlice(view);
    }
}

// ============================================================================
// Child — RAII child process handle with optional piped stdio handles
// ============================================================================

#[noncopyable]
public struct Child {
    private var handle: *u8;
    private var stdinPipe: optional[ChildStdin];
    private var stdoutPipe: optional[ChildStdout];
    private var stderrPipe: optional[ChildStderr];

    private func __construct__(&self, handle: *u8, stdinFd: i64, stdoutFd: i64, stderrFd: i64) -> void {
        self.handle = handle;
        self.stdinPipe = if (stdinFd >= 0) optional[ChildStdin](ChildStdin(stdinFd)) else optional[ChildStdin]();
        self.stdoutPipe = if (stdoutFd >= 0) optional[ChildStdout](ChildStdout(stdoutFd)) else optional[ChildStdout]();
        self.stderrPipe = if (stderrFd >= 0) optional[ChildStderr](ChildStderr(stderrFd)) else optional[ChildStderr]();
    }

    public func id(&const self) -> u32 {
        if (self.handle == nullptr) { return 0; }
        return rtProcChildId(self.handle);
    }

    public func stdin(&self) -> *ChildStdin { return self.stdinPipe.asMutPtr(); }
    public func stdout(&self) -> *ChildStdout { return self.stdoutPipe.asMutPtr(); }
    public func stderr(&self) -> *ChildStderr { return self.stderrPipe.asMutPtr(); }

    public func takeStdin(&self) -> optional[ChildStdin] {
        if (!self.stdinPipe.hasValue()) { return optional[ChildStdin](); }
        return optional[ChildStdin](self.stdinPipe.take());
    }

    public func takeStdout(&self) -> optional[ChildStdout] {
        if (!self.stdoutPipe.hasValue()) { return optional[ChildStdout](); }
        return optional[ChildStdout](self.stdoutPipe.take());
    }

    public func takeStderr(&self) -> optional[ChildStderr] {
        if (!self.stderrPipe.hasValue()) { return optional[ChildStderr](); }
        return optional[ChildStderr](self.stderrPipe.take());
    }

    public func wait(&self) -> Result[ExitStatus, IoError] {
        if (self.handle == nullptr) {
            return Result[ExitStatus, IoError].err(IoError(IoErrorKind.InvalidInput, "child process handle is closed"));
        }
        self.stdinPipe.reset();
        var code: i32 = 0;
        var err: i32 = 0;
        if (rtProcChildWait(self.handle, addrOf(code), addrOf(err)) != 0) {
            return Result[ExitStatus, IoError].err(IoError.fromOsError(err));
        }
        return Result[ExitStatus, IoError].ok(ExitStatus(code));
    }

    public func tryWait(&self) -> Result[optional[ExitStatus], IoError] {
        if (self.handle == nullptr) {
            return Result[optional[ExitStatus], IoError].err(IoError(IoErrorKind.InvalidInput, "child process handle is closed"));
        }
        var done: u8 = 0;
        var code: i32 = 0;
        var err: i32 = 0;
        if (rtProcChildTryWait(self.handle, addrOf(done), addrOf(code), addrOf(err)) != 0) {
            return Result[optional[ExitStatus], IoError].err(IoError.fromOsError(err));
        }
        if (done == 0) {
            return Result[optional[ExitStatus], IoError].ok(optional[ExitStatus]());
        }
        return Result[optional[ExitStatus], IoError].ok(optional[ExitStatus](ExitStatus(code)));
    }

    public func kill(&self) -> Result[tuple[], IoError] {
        if (self.handle == nullptr) {
            return Result[tuple[], IoError].ok(());
        }
        var err: i32 = 0;
        return checkOsUnit(rtProcChildKill(self.handle, addrOf(err)), err);
    }

    // Concurrently drains stdout and stderr pipes to prevent pipe-buffer deadlocks before waiting.
    public func waitWithOutput(self) -> Result[Output, IoError] {
        var owned = move(self);
        owned.stdinPipe.reset();
        var outFd: i64 = -1;
        var errFd: i64 = -1;
        if (owned.stdoutPipe.hasValue()) {
            outFd = owned.stdoutPipe.take().intoRawHandle();
        }
        if (owned.stderrPipe.hasValue()) {
            errFd = owned.stderrPipe.take().intoRawHandle();
        }
        var drain = DrainContext();
        if (outFd >= 0 || errFd >= 0) {
            var drainErr: i32 = 0;
            const rc = rtProcDrainPipes(outFd, errFd, onDrainPipeData, ptrCast[*u8](addrOf(drain)), addrOf(drainErr));
            var closeErr: i32 = 0;
            if (outFd >= 0) { _ = rtPipeClose(outFd, addrOf(closeErr)); }
            if (errFd >= 0) { _ = rtPipeClose(errFd, addrOf(closeErr)); }
            if (rc != 0) {
                // Still reap the child handle to avoid leaving a POSIX zombie process.
                _ = owned.wait();
                return Result[Output, IoError].err(IoError.fromOsError(drainErr));
            }
        }
        var st = owned.wait();
        if (st.isErr()) {
            return Result[Output, IoError].err(st.takeError());
        }
        var outBytes = List[u8]();
        var errBytes = List[u8]();
        swap(outBytes, drain.outBuf);
        swap(errBytes, drain.errBuf);
        return Result[Output, IoError].ok(Output(status = st.value(), stdout = move(outBytes), stderr = move(errBytes)));
    }

    public func __move_assign__(&self, other: &Self) -> void {
        if (addrOf(self) == addrOf(other)) {
            return;
        }
        self.stdinPipe.reset();
        self.stdoutPipe.reset();
        self.stderrPipe.reset();
        if (self.handle != nullptr) {
            rtProcChildDestroy(self.handle);
        }
        self.handle = other.handle;
        swap(self.stdinPipe, other.stdinPipe);
        swap(self.stdoutPipe, other.stdoutPipe);
        swap(self.stderrPipe, other.stderrPipe);
        other.handle = nullptr;
    }

    public func __deinit__(&self) -> void {
        self.stdinPipe.reset();
        self.stdoutPipe.reset();
        self.stderrPipe.reset();
        if (self.handle != nullptr) {
            rtProcChildDestroy(self.handle);
            self.handle = nullptr;
        }
    }
}

// ============================================================================
// Command — Builder for spawning external programs
// ============================================================================

#[noncopyable]
public struct Command {
    private var program: string;
    private var argv: List[string];
    private var cwd: string;
    private var envKeys: List[string];
    private var envVals: List[optional[string]]; // empty optional marks explicit env removal
    private var clearEnvFlag: bool;
    private var stdinCfg: Stdio;
    private var stdinExplicit: bool;
    private var stdoutCfg: Stdio;
    private var stderrCfg: Stdio;

    public func __construct__(&self, program: string) -> void {
        self.program = move(program);
        self.argv = List[string]();
        self.cwd = "";
        self.envKeys = List[string]();
        self.envVals = List[optional[string]]();
        self.clearEnvFlag = false;
        self.stdinCfg = Stdio.Inherit;
        self.stdinExplicit = false;
        self.stdoutCfg = Stdio.Inherit;
        self.stderrCfg = Stdio.Inherit;
    }

    public func arg(&self, value: string) -> &Self {
        self.argv.push(move(value));
        return self;
    }

    public func args(&self, values: slice[string]) -> &Self {
        for (var i: usize = 0; i < values.len(); i += 1) {
            self.argv.push(values.getUnchecked(i));
        }
        return self;
    }

    public func currentDir(&self, dir: string) -> &Self {
        self.cwd = move(dir);
        return self;
    }

    public func currentDir(&self, dir: &const PathBuf) -> &Self {
        self.cwd = dir.toString();
        return self;
    }

    public func currentDir(&self, dir: &const Path) -> &Self {
        self.cwd = dir.toString();
        return self;
    }

    public func env(&self, key: string, value: string) -> &Self {
        self.envKeys.push(move(key));
        self.envVals.push(optional[string](move(value)));
        return self;
    }

    public func envRemove(&self, key: string) -> &Self {
        self.envKeys.push(move(key));
        self.envVals.push(optional[string]());
        return self;
    }

    public func envClear(&self) -> &Self {
        self.clearEnvFlag = true;
        self.envKeys.clear();
        self.envVals.clear();
        return self;
    }

    public func stdin(&self, cfg: Stdio) -> &Self { self.stdinCfg = cfg; self.stdinExplicit = true; return self; }
    public func stdout(&self, cfg: Stdio) -> &Self { self.stdoutCfg = cfg; return self; }
    public func stderr(&self, cfg: Stdio) -> &Self { self.stderrCfg = cfg; return self; }

    private func spawnWithStdio(&const self, stdinMode: Stdio, stdoutMode: Stdio, stderrMode: Stdio) -> Result[Child, IoError] {
        const argCount = self.argv.len();
        var argPtrs = List[*const u8].withCapacity(argCount);
        var argLens = List[usize].withCapacity(argCount);
        for (var i: usize = 0; i < argCount; i += 1) {
            const b = self.argv[i].bytes();
            argPtrs.push(b.asPtr());
            argLens.push(b.len());
        }
        const envCount = self.envKeys.len();
        var ekPtrs = List[*const u8].withCapacity(envCount);
        var ekLens = List[usize].withCapacity(envCount);
        var evPtrs = List[*const u8].withCapacity(envCount);
        var evLens = List[usize].withCapacity(envCount);
        for (var i: usize = 0; i < envCount; i += 1) {
            const kb = self.envKeys[i].bytes();
            ekPtrs.push(kb.asPtr());
            ekLens.push(kb.len());
            const valOpt: &const optional[string] = self.envVals[i];
            if (valOpt.hasValue()) {
                const vb = valOpt.value().bytes();
                evPtrs.push(vb.asPtr());
                evLens.push(vb.len());
            } else {
                evPtrs.push(nullptr);
                evLens.push(usize.MAX);
            }
        }
        const pb = self.program.bytes();
        const cb = self.cwd.bytes();
        var inFd: i64 = -1;
        var outFd: i64 = -1;
        var errFd: i64 = -1;
        var err: i32 = 0;
        const h = rtProcSpawn(
            pb.asPtr(), pb.len(),
            argPtrs.asSlice().asPtr(), argLens.asSlice().asPtr(), argCount,
            cb.asPtr(), cb.len(),
            ekPtrs.asSlice().asPtr(), ekLens.asSlice().asPtr(),
            evPtrs.asSlice().asPtr(), evLens.asSlice().asPtr(), envCount,
            if (self.clearEnvFlag) cast[u8](1) else cast[u8](0),
            cast[u32](stdinMode), cast[u32](stdoutMode), cast[u32](stderrMode),
            addrOf(inFd), addrOf(outFd), addrOf(errFd),
            addrOf(err)
        );
        if (h == nullptr) {
            return Result[Child, IoError].err(IoError.fromOsError(err));
        }
        return Result[Child, IoError].ok(Child(h, inFd, outFd, errFd));
    }

    public func spawn(&const self) -> Result[Child, IoError] {
        return self.spawnWithStdio(self.stdinCfg, self.stdoutCfg, self.stderrCfg);
    }

    public func status(&const self) -> Result[ExitStatus, IoError] {
        var cRes = self.spawn();
        if (cRes.isErr()) {
            return Result[ExitStatus, IoError].err(cRes.takeError());
        }
        var child = cRes.take();
        return child.wait();
    }

    public func output(&const self) -> Result[Output, IoError] {
        const effectiveStdin = if (self.stdinExplicit) self.stdinCfg else Stdio.Null;
        var cRes = self.spawnWithStdio(effectiveStdin, Stdio.Piped, Stdio.Piped);
        if (cRes.isErr()) {
            return Result[Output, IoError].err(cRes.takeError());
        }
        return cRes.take().waitWithOutput();
    }
}
