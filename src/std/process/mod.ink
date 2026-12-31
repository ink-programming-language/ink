// std.process — Process lifecycle, child process spawning with piped stdio, exit status, and Ctrl-C hook.

from std.core import Result, fromUtf8Lossy;
from std.collections import List;
from std.io import IoError, IoErrorKind, readAll;
from std.fs import File;

#[abi("C"), linkImport("__ink_proc_pid")]
private func rtProcPid() -> u32;

#[abi("C"), linkImport("__ink_proc_exit")]
private func rtProcExit(code: i32) -> void;

#[abi("C"), linkImport("__ink_proc_abort")]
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

public using CtrlCHandler = #[abi("C")] func(*u8) -> void;

#[abi("C"), linkImport("__ink_proc_set_ctrlc_handler")]
private func rtProcSetCtrlCHandler(handler: CtrlCHandler, userData: *u8) -> bool;

// ============================================================================
// Current process helpers
// ============================================================================

public func pid() -> u32 {
    return rtProcPid();
}

public func exit(code: i32) -> void {
    rtProcExit(code);
}

public func abort() -> void {
    rtProcAbort();
}

public func setCtrlCHandler(handler: CtrlCHandler, userData: *u8 = nullptr) -> bool {
    return rtProcSetCtrlCHandler(handler, userData);
}

// ============================================================================
// Stdio, ExitStatus, Output
// ============================================================================

public enum Stdio {
    case Inherit = 0, Null = 1, Piped = 2;
}

public struct ExitStatus {
    public var exitCode: i32;

    public func __construct__(&self, exitCode: i32 = 0) -> void {
        self.exitCode = exitCode;
    }

    public func code(&const self) -> i32 {
        return self.exitCode;
    }

    public func success(&const self) -> bool {
        return self.exitCode == 0;
    }

    public func __eq__(&const self, other: &const Self) -> bool {
        return self.exitCode == other.exitCode;
    }
}

#[noncopyable]
public struct Output {
    public var status: ExitStatus;
    public var stdout: List[u8];
    public var stderr: List[u8];

    public func stdoutString(&const self) -> string {
        return fromUtf8Lossy(self.stdout.asSlice());
    }

    public func stderrString(&const self) -> string {
        return fromUtf8Lossy(self.stderr.asSlice());
    }
}

// ============================================================================
// Child — RAII child process handle with optional piped stdio Files
// ============================================================================

#[noncopyable]
public struct Child {
    private var handle: *u8;
    private var stdinPipe: optional[File];
    private var stdoutPipe: optional[File];
    private var stderrPipe: optional[File];

    private func __construct__(&self, handle: *u8, stdinFd: i64, stdoutFd: i64, stderrFd: i64) -> void {
        self.handle = handle;
        self.stdinPipe = if (stdinFd >= 0) optional[File](File.fromRawHandle(stdinFd)) else optional[File]();
        self.stdoutPipe = if (stdoutFd >= 0) optional[File](File.fromRawHandle(stdoutFd)) else optional[File]();
        self.stderrPipe = if (stderrFd >= 0) optional[File](File.fromRawHandle(stderrFd)) else optional[File]();
    }

    public func id(&const self) -> u32 {
        if (self.handle == nullptr) { return 0; }
        return rtProcChildId(self.handle);
    }

    public func stdin(&self) -> *File { return self.stdinPipe.asMutPtr(); }
    public func stdout(&self) -> *File { return self.stdoutPipe.asMutPtr(); }
    public func stderr(&self) -> *File { return self.stderrPipe.asMutPtr(); }

    public func takeStdin(&self) -> optional[File] {
        if (!self.stdinPipe.hasValue()) { return optional[File](); }
        return optional[File](self.stdinPipe.take());
    }

    public func takeStdout(&self) -> optional[File] {
        if (!self.stdoutPipe.hasValue()) { return optional[File](); }
        return optional[File](self.stdoutPipe.take());
    }

    public func takeStderr(&self) -> optional[File] {
        if (!self.stderrPipe.hasValue()) { return optional[File](); }
        return optional[File](self.stderrPipe.take());
    }

    public func wait(&self) -> Result[ExitStatus, IoError] {
        if (self.handle == nullptr) {
            return Result[ExitStatus, IoError].err(IoError(IoErrorKind.InvalidInput, "child process handle is closed"));
        }
        // Drop stdin pipe so child sees EOF if waiting on stdin.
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
        if (rtProcChildKill(self.handle, addrOf(err)) != 0) {
            return Result[tuple[], IoError].err(IoError.fromOsError(err));
        }
        return Result[tuple[], IoError].ok(());
    }

    public func waitWithOutput(self) -> Result[Output, IoError] {
        var owned = move(self);
        owned.stdinPipe.reset();
        var outBytes = List[u8]();
        var errBytes = List[u8]();
        if (owned.stdoutPipe.hasValue()) {
            var f = owned.stdoutPipe.take();
            var r = readAll(f);
            if (r.isErr()) {
                return Result[Output, IoError].err(r.takeError());
            }
            outBytes = r.take();
        }
        if (owned.stderrPipe.hasValue()) {
            var f = owned.stderrPipe.take();
            var r = readAll(f);
            if (r.isErr()) {
                return Result[Output, IoError].err(r.takeError());
            }
            errBytes = r.take();
        }
        var st = owned.wait();
        if (st.isErr()) {
            return Result[Output, IoError].err(st.takeError());
        }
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
    private var envVals: List[string];
    private var clearEnvFlag: bool;
    private var stdinCfg: Stdio;
    private var stdoutCfg: Stdio;
    private var stderrCfg: Stdio;

    public func __construct__(&self, program: string) -> void {
        self.program = move(program);
        self.argv = List[string]();
        self.cwd = "";
        self.envKeys = List[string]();
        self.envVals = List[string]();
        self.clearEnvFlag = false;
        self.stdinCfg = Stdio.Inherit;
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

    public func env(&self, key: string, value: string) -> &Self {
        self.envKeys.push(move(key));
        self.envVals.push(move(value));
        return self;
    }

    public func envClear(&self) -> &Self {
        self.clearEnvFlag = true;
        self.envKeys.clear();
        self.envVals.clear();
        return self;
    }

    public func stdin(&self, cfg: Stdio) -> &Self {
        self.stdinCfg = cfg;
        return self;
    }

    public func stdout(&self, cfg: Stdio) -> &Self {
        self.stdoutCfg = cfg;
        return self;
    }

    public func stderr(&self, cfg: Stdio) -> &Self {
        self.stderrCfg = cfg;
        return self;
    }

    public func spawn(&const self) -> Result[Child, IoError] {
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
            const vb = self.envVals[i].bytes();
            ekPtrs.push(kb.asPtr());
            ekLens.push(kb.len());
            evPtrs.push(vb.asPtr());
            evLens.push(vb.len());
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
            cast[u32](self.stdinCfg), cast[u32](self.stdoutCfg), cast[u32](self.stderrCfg),
            addrOf(inFd), addrOf(outFd), addrOf(errFd),
            addrOf(err)
        );
        if (h == nullptr) {
            return Result[Child, IoError].err(IoError.fromOsError(err));
        }
        return Result[Child, IoError].ok(Child(h, inFd, outFd, errFd));
    }

    public func status(&const self) -> Result[ExitStatus, IoError] {
        var cRes = self.spawn();
        if (cRes.isErr()) {
            return Result[ExitStatus, IoError].err(cRes.takeError());
        }
        var child = cRes.take();
        return child.wait();
    }

    public func output(&self) -> Result[Output, IoError] {
        const prevOut = self.stdoutCfg;
        const prevErr = self.stderrCfg;
        self.stdoutCfg = Stdio.Piped;
        self.stderrCfg = Stdio.Piped;
        var cRes = self.spawn();
        self.stdoutCfg = prevOut;
        self.stderrCfg = prevErr;
        if (cRes.isErr()) {
            return Result[Output, IoError].err(cRes.takeError());
        }
        return cRes.take().waitWithOutput();
    }
}
