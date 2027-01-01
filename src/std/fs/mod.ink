// std.fs — Cross-platform filesystem operations, RAII File, Metadata, OpenOptions, and directory traversal.

from std.core import Result, fromUtf8, fromUtf8Lossy, zeroed;
from std.platform import isWindowsHost;
from std.collections import List;
from std.io import Closer, IoError, IoErrorKind, Reader, SeekFrom, SeekOrigin, Seeker, Writer, checkOsSize, checkOsUnit, queryPalString, writeAll;
from std.path import PathBuf;
from std.time import SystemTime;

private comptime const OpenFlagRead: u32 = 1;
private comptime const OpenFlagWrite: u32 = 2;
private comptime const OpenFlagAppend: u32 = 4;
private comptime const OpenFlagCreate: u32 = 8;
private comptime const OpenFlagCreateNew: u32 = 16;
private comptime const OpenFlagTruncate: u32 = 32;

#[repr("C")]
private struct RawFsMetadata {
    public var size: u64;
    public var fileType: u32;
    public var readonly: u32;
    public var modifiedSecs: i64;
    public var modifiedNanos: u32;
    public var pad0: u32;
    public var createdSecs: i64;
    public var createdNanos: u32;
    public var pad1: u32;
    public var accessedSecs: i64;
    public var accessedNanos: u32;
    public var pad2: u32;
}

comptime {
    if (typeInfo(RawFsMetadata).size.value() != 64) {
        compileError("RawFsMetadata ABI layout mismatch: expected 64 bytes matching pal_fs.c InkFsMetadata");
    }
}

#[abi("C"), linkImport("__ink_fs_open")]
private func rtFsOpen(pathPtr: *const u8, pathLen: usize, flags: u32, mode: u32, outErr: *i32) -> i64;

#[abi("C"), linkImport("__ink_fs_close")]
private func rtFsClose(handle: i64, outErr: *i32) -> i32;

#[abi("C"), linkImport("__ink_fs_read")]
private func rtFsRead(handle: i64, buf: *u8, len: usize, outErr: *i32) -> isize;

#[abi("C"), linkImport("__ink_fs_write")]
private func rtFsWrite(handle: i64, buf: *const u8, len: usize, outErr: *i32) -> isize;

#[abi("C"), linkImport("__ink_fs_seek")]
private func rtFsSeek(handle: i64, offset: i64, whence: u32, outErr: *i32) -> i64;

#[abi("C"), linkImport("__ink_fs_sync")]
private func rtFsSync(handle: i64, dataOnly: u8, outErr: *i32) -> i32;

#[abi("C"), linkImport("__ink_fs_set_len")]
private func rtFsSetLen(handle: i64, size: u64, outErr: *i32) -> i32;

#[abi("C"), linkImport("__ink_fs_stat")]
private func rtFsStat(pathPtr: *const u8, pathLen: usize, followLinks: u8, outMeta: *u8, outErr: *i32) -> i32;

#[abi("C"), linkImport("__ink_fs_fstat")]
private func rtFsFstat(handle: i64, outMeta: *u8, outErr: *i32) -> i32;

#[abi("C"), linkImport("__ink_fs_mkdir")]
private func rtFsMkdir(pathPtr: *const u8, pathLen: usize, outErr: *i32) -> i32;

#[abi("C"), linkImport("__ink_fs_remove_file")]
private func rtFsRemoveFile(pathPtr: *const u8, pathLen: usize, outErr: *i32) -> i32;

#[abi("C"), linkImport("__ink_fs_remove_dir")]
private func rtFsRemoveDir(pathPtr: *const u8, pathLen: usize, outErr: *i32) -> i32;

#[abi("C"), linkImport("__ink_fs_rename")]
private func rtFsRename(oldPtr: *const u8, oldLen: usize, newPtr: *const u8, newLen: usize, outErr: *i32) -> i32;

#[abi("C"), linkImport("__ink_fs_copy")]
private func rtFsCopy(srcPtr: *const u8, srcLen: usize, dstPtr: *const u8, dstLen: usize, outErr: *i32) -> i32;

#[abi("C"), linkImport("__ink_fs_symlink")]
private func rtFsSymlink(targetPtr: *const u8, targetLen: usize, linkPtr: *const u8, linkLen: usize, isDir: u8, outErr: *i32) -> i32;

#[abi("C"), linkImport("__ink_fs_hard_link")]
private func rtFsHardLink(srcPtr: *const u8, srcLen: usize, dstPtr: *const u8, dstLen: usize, outErr: *i32) -> i32;

#[abi("C"), linkImport("__ink_fs_read_link")]
private func rtFsReadLink(pathPtr: *const u8, pathLen: usize, outBuf: *u8, outCap: usize, outLen: *usize, outErr: *i32) -> i32;

#[abi("C"), linkImport("__ink_fs_canonicalize")]
private func rtFsCanonicalize(pathPtr: *const u8, pathLen: usize, outBuf: *u8, outCap: usize, outLen: *usize, outErr: *i32) -> i32;

#[abi("C"), linkImport("__ink_fs_dir_open")]
private func rtFsDirOpen(pathPtr: *const u8, pathLen: usize, outErr: *i32) -> *u8;

#[abi("C"), linkImport("__ink_fs_dir_next")]
private func rtFsDirNext(iter: *u8, outBuf: *u8, cap: usize, outLen: *usize, outType: *u32, outErr: *i32) -> i32;

#[abi("C"), linkImport("__ink_fs_dir_close")]
private func rtFsDirClose(iter: *u8) -> void;

// ============================================================================
// FileType & Metadata
// ============================================================================

public enum FileType {
    case Other = 0, File = 1, Directory = 2, Symlink = 3;
}

private func fileTypeFromCode(code: u32) -> FileType {
    switch (code) {
        case 1: { return FileType.File; }
        case 2: { return FileType.Directory; }
        case 3: { return FileType.Symlink; }
        default: { return FileType.Other; }
    }
}

public struct Metadata {
    public var size: u64;
    public var fileType: FileType;
    public var readonly: bool;
    public var modified: SystemTime;
    public var created: SystemTime;
    public var accessed: SystemTime;

    private static func fromRaw(raw: &const RawFsMetadata) -> Self {
        return Self(
            size = raw.size,
            fileType = fileTypeFromCode(raw.fileType),
            readonly = raw.readonly != 0,
            modified = SystemTime.fromUnixTimestamp(raw.modifiedSecs, raw.modifiedNanos),
            created = SystemTime.fromUnixTimestamp(raw.createdSecs, raw.createdNanos),
            accessed = SystemTime.fromUnixTimestamp(raw.accessedSecs, raw.accessedNanos)
        );
    }

    public func isFile(&const self) -> bool { return self.fileType == FileType.File; }
    public func isDir(&const self) -> bool { return self.fileType == FileType.Directory; }
    public func isSymlink(&const self) -> bool { return self.fileType == FileType.Symlink; }
}

// ============================================================================
// OpenOptions & File
// ============================================================================

public struct OpenOptions {
    private var flags: u32;
    private var permMode: u32;

    public func __construct__(&self) -> void {
        self.flags = 0;
        self.permMode = 0o666;
    }

    public func read(&self, enable: bool = true) -> &Self {
        if (enable) { self.flags = self.flags | OpenFlagRead; } else { self.flags = self.flags & ~OpenFlagRead; }
        return self;
    }

    public func write(&self, enable: bool = true) -> &Self {
        if (enable) { self.flags = self.flags | OpenFlagWrite; } else { self.flags = self.flags & ~OpenFlagWrite; }
        return self;
    }

    public func append(&self, enable: bool = true) -> &Self {
        if (enable) { self.flags = self.flags | OpenFlagAppend; } else { self.flags = self.flags & ~OpenFlagAppend; }
        return self;
    }

    public func create(&self, enable: bool = true) -> &Self {
        if (enable) { self.flags = self.flags | OpenFlagCreate; } else { self.flags = self.flags & ~OpenFlagCreate; }
        return self;
    }

    public func createNew(&self, enable: bool = true) -> &Self {
        if (enable) { self.flags = self.flags | OpenFlagCreateNew; } else { self.flags = self.flags & ~OpenFlagCreateNew; }
        return self;
    }

    public func truncate(&self, enable: bool = true) -> &Self {
        if (enable) { self.flags = self.flags | OpenFlagTruncate; } else { self.flags = self.flags & ~OpenFlagTruncate; }
        return self;
    }

    public func mode(&self, unixMode: u32) -> &Self {
        self.permMode = unixMode;
        return self;
    }

    public func open(&const self, path: &const string) -> Result[File, IoError] {
        const pb = path.bytes();
        var err: i32 = 0;
        const h = rtFsOpen(pb.asPtr(), pb.len(), self.flags, self.permMode, addrOf(err));
        if (h < 0) {
            return Result[File, IoError].err(IoError.fromOsError(err));
        }
        return Result[File, IoError].ok(File.fromRawHandle(h));
    }
}

private func closedFileError() -> IoError {
    return IoError(IoErrorKind.InvalidInput, "file is closed");
}

#[noncopyable]
public struct File : Reader, Writer, Seeker, Closer {
    private var handle: i64;

    private func __construct__(&self, handle: i64) -> void {
        self.handle = handle;
    }

    public static func fromRawHandle(handle: i64) -> Self {
        return Self(handle);
    }

    public static func open(path: &const string) -> Result[File, IoError] {
        var opts = OpenOptions();
        _ = opts.read(true);
        return opts.open(path);
    }

    public static func create(path: &const string) -> Result[File, IoError] {
        var opts = OpenOptions();
        _ = opts.write(true).create(true).truncate(true);
        return opts.open(path);
    }

    public static func createNew(path: &const string) -> Result[File, IoError] {
        var opts = OpenOptions();
        _ = opts.read(true).write(true).createNew(true);
        return opts.open(path);
    }

    public func isOpen(&const self) -> bool { return self.handle >= 0; }
    public func rawHandle(&const self) -> i64 { return self.handle; }

    public func intoRawHandle(self) -> i64 {
        var owned = move(self);
        const h = owned.handle;
        owned.handle = -1;
        return h;
    }

    public func read(&self, buf: mut_slice[u8]) -> Result[usize, IoError] {
        if (self.handle < 0) { return Result[usize, IoError].err(closedFileError()); }
        if (buf.len() == 0) { return Result[usize, IoError].ok(0); }
        var err: i32 = 0;
        return checkOsSize(rtFsRead(self.handle, buf.asMutPtr(), buf.len(), addrOf(err)), err);
    }

    public func write(&self, buf: slice[u8]) -> Result[usize, IoError] {
        if (self.handle < 0) { return Result[usize, IoError].err(closedFileError()); }
        if (buf.len() == 0) { return Result[usize, IoError].ok(0); }
        var err: i32 = 0;
        return checkOsSize(rtFsWrite(self.handle, buf.asPtr(), buf.len(), addrOf(err)), err);
    }

    public func seek(&self, pos: SeekFrom) -> Result[u64, IoError] {
        if (self.handle < 0) { return Result[u64, IoError].err(closedFileError()); }
        if (pos.origin == SeekOrigin.Start && pos.startPos > cast[u64](i64.MAX)) {
            return Result[u64, IoError].err(IoError(IoErrorKind.InvalidInput, "seek position exceeds i64.MAX"));
        }
        var err: i32 = 0;
        const next = rtFsSeek(self.handle, pos.offset, cast[u32](pos.origin), addrOf(err));
        if (next < 0) {
            return Result[u64, IoError].err(IoError.fromOsError(err));
        }
        return Result[u64, IoError].ok(cast[u64](next));
    }

    public func flush(&self) -> Result[tuple[], IoError] {
        if (self.handle < 0) { return Result[tuple[], IoError].err(closedFileError()); }
        return Result[tuple[], IoError].ok(());
    }

    public func syncAll(&self) -> Result[tuple[], IoError] {
        if (self.handle < 0) { return Result[tuple[], IoError].err(closedFileError()); }
        var err: i32 = 0;
        return checkOsUnit(rtFsSync(self.handle, 0, addrOf(err)), err);
    }

    public func syncData(&self) -> Result[tuple[], IoError] {
        if (self.handle < 0) { return Result[tuple[], IoError].err(closedFileError()); }
        var err: i32 = 0;
        return checkOsUnit(rtFsSync(self.handle, 1, addrOf(err)), err);
    }

    public func setLen(&self, size: u64) -> Result[tuple[], IoError] {
        if (self.handle < 0) { return Result[tuple[], IoError].err(closedFileError()); }
        var err: i32 = 0;
        return checkOsUnit(rtFsSetLen(self.handle, size, addrOf(err)), err);
    }

    public func metadata(&const self) -> Result[Metadata, IoError] {
        if (self.handle < 0) { return Result[Metadata, IoError].err(closedFileError()); }
        var raw = zeroed[RawFsMetadata]();
        var err: i32 = 0;
        if (rtFsFstat(self.handle, ptrCast[*u8](addrOf(raw)), addrOf(err)) != 0) {
            return Result[Metadata, IoError].err(IoError.fromOsError(err));
        }
        return Result[Metadata, IoError].ok(Metadata.fromRaw(raw));
    }

    public func close(&self) -> Result[tuple[], IoError] {
        if (self.handle < 0) {
            return Result[tuple[], IoError].ok(());
        }
        const h = self.handle;
        self.handle = -1;
        var err: i32 = 0;
        return checkOsUnit(rtFsClose(h, addrOf(err)), err);
    }

    public func __move_assign__(&self, other: &Self) -> void {
        if (addrOf(self) == addrOf(other)) {
            return;
        }
        _ = self.close();
        self.handle = other.handle;
        other.handle = -1;
    }

    public func __deinit__(&self) -> void {
        if (self.handle >= 0) {
            var err: i32 = 0;
            _ = rtFsClose(self.handle, addrOf(err));
            self.handle = -1;
        }
    }
}

// ============================================================================
// Directory traversal: DirEntry & ReadDir
// ============================================================================

public struct DirEntry {
    public var fileName: string;
    public var path: PathBuf;
    public var fileType: FileType;

    public func isFile(&const self) -> bool { return self.fileType == FileType.File; }
    public func isDir(&const self) -> bool { return self.fileType == FileType.Directory; }
    public func isSymlink(&const self) -> bool { return self.fileType == FileType.Symlink; }
}

#[noncopyable]
public struct ReadDir {
    private var iter: *u8;
    private var baseDir: PathBuf;
    private var buf: mut_slice[u8];

    private func __construct__(&self, iter: *u8, baseDir: PathBuf) -> void {
        self.iter = iter;
        self.baseDir = move(baseDir);
        self.buf = allocBuffer[u8](512);
    }

    public func next(&self) -> optional[Result[DirEntry, IoError]] {
        if (self.iter == nullptr) {
            return optional[Result[DirEntry, IoError]]();
        }
        if (self.buf.len() == 0) {
            self.buf = allocBuffer[u8](512);
        }
        while (true) {
            var outLen: usize = 0;
            var ft: u32 = 0;
            var err: i32 = 0;
            const cap = self.buf.len();
            const status = rtFsDirNext(self.iter, self.buf.asMutPtr(), cap, addrOf(outLen), addrOf(ft), addrOf(err));
            if (status == -2 && outLen > cap) {
                freeBuffer[u8](self.buf);
                self.buf = allocBuffer[u8](outLen.saturatingAdd(16));
                continue;
            }
            if (status == 0) {
                rtFsDirClose(self.iter);
                self.iter = nullptr;
                return optional[Result[DirEntry, IoError]]();
            }
            if (status < 0) {
                return optional[Result[DirEntry, IoError]](Result[DirEntry, IoError].err(IoError.fromOsError(err)));
            }
            const view: slice[u8] = self.buf;
            const name = fromUtf8Lossy(view[0..outLen]);
            const fullPath = self.baseDir.join(name);
            return optional[Result[DirEntry, IoError]](Result[DirEntry, IoError].ok(DirEntry(fileName = move(name), path = move(fullPath), fileType = fileTypeFromCode(ft))));
        }
    }

    public func __move_assign__(&self, other: &Self) -> void {
        if (addrOf(self) == addrOf(other)) {
            return;
        }
        if (self.iter != nullptr) {
            rtFsDirClose(self.iter);
        }
        if (self.buf.len() > 0) {
            freeBuffer[u8](self.buf);
        }
        self.iter = other.iter;
        self.buf = other.buf;
        swap(self.baseDir, other.baseDir);
        other.iter = nullptr;
        other.buf = mut_slice[u8].fromRawParts(nullptr, 0);
    }

    public func __deinit__(&self) -> void {
        if (self.iter != nullptr) {
            rtFsDirClose(self.iter);
            self.iter = nullptr;
        }
        if (self.buf.len() > 0) {
            freeBuffer[u8](self.buf);
            self.buf = mut_slice[u8].fromRawParts(nullptr, 0);
        }
    }
}

// ============================================================================
// High-level filesystem functions
// ============================================================================

public func readFile(path: &const string) -> Result[List[u8], IoError] {
    var fRes = File.open(path);
    if (fRes.isErr()) {
        return Result[List[u8], IoError].err(fRes.takeError());
    }
    var file = fRes.take();
    var initCap: usize = 0;
    const meta = file.metadata();
    if (meta.isOk() && meta.value().isFile() && meta.value().size > 0 && meta.value().size <= cast[u64](isize.MAX)) {
        initCap = cast[usize](meta.value().size);
    }
    var out = if (initCap > 0) List[u8].withCapacity(initCap) else List[u8]();
    var chunk: array[u8, 16384] = [0; 16384];
    const chunkMut: mut_slice[u8] = chunk;
    const chunkView: slice[u8] = chunk;
    while (true) {
        var r = file.read(chunkMut);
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

public func readToString(path: &const string) -> Result[string, IoError] {
    var raw = readFile(path);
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

public func writeFile(path: &const string, data: slice[u8]) -> Result[tuple[], IoError] {
    var fRes = File.create(path);
    if (fRes.isErr()) {
        return Result[tuple[], IoError].err(fRes.takeError());
    }
    var file = fRes.take();
    return writeAll(file, data);
}

public func writeString(path: &const string, text: &const string) -> Result[tuple[], IoError] {
    return writeFile(path, text.bytes());
}

public func appendFile(path: &const string, data: slice[u8]) -> Result[tuple[], IoError] {
    var opts = OpenOptions();
    _ = opts.write(true).create(true).append(true);
    var fRes = opts.open(path);
    if (fRes.isErr()) {
        return Result[tuple[], IoError].err(fRes.takeError());
    }
    var file = fRes.take();
    return writeAll(file, data);
}

private func statPath(path: &const string, followLinks: u8) -> Result[Metadata, IoError] {
    const pb = path.bytes();
    var raw = zeroed[RawFsMetadata]();
    var err: i32 = 0;
    if (rtFsStat(pb.asPtr(), pb.len(), followLinks, ptrCast[*u8](addrOf(raw)), addrOf(err)) != 0) {
        return Result[Metadata, IoError].err(IoError.fromOsError(err));
    }
    return Result[Metadata, IoError].ok(Metadata.fromRaw(raw));
}

public func metadata(path: &const string) -> Result[Metadata, IoError] { return statPath(path, 1); }
public func symlinkMetadata(path: &const string) -> Result[Metadata, IoError] { return statPath(path, 0); }
public func exists(path: &const string) -> bool { return metadata(path).isOk(); }

public func isFile(path: &const string) -> bool {
    const m = metadata(path);
    return m.isOk() && m.value().isFile();
}

public func isDir(path: &const string) -> bool {
    const m = metadata(path);
    return m.isOk() && m.value().isDir();
}

public func createDir(path: &const string) -> Result[tuple[], IoError] {
    const pb = path.bytes();
    var err: i32 = 0;
    return checkOsUnit(rtFsMkdir(pb.asPtr(), pb.len(), addrOf(err)), err);
}

public func createDirAll(path: &const string) -> Result[tuple[], IoError] {
    if (path.isEmpty()) {
        return Result[tuple[], IoError].err(IoError(IoErrorKind.InvalidInput, "failed to create directory with empty path"));
    }
    if (isDir(path)) {
        return Result[tuple[], IoError].ok(());
    }
    var firstTry = createDir(path);
    if (firstTry.isOk()) {
        return firstTry;
    }
    if (firstTry.error().kind == IoErrorKind.AlreadyExists && isDir(path)) {
        return Result[tuple[], IoError].ok(());
    }
    if (firstTry.error().kind != IoErrorKind.NotFound) {
        return firstTry;
    }
    const parentOpt = PathBuf(path).parent();
    if (parentOpt.hasValue() && !parentOpt.value().isEmpty()) {
        const parentStr = parentOpt.value().toString();
        if (parentStr != path) {
            var pRes = createDirAll(parentStr);
            if (pRes.isErr()) {
                return pRes;
            }
        }
    }
    var retry = createDir(path);
    if (retry.isErr() && retry.error().kind == IoErrorKind.AlreadyExists && isDir(path)) {
        return Result[tuple[], IoError].ok(());
    }
    return retry;
}

public func removeFile(path: &const string) -> Result[tuple[], IoError] {
    const pb = path.bytes();
    var err: i32 = 0;
    return checkOsUnit(rtFsRemoveFile(pb.asPtr(), pb.len(), addrOf(err)), err);
}

public func removeDir(path: &const string) -> Result[tuple[], IoError] {
    const pb = path.bytes();
    var err: i32 = 0;
    return checkOsUnit(rtFsRemoveDir(pb.asPtr(), pb.len(), addrOf(err)), err);
}

private func removeSymlinkEntry(path: &const string) -> Result[tuple[], IoError] {
    var rf = removeFile(path);
    if (rf.isOk() || !isWindowsHost()) {
        return rf;
    }
    // Windows directory symlinks and junctions require RemoveDirectoryW rather than DeleteFileW.
    var rd = removeDir(path);
    if (rd.isOk()) {
        return rd;
    }
    return rf;
}

public func readDir(path: &const string) -> Result[ReadDir, IoError] {
    const pb = path.bytes();
    var err: i32 = 0;
    const iter = rtFsDirOpen(pb.asPtr(), pb.len(), addrOf(err));
    if (iter == nullptr) {
        return Result[ReadDir, IoError].err(IoError.fromOsError(err));
    }
    return Result[ReadDir, IoError].ok(ReadDir(iter, PathBuf(path)));
}

private func stripTrailingSepsForStat(path: &const string) -> string {
    const b = path.bytes();
    const n = b.len();
    if (n == 0) {
        return path;
    }
    var rootMin: usize = 1;
    if (isWindowsHost()) {
        if (n >= 3 && ((b.getUnchecked(0) >= 65 && b.getUnchecked(0) <= 90) || (b.getUnchecked(0) >= 97 && b.getUnchecked(0) <= 122)) && b.getUnchecked(1) == 58 && (b.getUnchecked(2) == 47 || b.getUnchecked(2) == 92)) {
            rootMin = 3;
        }
    }
    var end = n;
    while (end > rootMin && (b.getUnchecked(end - 1) == 47 || (isWindowsHost() && b.getUnchecked(end - 1) == 92))) {
        end -= 1;
    }
    if (end == n) {
        return path;
    }
    var sliced = path.sliceUtf8(0, end);
    return if (sliced.isOk()) sliced.take() else fromUtf8Lossy(b[0..end]);
}

public func removeDirAll(path: &const string) -> Result[tuple[], IoError] {
    // Strip trailing separators first so "link_to_dir/" inspects the symlink itself instead of following it.
    const target = stripTrailingSepsForStat(path);
    var rootMeta = symlinkMetadata(target);
    if (rootMeta.isErr()) {
        return Result[tuple[], IoError].err(rootMeta.takeError());
    }
    if (rootMeta.value().isSymlink()) {
        return removeSymlinkEntry(target);
    }
    var iterRes = readDir(target);
    if (iterRes.isErr()) {
        return Result[tuple[], IoError].err(iterRes.takeError());
    }
    var iter = iterRes.take();
    while (true) {
        var nextOpt = iter.next();
        if (!nextOpt.hasValue()) {
            break;
        }
        var entryRes = nextOpt.take();
        if (entryRes.isErr()) {
            return Result[tuple[], IoError].err(entryRes.takeError());
        }
        const entry = entryRes.take();
        const childPath = entry.path.toString();
        if (entry.isSymlink()) {
            var rl = removeSymlinkEntry(childPath);
            if (rl.isErr()) {
                return rl;
            }
        } elif (entry.isDir()) {
            var sub = removeDirAll(childPath);
            if (sub.isErr()) {
                return sub;
            }
        } else {
            var rf = removeFile(childPath);
            if (rf.isErr()) {
                return rf;
            }
        }
    }
    return removeDir(target);
}

public func rename(oldPath: &const string, newPath: &const string) -> Result[tuple[], IoError] {
    const ob = oldPath.bytes();
    const nb = newPath.bytes();
    var err: i32 = 0;
    return checkOsUnit(rtFsRename(ob.asPtr(), ob.len(), nb.asPtr(), nb.len(), addrOf(err)), err);
}

public func copyFile(srcPath: &const string, dstPath: &const string) -> Result[tuple[], IoError] {
    const sb = srcPath.bytes();
    const db = dstPath.bytes();
    var err: i32 = 0;
    return checkOsUnit(rtFsCopy(sb.asPtr(), sb.len(), db.asPtr(), db.len(), addrOf(err)), err);
}

public func symlink(target: &const string, linkPath: &const string, isDirLink: bool = false) -> Result[tuple[], IoError] {
    const tb = target.bytes();
    const lb = linkPath.bytes();
    var err: i32 = 0;
    return checkOsUnit(rtFsSymlink(tb.asPtr(), tb.len(), lb.asPtr(), lb.len(), if (isDirLink) cast[u8](1) else cast[u8](0), addrOf(err)), err);
}

public func hardLink(srcPath: &const string, dstPath: &const string) -> Result[tuple[], IoError] {
    const sb = srcPath.bytes();
    const db = dstPath.bytes();
    var err: i32 = 0;
    return checkOsUnit(rtFsHardLink(sb.asPtr(), sb.len(), db.asPtr(), db.len(), addrOf(err)), err);
}

public func readLink(path: &const string) -> Result[PathBuf, IoError] {
    const pb = path.bytes();
    var r = queryPalString(lambda[pb](buf: *u8, cap: usize, outLen: *usize, outErr: *i32) -> i32 {
        return rtFsReadLink(pb.asPtr(), pb.len(), buf, cap, outLen, outErr);
    }, 512);
    if (r.isErr()) {
        return Result[PathBuf, IoError].err(r.takeError());
    }
    return Result[PathBuf, IoError].ok(PathBuf(r.take()));
}

public func canonicalize(path: &const string) -> Result[PathBuf, IoError] {
    const pb = path.bytes();
    var r = queryPalString(lambda[pb](buf: *u8, cap: usize, outLen: *usize, outErr: *i32) -> i32 {
        return rtFsCanonicalize(pb.asPtr(), pb.len(), buf, cap, outLen, outErr);
    }, 512);
    if (r.isErr()) {
        return Result[PathBuf, IoError].err(r.takeError());
    }
    return Result[PathBuf, IoError].ok(PathBuf(r.take()));
}
