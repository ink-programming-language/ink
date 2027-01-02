// std.env — Environment variables, command-line arguments, working/system directories, and host platform queries.

from std.core import Result, fromUtf8Lossy, fromUtf8Unchecked;
from std.platform import Arch as PlatformArch, Platform as HostPlatform, arch as platformArch, archName as platformArchName, cpuCount as platformCpuCount, dllPrefix as platformDllPrefix, dllSuffix as platformDllSuffix, exeSuffix as platformExeSuffix, isLittleEndian as platformIsLittleEndian, isWindowsHost as platformIsWindowsHost, lineEnding as platformLineEnding, osFamily as platformOsFamily, osName as platformOsName, osPlatform as platformOsPlatform, pathSeparator as platformPathSeparator, pointerBits as platformPointerBits;
from std.collections import List, Map;
from std.fmt import StringBuilder;
from std.io import IoError, checkOsUnit, queryPalOptionalString, queryPalString;
from std.path import Path, PathBuf;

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

// ============================================================================
// Command-line arguments
// ============================================================================

public func argCount() -> usize {
    return rtEnvArgsCount();
}

public func argAt(index: usize) -> optional[string] {
    return queryPalOptionalString(lambda[index](buf: *u8, cap: usize, outLen: *usize) -> i32 {
        return rtEnvArgsGet(index, buf, cap, outLen);
    }, 256);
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
    return queryPalOptionalString(lambda[nb](buf: *u8, cap: usize, outLen: *usize) -> i32 {
        return rtEnvGet(nb.asPtr(), nb.len(), buf, cap, outLen);
    }, 256);
}

public func setVar(name: &const string, value: &const string) -> Result[tuple[], IoError] {
    const nb = name.bytes();
    const vb = value.bytes();
    var err: i32 = 0;
    return checkOsUnit(rtEnvSet(nb.asPtr(), nb.len(), vb.asPtr(), vb.len(), addrOf(err)), err);
}

public func removeVar(name: &const string) -> Result[tuple[], IoError] {
    const nb = name.bytes();
    var err: i32 = 0;
    return checkOsUnit(rtEnvRemove(nb.asPtr(), nb.len(), addrOf(err)), err);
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
    const list = rtEnvListCreate();
    if (list == nullptr) {
        return Map[string, string]();
    }
    const n = rtEnvListCount(list);
    var out = Map[string, string].withCapacity(n);
    for (var i: usize = 0; i < n; i += 1) {
        var kp: *const u8 = nullptr;
        var kl: usize = 0;
        var vp: *const u8 = nullptr;
        var vl: usize = 0;
        if (rtEnvListGet(list, i, addrOf(kp), addrOf(kl), addrOf(vp), addrOf(vl))) {
            const k = fromUtf8Lossy(slice[u8].fromRawParts(kp, kl));
            const v = fromUtf8Lossy(slice[u8].fromRawParts(vp, vl));
            _ = out.insert(move(k), move(v));
        }
    }
    rtEnvListDestroy(list);
    return out;
}

// ============================================================================
// Working directory, executable, temp dir, home dir
// ============================================================================

public func currentDir() -> Result[PathBuf, IoError] {
    var r = queryPalString(lambda(buf: *u8, cap: usize, outLen: *usize, outErr: *i32) -> i32 {
        return rtEnvCurrentDir(buf, cap, outLen, outErr);
    }, 512);
    if (r.isErr()) {
        return Result[PathBuf, IoError].err(r.takeError());
    }
    return Result[PathBuf, IoError].ok(PathBuf(r.take()));
}

public func setCurrentDir(path: &const string) -> Result[tuple[], IoError] {
    const pb = path.bytes();
    var err: i32 = 0;
    return checkOsUnit(rtEnvSetCurrentDir(pb.asPtr(), pb.len(), addrOf(err)), err);
}

public func setCurrentDir(path: &const PathBuf) -> Result[tuple[], IoError] {
    return setCurrentDir(path.asString());
}

public func setCurrentDir(path: &const Path) -> Result[tuple[], IoError] {
    return setCurrentDir(path.asString());
}

public func currentExe() -> Result[PathBuf, IoError] {
    var r = queryPalString(lambda(buf: *u8, cap: usize, outLen: *usize, outErr: *i32) -> i32 {
        return rtEnvCurrentExe(buf, cap, outLen, outErr);
    }, 512);
    if (r.isErr()) {
        return Result[PathBuf, IoError].err(r.takeError());
    }
    return Result[PathBuf, IoError].ok(PathBuf(r.take()));
}

public func tempDir() -> Result[PathBuf, IoError] {
    var r = queryPalString(lambda(buf: *u8, cap: usize, outLen: *usize, outErr: *i32) -> i32 {
        return rtEnvTempDir(buf, cap, outLen, outErr);
    }, 512);
    if (r.isErr()) {
        return Result[PathBuf, IoError].err(r.takeError());
    }
    return Result[PathBuf, IoError].ok(PathBuf(r.take()));
}

public func homeDir() -> optional[PathBuf] {
    #if (target.os == TargetOS.Windows)
    var up = getVar("USERPROFILE");
    if (up.hasValue() && !up.value().isEmpty()) {
        return optional[PathBuf](PathBuf(up.take()));
    }
    var drive = getVar("HOMEDRIVE");
    var path = getVar("HOMEPATH");
    if (drive.hasValue() && path.hasValue() && !drive.value().isEmpty() && !path.value().isEmpty()) {
        return optional[PathBuf](PathBuf(drive.take() + path.take()));
    }
    #endif
    var home = getVar("HOME");
    if (home.hasValue() && !home.value().isEmpty()) {
        return optional[PathBuf](PathBuf(home.take()));
    }
    return optional[PathBuf]();
}

// ============================================================================
// PATH list splitting and joining (Windows ';' / POSIX ':')
// ============================================================================

public func pathSeparator() -> char { return platformPathSeparator(); }

public func splitPaths(val: &const string) -> List[PathBuf] {
    var out = List[PathBuf]();
    const bytes = val.bytes();
    const n = bytes.len();
    if (n == 0) {
        return out;
    }
    const sep: u8 = cast[u8](platformPathSeparator());
    const win = platformIsWindowsHost();
    var i: usize = 0;
    var start: usize = 0;
    var inQuotes = false;
    while (i < n) {
        const b = bytes.getUnchecked(i);
        if (win && b == 34) { // '"'
            inQuotes = !inQuotes;
        } elif (b == sep && !inQuotes) {
            if (i > start) {
                var seg = fromUtf8Unchecked(bytes[start..i]);
                if (win && seg.len() >= 2 && bytes.getUnchecked(start) == 34 && bytes.getUnchecked(i - 1) == 34) {
                    seg = fromUtf8Unchecked(bytes[(start + 1)..(i - 1)]);
                }
                if (!seg.isEmpty()) {
                    out.push(PathBuf(move(seg)));
                }
            }
            start = i + 1;
        }
        i += 1;
    }
    if (n > start) {
        var seg = fromUtf8Unchecked(bytes[start..n]);
        if (win && seg.len() >= 2 && bytes.getUnchecked(start) == 34 && bytes.getUnchecked(n - 1) == 34) {
            seg = fromUtf8Unchecked(bytes[(start + 1)..(n - 1)]);
        }
        if (!seg.isEmpty()) {
            out.push(PathBuf(move(seg)));
        }
    }
    return out;
}

public func joinPaths(paths: slice[PathBuf]) -> string {
    const n = paths.len();
    if (n == 0) {
        return "";
    }
    const sep = platformPathSeparator();
    const sepByte = cast[u8](sep);
    const win = platformIsWindowsHost();
    var sb = StringBuilder.withCapacity(n * 32);
    for (var i: usize = 0; i < n; i += 1) {
        if (i > 0) {
            sb.pushByte(sepByte);
        }
        const s = paths.getUnchecked(i).asString();
        if (win && s.findChar(';').hasValue()) {
            sb.pushByte(34);
            sb.writeStr(s);
            sb.pushByte(34);
        } else {
            sb.writeStr(s);
        }
    }
    return sb.toString();
}

// ============================================================================
// Host OS, architecture, and CPU queries (delegated to std.platform)
// ============================================================================

public using Platform = HostPlatform;
public using Arch = PlatformArch;

public func osPlatform() -> Platform { return platformOsPlatform(); }
public func isWindowsHost() -> bool { return platformIsWindowsHost(); }
public func isLittleEndian() -> bool { return platformIsLittleEndian(); }
public func pointerBits() -> usize { return platformPointerBits(); }
public func lineEnding() -> string { return platformLineEnding(); }
public func osName() -> string { return platformOsName(); }
public func osFamily() -> string { return platformOsFamily(); }
public func arch() -> Arch { return platformArch(); }
public func archName() -> string { return platformArchName(); }
public func exeSuffix() -> string { return platformExeSuffix(); }
public func dllPrefix() -> string { return platformDllPrefix(); }
public func dllSuffix() -> string { return platformDllSuffix(); }
public func cpuCount() -> usize { return platformCpuCount(); }
