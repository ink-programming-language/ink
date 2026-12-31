// std.env — Environment variables, command-line arguments, working/system directories, and host platform queries.

from std.core import Result, fromUtf8Lossy;
from std.collections import List, Map;
from std.io import IoError;
from std.path import PathBuf;

#[abi("C"), linkImport("__ink_env_get")]
private func rtEnvGet(namePtr: *const u8, nameLen: usize, outBuf: *u8, outCap: usize, outLen: *usize) -> i32;

#[abi("C"), linkImport("__ink_env_set")]
private func rtEnvSet(namePtr: *const u8, nameLen: usize, valPtr: *const u8, valLen: usize, outErr: *i32) -> i32;

#[abi("C"), linkImport("__ink_env_remove")]
private func rtEnvRemove(namePtr: *const u8, nameLen: usize, outErr: *i32) -> i32;

#[abi("C"), linkImport("__ink_env_list_create")]
private func rtEnvListCreate() -> *u8;

#[abi("C"), linkImport("__ink_env_list_count")]
private func rtEnvListCount(list: *u8) -> usize;

#[abi("C"), linkImport("__ink_env_list_get")]
private func rtEnvListGet(list: *u8, idx: usize, outKey: **const u8, outKeyLen: *usize, outVal: **const u8, outValLen: *usize) -> bool;

#[abi("C"), linkImport("__ink_env_list_destroy")]
private func rtEnvListDestroy(list: *u8) -> void;

#[abi("C"), linkImport("__ink_env_args_count")]
private func rtEnvArgsCount() -> usize;

#[abi("C"), linkImport("__ink_env_args_get")]
private func rtEnvArgsGet(idx: usize, outBuf: *u8, outCap: usize, outLen: *usize) -> i32;

#[abi("C"), linkImport("__ink_env_current_dir")]
private func rtEnvCurrentDir(outBuf: *u8, outCap: usize, outLen: *usize, outErr: *i32) -> i32;

#[abi("C"), linkImport("__ink_env_set_current_dir")]
private func rtEnvSetCurrentDir(pathPtr: *const u8, pathLen: usize, outErr: *i32) -> i32;

#[abi("C"), linkImport("__ink_env_current_exe")]
private func rtEnvCurrentExe(outBuf: *u8, outCap: usize, outLen: *usize, outErr: *i32) -> i32;

#[abi("C"), linkImport("__ink_env_temp_dir")]
private func rtEnvTempDir(outBuf: *u8, outCap: usize, outLen: *usize, outErr: *i32) -> i32;

#[abi("C"), linkImport("__ink_env_home_dir")]
private func rtEnvHomeDir(outBuf: *u8, outCap: usize, outLen: *usize) -> i32;

#[abi("C"), linkImport("__ink_os_platform_id")]
private func rtOsPlatformId() -> u32;

#[abi("C"), linkImport("__ink_os_arch_id")]
private func rtOsArchId() -> u32;

#[abi("C"), linkImport("__ink_os_cpu_count")]
private func rtOsCpuCount() -> usize;

// ============================================================================
// Command-line arguments
// ============================================================================

public func argCount() -> usize {
    return rtEnvArgsCount();
}

public func argAt(index: usize) -> optional[string] {
    var cap: usize = 256;
    while (true) {
        const buf = allocBuffer[u8](cap);
        var outLen: usize = 0;
        const status = rtEnvArgsGet(index, buf.asMutPtr(), cap, addrOf(outLen));
        if (status == -1 && outLen > cap) {
            freeBuffer[u8](buf);
            cap = outLen + 16;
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

public func args() -> List[string] {
    const n = rtEnvArgsCount();
    var out = List[string].withCapacity(n);
    for (var i: usize = 0; i < n; i += 1) {
        var a = argAt(i);
        if (a.hasValue()) {
            out.push(a.take());
        }
    }
    return out;
}

// ============================================================================
// Environment variables
// ============================================================================

public func getVar(name: &const string) -> optional[string] {
    const nb = name.bytes();
    var cap: usize = 256;
    while (true) {
        const buf = allocBuffer[u8](cap);
        var outLen: usize = 0;
        const status = rtEnvGet(nb.asPtr(), nb.len(), buf.asMutPtr(), cap, addrOf(outLen));
        if (status == -1 && outLen > cap) {
            freeBuffer[u8](buf);
            cap = outLen + 16;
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

public func setVar(name: &const string, value: &const string) -> Result[tuple[], IoError] {
    const nb = name.bytes();
    const vb = value.bytes();
    var err: i32 = 0;
    if (rtEnvSet(nb.asPtr(), nb.len(), vb.asPtr(), vb.len(), addrOf(err)) != 0) {
        return Result[tuple[], IoError].err(IoError.fromOsError(err));
    }
    return Result[tuple[], IoError].ok(());
}

public func removeVar(name: &const string) -> Result[tuple[], IoError] {
    const nb = name.bytes();
    var err: i32 = 0;
    if (rtEnvRemove(nb.asPtr(), nb.len(), addrOf(err)) != 0) {
        return Result[tuple[], IoError].err(IoError.fromOsError(err));
    }
    return Result[tuple[], IoError].ok(());
}

public func vars() -> List[tuple[string, string]] {
    const list = rtEnvListCreate();
    if (list == nullptr) {
        return List[tuple[string, string]]();
    }
    const n = rtEnvListCount(list);
    var out = List[tuple[string, string]].withCapacity(n);
    for (var i: usize = 0; i < n; i += 1) {
        var kp: *const u8 = nullptr;
        var kl: usize = 0;
        var vp: *const u8 = nullptr;
        var vl: usize = 0;
        if (rtEnvListGet(list, i, addrOf(kp), addrOf(kl), addrOf(vp), addrOf(vl))) {
            const k = fromUtf8Lossy(slice[u8].fromRawParts(kp, kl));
            const v = fromUtf8Lossy(slice[u8].fromRawParts(vp, vl));
            out.push((move(k), move(v)));
        }
    }
    rtEnvListDestroy(list);
    return out;
}

public func varMap() -> Map[string, string] {
    var entries = vars();
    var out = Map[string, string].withCapacity(entries.len());
    for (var i: usize = 0; i < entries.len(); i += 1) {
        const (k, v) = entries[i];
        _ = out.insert(k, v);
    }
    return out;
}

// ============================================================================
// Working directory, executable, temp dir, home dir
// ============================================================================

public func currentDir() -> Result[PathBuf, IoError] {
    var cap: usize = 512;
    while (true) {
        const buf = allocBuffer[u8](cap);
        var outLen: usize = 0;
        var err: i32 = 0;
        const status = rtEnvCurrentDir(buf.asMutPtr(), cap, addrOf(outLen), addrOf(err));
        if (status == -1 && outLen > cap) {
            freeBuffer[u8](buf);
            cap = outLen + 16;
            continue;
        }
        if (status != 1) {
            freeBuffer[u8](buf);
            return Result[PathBuf, IoError].err(IoError.fromOsError(err));
        }
        const view: slice[u8] = buf;
        const p = PathBuf(fromUtf8Lossy(view[0..outLen]));
        freeBuffer[u8](buf);
        return Result[PathBuf, IoError].ok(move(p));
    }
}

public func setCurrentDir(path: &const string) -> Result[tuple[], IoError] {
    const pb = path.bytes();
    var err: i32 = 0;
    if (rtEnvSetCurrentDir(pb.asPtr(), pb.len(), addrOf(err)) != 0) {
        return Result[tuple[], IoError].err(IoError.fromOsError(err));
    }
    return Result[tuple[], IoError].ok(());
}

public func currentExe() -> Result[PathBuf, IoError] {
    var cap: usize = 512;
    while (true) {
        const buf = allocBuffer[u8](cap);
        var outLen: usize = 0;
        var err: i32 = 0;
        const status = rtEnvCurrentExe(buf.asMutPtr(), cap, addrOf(outLen), addrOf(err));
        if (status == -1 && outLen > cap) {
            freeBuffer[u8](buf);
            cap = outLen + 16;
            continue;
        }
        if (status != 1) {
            freeBuffer[u8](buf);
            return Result[PathBuf, IoError].err(IoError.fromOsError(err));
        }
        const view: slice[u8] = buf;
        const p = PathBuf(fromUtf8Lossy(view[0..outLen]));
        freeBuffer[u8](buf);
        return Result[PathBuf, IoError].ok(move(p));
    }
}

public func tempDir() -> Result[PathBuf, IoError] {
    var cap: usize = 512;
    while (true) {
        const buf = allocBuffer[u8](cap);
        var outLen: usize = 0;
        var err: i32 = 0;
        const status = rtEnvTempDir(buf.asMutPtr(), cap, addrOf(outLen), addrOf(err));
        if (status == -1 && outLen > cap) {
            freeBuffer[u8](buf);
            cap = outLen + 16;
            continue;
        }
        if (status != 1) {
            freeBuffer[u8](buf);
            return Result[PathBuf, IoError].err(IoError.fromOsError(err));
        }
        const view: slice[u8] = buf;
        const p = PathBuf(fromUtf8Lossy(view[0..outLen]));
        freeBuffer[u8](buf);
        return Result[PathBuf, IoError].ok(move(p));
    }
}

public func homeDir() -> optional[PathBuf] {
    var cap: usize = 512;
    while (true) {
        const buf = allocBuffer[u8](cap);
        var outLen: usize = 0;
        const status = rtEnvHomeDir(buf.asMutPtr(), cap, addrOf(outLen));
        if (status == -1 && outLen > cap) {
            freeBuffer[u8](buf);
            cap = outLen + 16;
            continue;
        }
        if (status != 1) {
            freeBuffer[u8](buf);
            return optional[PathBuf]();
        }
        const view: slice[u8] = buf;
        const p = PathBuf(fromUtf8Lossy(view[0..outLen]));
        freeBuffer[u8](buf);
        return optional[PathBuf](move(p));
    }
}

// ============================================================================
// Host OS, architecture, and CPU queries
// ============================================================================

public enum Platform {
    case Unknown = 0, Windows = 1, Linux = 2, MacOS = 3;
}

public enum Arch {
    case Unknown = 0, X86_64 = 1, AArch64 = 2, X86 = 3, Arm = 4;
}

public func osPlatform() -> Platform {
    switch (rtOsPlatformId()) {
        case 1: { return Platform.Windows; }
        case 2: { return Platform.Linux; }
        case 3: { return Platform.MacOS; }
        default: { return Platform.Unknown; }
    }
}

public func osName() -> string {
    switch (osPlatform()) {
        case Platform.Windows: { return "windows"; }
        case Platform.Linux: { return "linux"; }
        case Platform.MacOS: { return "macos"; }
        case Platform.Unknown: { return "unknown"; }
    }
}

public func osFamily() -> string {
    return if (osPlatform() == Platform.Windows) "windows" else "unix";
}

public func arch() -> Arch {
    switch (rtOsArchId()) {
        case 1: { return Arch.X86_64; }
        case 2: { return Arch.AArch64; }
        case 3: { return Arch.X86; }
        case 4: { return Arch.Arm; }
        default: { return Arch.Unknown; }
    }
}

public func archName() -> string {
    switch (arch()) {
        case Arch.X86_64: { return "x86_64"; }
        case Arch.AArch64: { return "aarch64"; }
        case Arch.X86: { return "x86"; }
        case Arch.Arm: { return "arm"; }
        case Arch.Unknown: { return "unknown"; }
    }
}

public func exeSuffix() -> string {
    return if (osPlatform() == Platform.Windows) ".exe" else "";
}

public func dllPrefix() -> string {
    return if (osPlatform() == Platform.Windows) "" else "lib";
}

public func dllSuffix() -> string {
    switch (osPlatform()) {
        case Platform.Windows: { return ".dll"; }
        case Platform.MacOS: { return ".dylib"; }
        default: { return ".so"; }
    }
}

public func cpuCount() -> usize {
    return rtOsCpuCount();
}
