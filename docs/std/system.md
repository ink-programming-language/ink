# 算法、时间、路径、文件系统、平台、环境、进程与 FFI

本页列出 `std.algo`、`std.time`、`std.path`、`std.fs`、`std.platform`、`std.env`、`std.process` 与 `std.ffi` 的公开接口。流协议与 `IoError` 见[统一输入输出](io_and_fmt.md#统一输入输出stdio)。

## 通用切片算法（std.algo）

`std.algo` 在只读切片 `slice[T]` 与可写切片 `mut_slice[T]` 上提供比较、二分查找、划分、选择与排序算法。

```ink
template[T: type] where (hasEq(T))
public func equal(a: slice[T], b: slice[T]) -> bool { /* ... */ }

template[T: type] where (hasLt(T))
public func lexicographicalCompare(a: slice[T], b: slice[T]) -> Ordering { /* ... */ }

template[T: type] where (hasLt(T))
public func isSorted(s: slice[T]) -> bool { /* ... */ }
template[T: type] where (!typeInfo(T).isComptimeOnly)
public func isSortedBy(s: slice[T], cmp: func(&const T, &const T) -> Ordering) -> bool { /* ... */ }

template[T: type] where (hasLt(T))
public func minElement(s: slice[T]) -> optional[usize] { /* ... */ }
template[T: type] where (hasLt(T))
public func maxElement(s: slice[T]) -> optional[usize] { /* ... */ }

template[T: type] where (hasLt(T))
public func lowerBound(s: slice[T], value: &const T) -> usize { /* ... */ }
template[T: type] where (hasLt(T))
public func upperBound(s: slice[T], value: &const T) -> usize { /* ... */ }
template[T: type] where (hasLt(T))
public func equalRange(s: slice[T], value: &const T) -> tuple[usize, usize] { /* ... */ }
template[T: type] where (hasLt(T))
public func binarySearch(s: slice[T], value: &const T) -> Result[usize, usize] { /* ... */ }

template[T: type] where (isMovable(T))
public func reverse(s: mut_slice[T]) -> void { /* ... */ }
template[T: type] where (isMovable(T))
public func rotateLeft(s: mut_slice[T], mid: usize) -> void { /* ... */ }
template[T: type] where (isMovable(T))
public func rotateRight(s: mut_slice[T], k: usize) -> void { /* ... */ }
template[T: type] where (isMovable(T) && !typeInfo(T).isComptimeOnly)
public func partition(s: mut_slice[T], pred: func(&const T) -> bool) -> usize { /* ... */ }
template[T: type] where (!typeInfo(T).isComptimeOnly)
public func partitionPoint(s: slice[T], pred: func(&const T) -> bool) -> usize { /* ... */ }
template[T: type] where (isMovable(T) && hasEq(T))
public func unique(s: mut_slice[T]) -> usize { /* ... */ }
template[T: type] where (isMovable(T) && hasLt(T))
public func nthElement(s: mut_slice[T], nth: usize) -> void { /* ... */ }

template[T: type] where (isMovable(T) && hasLt(T))
public func sort(s: mut_slice[T]) -> void { /* ... */ }
template[T: type] where (isMovable(T) && !typeInfo(T).isComptimeOnly)
public func sortBy(s: mut_slice[T], cmp: func(&const T, &const T) -> Ordering) -> void { /* ... */ }
template[T: type, K: type] where (isMovable(T) && isMovable(K) && hasLt(K) && !typeInfo(T).isComptimeOnly && !typeInfo(K).isComptimeOnly)
public func sortByKey(s: mut_slice[T], keyFn: func(&const T) -> K) -> void { /* ... */ }
template[T: type] where (isMovable(T) && hasLt(T))
public func stableSort(s: mut_slice[T]) -> void { /* ... */ }
template[T: type] where (isMovable(T) && !typeInfo(T).isComptimeOnly)
public func stableSortBy(s: mut_slice[T], cmp: func(&const T, &const T) -> Ordering) -> void { /* ... */ }
template[T: type, K: type] where (isMovable(T) && isMovable(K) && hasLt(K) && !typeInfo(T).isComptimeOnly && !typeInfo(K).isComptimeOnly)
public func stableSortByKey(s: mut_slice[T], keyFn: func(&const T) -> K) -> void { /* ... */ }
```

`binarySearch` 命中时返回 `Result.ok(index)`，未命中时返回 `Result.err(insertionIndex)`（应插入位置）。`nthElement` 采用三路划分以在大量重复元素输入下保持线性期望时间。`sort` 与 `sortBy` 采用内省排序（快速排序 + 堆排序回退 + 插入排序），最坏时间复杂度为 $O(n \log n)$；`stableSort` 与 `stableSortBy` 采用归并排序，保持等价元素的相对顺序。

## 时间与日历（std.time）

`std.time` 提供非负时间间隔 `Duration`、单调时钟 `Instant`、系统挂钟 `SystemTime` 与 UTC 日历时间 `DateTime`。当前线程阻塞休眠归属 [`std.concurrency.Thread.sleep`](memory.md#高级并发原语与线程)，协程异步休眠归属 [`std.task.sleep`](task.md#让出与定时等待)。

```ink
public struct Duration : Display, Debug, Hashable {
    public static comptime const ZERO: Duration;
    public func __construct__(&self, secs: u64 = 0, nanos: u32 = 0) -> void { /* ... */ }
    public static func fromSecs(secs: u64) -> Self { /* ... */ }
    public static func fromMillis(millis: u64) -> Self { /* ... */ }
    public static func fromMicros(micros: u64) -> Self { /* ... */ }
    public static func fromNanos(nanos: u64) -> Self { /* ... */ }
    public static func fromMins(mins: u64) -> Self { /* ... */ }
    public static func fromHours(hours: u64) -> Self { /* ... */ }
    public static func fromDays(days: u64) -> Self { /* ... */ }
    public static func fromSecsF64(secs: f64) -> Self { /* ... */ }
    public static func tryFromSecsF64(secs: f64) -> optional[Duration] { /* ... */ }
    public func isZero(&const self) -> bool { /* ... */ }
    public func asSecs(&const self) -> u64 { /* ... */ }
    public func subsecMillis(&const self) -> u32 { /* ... */ }
    public func subsecMicros(&const self) -> u32 { /* ... */ }
    public func subsecNanos(&const self) -> u32 { /* ... */ }
    public func asMillis(&const self) -> u64 { /* ... */ }
    public func asMicros(&const self) -> u64 { /* ... */ }
    public func asNanos(&const self) -> u64 { /* ... */ }
    public func asSecsF64(&const self) -> f64 { /* ... */ }
    public func checkedAdd(&const self, rhs: Duration) -> optional[Duration] { /* ... */ }
    public func checkedSub(&const self, rhs: Duration) -> optional[Duration] { /* ... */ }
    public func checkedMul(&const self, factor: u32) -> optional[Duration] { /* ... */ }
    public func saturatingAdd(&const self, rhs: Duration) -> Duration { /* ... */ }
    public func saturatingSub(&const self, rhs: Duration) -> Duration { /* ... */ }
    public func mul(&const self, factor: u32) -> Duration { /* ... */ }
    public func div(&const self, divisor: u32) -> Duration { /* ... */ }
    public func mulF64(&const self, factor: f64) -> Duration { /* ... */ }
    public func divF64(&const self, divisor: f64) -> Duration { /* ... */ }
}

public struct Instant : Display, Debug, Hashable {
    public static func now() -> Self { /* ... */ }
    public func asRawNanos(&const self) -> u64 { /* ... */ }
    public func checkedDurationSince(&const self, earlier: Instant) -> optional[Duration] { /* ... */ }
    public func durationSince(&const self, earlier: Instant) -> Duration { /* ... */ }
    public func elapsed(&const self) -> Duration { /* ... */ }
    public func addDuration(&const self, d: Duration) -> Instant { /* ... */ }
    public func subDuration(&const self, d: Duration) -> Instant { /* ... */ }
}

public struct SystemTime : Display, Debug, Hashable {
    public static func now() -> Self { /* ... */ }
    public static func fromUnixTimestamp(secs: i64, nanos: u32 = 0) -> Self { /* ... */ }
    public func unixSeconds(&const self) -> i64 { /* ... */ }
    public func subsecNanos(&const self) -> u32 { /* ... */ }
    public func durationSince(&const self, earlier: SystemTime) -> optional[Duration] { /* ... */ }
    public func toUtcDateTime(&const self) -> DateTime { /* ... */ }
}

public enum Weekday {
    case Sunday = 0, Monday = 1, Tuesday = 2, Wednesday = 3, Thursday = 4, Friday = 5, Saturday = 6;
}

public struct ParseTimeError : Error, Display, Debug {
    public var msg: string;
}

public struct DateTime : Display, Debug, Hashable {
    public var year: i32;
    public var month: u32;
    public var day: u32;
    public var hour: u32;
    public var minute: u32;
    public var second: u32;
    public var nanosecond: u32;

    public static func tryNew(year: i32, month: u32, day: u32, hour: u32 = 0, minute: u32 = 0, second: u32 = 0, nanosecond: u32 = 0) -> Result[DateTime, ParseTimeError] { /* ... */ }
    public static func fromUnixTimestamp(secs: i64, nanos: u32 = 0) -> Self { /* ... */ }
    public static func parseRfc3339(text: &const string) -> Result[DateTime, ParseTimeError] { /* ... */ }
    public func isValid(&const self) -> bool { /* ... */ }
    public func weekday(&const self) -> Weekday { /* ... */ }
    public func dayOfYear(&const self) -> u32 { /* ... */ }
    public func addDuration(&const self, d: Duration) -> DateTime { /* ... */ }
    public func subDuration(&const self, d: Duration) -> DateTime { /* ... */ }
    public func toUnixSeconds(&const self) -> i64 { /* ... */ }
    public func toRfc3339(&const self) -> string { /* ... */ }
}
```

## 跨平台路径（std.path）

`std.path` 提供跨 Windows（盘符、UNC、`\\?\` 原样路径与反斜杠）与 POSIX 路径处理的 `PathBuf`、轻量视图 `Path`、类型化路径分量 `PathComponent`、顶层路径便捷函数与分隔符辅助函数（`isWindowsHost` 重导出自 [`std.platform`](#宿主机平台查询stdplatform)）。

```ink
public func isWindowsHost() -> bool { /* ... */ }
public func mainSeparator() -> char { /* ... */ }
public func mainSeparatorStr() -> string { /* ... */ }
public func isSeparatorByte(b: u8) -> bool { /* ... */ }

public enum PathComponentKind {
    case Prefix = 0, RootDir = 1, CurDir = 2, ParentDir = 3, Normal = 4;
}

public struct PathComponent {
    public var kind: PathComponentKind;
    public var text: string;
}

public struct PathBuf : Display, Debug, Hashable {
    public func __construct__(&self, path: string = "") -> void { /* ... */ }
    public static func fromString(path: &const string) -> Self { /* ... */ }
    public func asPath(&const self) -> Path { /* ... */ }
    public func asString(&const self) -> &const string { /* ... */ }
    public func toString(&const self) -> string { /* ... */ }
    public func isEmpty(&const self) -> bool { /* ... */ }
    public func isAbsolute(&const self) -> bool { /* ... */ }
    public func isRelative(&const self) -> bool { /* ... */ }
    public func hasRoot(&const self) -> bool { /* ... */ }
    public func push(&self, part: &const string) -> void { /* ... */ }
    public func join(&const self, part: &const string) -> PathBuf { /* ... */ }
    public func parent(&const self) -> optional[PathBuf] { /* ... */ }
    public func pop(&self) -> bool { /* ... */ }
    public func fileName(&const self) -> optional[string] { /* ... */ }
    public func extension(&const self) -> optional[string] { /* ... */ }
    public func fileStem(&const self) -> optional[string] { /* ... */ }
    public func withFileName(&const self, newName: &const string) -> PathBuf { /* ... */ }
    public func tryWithFileName(&const self, newName: &const string) -> optional[PathBuf] { /* ... */ }
    public func withExtension(&const self, ext: &const string) -> PathBuf { /* ... */ }
    public func components(&const self) -> List[string] { /* ... */ }
    public func typedComponents(&const self) -> List[PathComponent] { /* ... */ }
    public func normalize(&const self) -> PathBuf { /* ... */ }
    public func startsWith(&const self, base: &const PathBuf) -> bool { /* ... */ }
    public func stripPrefix(&const self, base: &const PathBuf) -> optional[PathBuf] { /* ... */ }
    public func endsWith(&const self, suffix: &const PathBuf) -> bool { /* ... */ }
    public func relativeTo(&const self, base: &const PathBuf) -> optional[PathBuf] { /* ... */ }
}

// 轻量路径包装视图，提供与 PathBuf 对等的只读路径查询、规范化、前缀/相对路径计算与 toPathBuf()
public struct Path : Display, Debug, Hashable { /* fromString, asString, toPathBuf, isAbsolute, parent, fileName, fileStem, extension, normalize, startsWith, stripPrefix, endsWith, relativeTo, typedComponents */ }

// 顶层字符串路径便捷函数：joinPath, parentPath, fileNameOf, fileStemOf, extensionOf, normalizePath, isAbsolutePath, isRelativePath
```

## 文件系统（std.fs）

`std.fs` 提供 RAII 文件句柄 `File`、`OpenOptions`、`Metadata`、惰性目录迭代器 `ReadDir` 以及常用文件与目录便捷操作（同时提供 `&const string`、`&const PathBuf` 与 `&const Path` 重载）。`removeDirAll` 在底层采用防符号链接跟随的目录递归删除以防范 TOCTOU 竞态。`File.fromRawHandle` 的调用方须保证传入有效且独占所有权的 OS 文件描述符/句柄。

```ink
public enum FileType {
    case Other = 0, File = 1, Directory = 2, Symlink = 3;
}

public struct Metadata : Debug {
    public var size: u64;
    public var fileType: FileType;
    public var readonly: bool;
    public var modified: SystemTime;
    public var created: SystemTime;
    public var accessed: SystemTime;
    public func isFile(&const self) -> bool { /* ... */ }
    public func isDir(&const self) -> bool { /* ... */ }
    public func isSymlink(&const self) -> bool { /* ... */ }
    public func createdOpt(&const self) -> optional[SystemTime] { /* ... */ }
}

public struct OpenOptions {
    public func read(&self, enable: bool = true) -> &Self { /* ... */ }
    public func write(&self, enable: bool = true) -> &Self { /* ... */ }
    public func append(&self, enable: bool = true) -> &Self { /* ... */ }
    public func create(&self, enable: bool = true) -> &Self { /* ... */ }
    public func createNew(&self, enable: bool = true) -> &Self { /* ... */ }
    public func truncate(&self, enable: bool = true) -> &Self { /* ... */ }
    public func mode(&self, unixMode: u32) -> &Self { /* ... */ }
    public func open(&const self, path: &const string) -> Result[File, IoError] { /* ... */ }
}

#[noncopyable]
public struct File : Reader, Writer, Seeker, Closer {
    public static func open(path: &const string) -> Result[File, IoError] { /* ... */ }
    public static func create(path: &const string) -> Result[File, IoError] { /* ... */ }
    public static func createNew(path: &const string) -> Result[File, IoError] { /* ... */ }
    public static func fromRawHandle(handle: i64) -> Self { /* ... */ }
    public func isOpen(&const self) -> bool { /* ... */ }
    public func rawHandle(&const self) -> i64 { /* ... */ }
    public func intoRawHandle(self) -> i64 { /* ... */ }
    public func tryClone(&const self) -> Result[File, IoError] { /* ... */ }
    public func readAt(&const self, offset: u64, buf: mut_slice[u8]) -> Result[usize, IoError] { /* ... */ }
    public func writeAt(&const self, offset: u64, buf: slice[u8]) -> Result[usize, IoError] { /* ... */ }
    public func syncAll(&self) -> Result[tuple[], IoError] { /* ... */ }
    public func syncData(&self) -> Result[tuple[], IoError] { /* ... */ }
    public func setLen(&self, size: u64) -> Result[tuple[], IoError] { /* ... */ }
    public func metadata(&const self) -> Result[Metadata, IoError] { /* ... */ }
    public func __deinit__(&self) -> void { /* ... */ }
}

public struct DirEntry : Debug {
    public var fileName: string;
    public var path: PathBuf;
    public var fileType: FileType;
}

#[noncopyable]
public struct ReadDir {
    public func next(&self) -> optional[Result[DirEntry, IoError]] { /* ... */ }
    public func close(&self) -> void { /* ... */ }
    public func __iter__(&self) -> ReadDirIterator { /* ... */ }
}

public func metadata(path: &const string) -> Result[Metadata, IoError] { /* ... */ }
public func symlinkMetadata(path: &const string) -> Result[Metadata, IoError] { /* ... */ }
public func exists(path: &const string) -> bool { /* ... */ }
public func tryExists(path: &const string) -> Result[bool, IoError] { /* ... */ }
public func isFile(path: &const string) -> bool { /* ... */ }
public func isDir(path: &const string) -> bool { /* ... */ }
public func setReadonly(path: &const string, readonly: bool) -> Result[tuple[], IoError] { /* ... */ }
public func setPermissions(path: &const string, unixMode: u32) -> Result[tuple[], IoError] { /* ... */ }
public func readFile(path: &const string) -> Result[List[u8], IoError] { /* ... */ }
public func readToString(path: &const string) -> Result[string, IoError] { /* ... */ }
public func writeFile(path: &const string, data: slice[u8]) -> Result[tuple[], IoError] { /* ... */ }
public func writeString(path: &const string, text: &const string) -> Result[tuple[], IoError] { /* ... */ }
public func appendFile(path: &const string, data: slice[u8]) -> Result[tuple[], IoError] { /* ... */ }
public func createDir(path: &const string) -> Result[tuple[], IoError] { /* ... */ }
public func createDirAll(path: &const string) -> Result[tuple[], IoError] { /* ... */ }
public func removeFile(path: &const string) -> Result[tuple[], IoError] { /* ... */ }
public func removeDir(path: &const string) -> Result[tuple[], IoError] { /* ... */ }
public func removeDirAll(path: &const string) -> Result[tuple[], IoError] { /* ... */ }
public func rename(oldPath: &const string, newPath: &const string) -> Result[tuple[], IoError] { /* ... */ }
public func copyFile(src: &const string, dst: &const string) -> Result[tuple[], IoError] { /* ... */ }
public func symlink(target: &const string, linkPath: &const string, isDirLink: bool = false) -> Result[tuple[], IoError] { /* ... */ }
public func hardLink(src: &const string, dst: &const string) -> Result[tuple[], IoError] { /* ... */ }
public func readLink(path: &const string) -> Result[PathBuf, IoError] { /* ... */ }
public func canonicalize(path: &const string) -> Result[PathBuf, IoError] { /* ... */ }
public func readDir(path: &const string) -> Result[ReadDir, IoError] { /* ... */ }
```

## 宿主机平台查询（std.platform）

`std.platform` 为轻量无依赖的宿主机操作系统、体系结构与硬件并发查询包，同时提供编译期常量与运行期查询函数，供 `std.path`、`std.env`、`std.task` 等包共用。

```ink
public enum Platform {
    case Unknown = 0, Windows = 1, Linux = 2, MacOS = 3;
}

public enum Arch {
    case Unknown = 0, X86_64 = 1, AArch64 = 2, X86 = 3, Arm = 4, RiscV32 = 5, RiscV64 = 6;
}

public comptime const CURRENT_PLATFORM: Platform;
public comptime const CURRENT_ARCH: Arch;
public comptime const IS_WINDOWS: bool;
public comptime const IS_LITTLE_ENDIAN: bool;
public comptime const POINTER_BITS: usize;
public comptime const LINE_ENDING: string;
public comptime const PATH_SEPARATOR: char;
public comptime const EXE_SUFFIX: string;
public comptime const DLL_PREFIX: string;
public comptime const DLL_SUFFIX: string;

public func osPlatform() -> Platform { /* ... */ }
public func isWindowsHost() -> bool { /* ... */ }
public func isLittleEndian() -> bool { /* ... */ }
public func pointerBits() -> usize { /* ... */ }
public func lineEnding() -> string { /* ... */ }
public func pathSeparator() -> char { /* ... */ }
public func osName() -> string { /* ... */ }
public func osFamily() -> string { /* ... */ }
public func arch() -> Arch { /* ... */ }
public func archName() -> string { /* ... */ }
public func exeSuffix() -> string { /* ... */ }
public func dllPrefix() -> string { /* ... */ }
public func dllSuffix() -> string { /* ... */ }
public func cpuCount() -> usize { /* ... */ }
```

## 进程环境（std.env）

`std.env` 提供命令行参数、环境变量、`PATH` 切分拼接、工作目录与系统目录查询，并重导出 [`std.platform`](#宿主机平台查询stdplatform) 的全部平台查询类型与函数（含 `isLittleEndian`/`pointerBits`/`lineEnding`/`pathSeparator`）。

```ink
public func argCount() -> usize { /* ... */ }
public func argAt(index: usize) -> optional[string] { /* ... */ }
public func args() -> List[string] { /* ... */ }
public func getVar(name: &const string) -> optional[string] { /* ... */ }
public func setVar(name: &const string, value: &const string) -> Result[tuple[], IoError] { /* ... */ }
public func removeVar(name: &const string) -> Result[tuple[], IoError] { /* ... */ }
public func vars() -> List[tuple[string, string]] { /* ... */ }
public func varMap() -> Map[string, string] { /* ... */ }
public func splitPaths(raw: &const string) -> List[PathBuf] { /* ... */ }
public func joinPaths(paths: slice[PathBuf]) -> string { /* ... */ }
public func currentDir() -> Result[PathBuf, IoError] { /* ... */ }
public func setCurrentDir(path: &const string) -> Result[tuple[], IoError] { /* ... */ }
public func setCurrentDir(path: &const PathBuf) -> Result[tuple[], IoError] { /* ... */ }
public func setCurrentDir(path: &const Path) -> Result[tuple[], IoError] { /* ... */ }
public func currentExe() -> Result[PathBuf, IoError] { /* ... */ }
public func tempDir() -> Result[PathBuf, IoError] { /* ... */ }
public func homeDir() -> optional[PathBuf] { /* ... */ }
```

## 进程控制与子进程（std.process）

```ink
public using CtrlCHandler = #[abi("C")] func(*u8) -> void;

public func pid() -> u32 { /* ... */ }
public func exit(code: i32) -> void { /* ... */ }
public func abort() -> void { /* ... */ }
public func setCtrlCHandler(handler: CtrlCHandler, userData: *u8 = nullptr) -> bool { /* ... */ }

#[noncopyable] public struct ChildStdin : Writer, Closer { /* isOpen, rawHandle, write, flush, close */ }
#[noncopyable] public struct ChildStdout : Reader, Closer { /* isOpen, rawHandle, read, close */ }
#[noncopyable] public struct ChildStderr : Reader, Closer { /* isOpen, rawHandle, read, close */ }

public enum Stdio {
    case Inherit = 0, Null = 1, Piped = 2;
}

public struct ExitStatus : Display, Debug {
    public var exitCode: i32;
    public func code(&const self) -> i32 { /* ... */ }
    public func signal(&const self) -> optional[i32] { /* ... */ }
    public func success(&const self) -> bool { /* ... */ }
}

#[noncopyable]
public struct Output {
    public var status: ExitStatus;
    public var stdout: List[u8];
    public var stderr: List[u8];
    public func stdoutString(&const self) -> string { /* ... */ }
    public func stderrString(&const self) -> string { /* ... */ }
}

#[noncopyable]
public struct Child {
    public func id(&const self) -> u32 { /* ... */ }
    public func stdin(&self) -> *ChildStdin { /* ... */ }
    public func stdout(&self) -> *ChildStdout { /* ... */ }
    public func stderr(&self) -> *ChildStderr { /* ... */ }
    public func takeStdin(&self) -> optional[ChildStdin] { /* ... */ }
    public func takeStdout(&self) -> optional[ChildStdout] { /* ... */ }
    public func takeStderr(&self) -> optional[ChildStderr] { /* ... */ }
    public func wait(&self) -> Result[ExitStatus, IoError] { /* ... */ }
    public func tryWait(&self) -> Result[optional[ExitStatus], IoError] { /* ... */ }
    public func kill(&self) -> Result[tuple[], IoError] { /* ... */ }
    public func waitWithOutput(self) -> Result[Output, IoError] { /* ... */ }
}

#[noncopyable]
public struct Command {
    public func __construct__(&self, program: string) -> void { /* ... */ }
    public func arg(&self, value: string) -> &Self { /* ... */ }
    public func args(&self, values: slice[string]) -> &Self { /* ... */ }
    public func currentDir(&self, dir: string) -> &Self { /* ... */ }
    public func currentDir(&self, dir: &const PathBuf) -> &Self { /* ... */ }
    public func currentDir(&self, dir: &const Path) -> &Self { /* ... */ }
    public func env(&self, key: string, value: string) -> &Self { /* ... */ }
    public func envRemove(&self, key: string) -> &Self { /* ... */ }
    public func envClear(&self) -> &Self { /* ... */ }
    public func stdin(&self, cfg: Stdio) -> &Self { /* ... */ }
    public func stdout(&self, cfg: Stdio) -> &Self { /* ... */ }
    public func stderr(&self, cfg: Stdio) -> &Self { /* ... */ }
    public func spawn(&const self) -> Result[Child, IoError] { /* ... */ }
    public func status(&const self) -> Result[ExitStatus, IoError] { /* ... */ }
    public func output(&const self) -> Result[Output, IoError] { /* ... */ }
}
```

`Command.output` 在未显式配置 `stdin` 时默认采用 `Stdio.Null` 以避免子进程继承交互式标准输入而阻塞；`Child.waitWithOutput` 与 `Command.output` 并发排空 `stdout` 与 `stderr` 管道并在读错误路径下仍回收子进程，避免僵尸进程或双向管道死锁。

## 外部函数接口支持（std.ffi）

`std.ffi` 提供按目标 ABI 精确选择的 C 类型别名、拥有型零终止字符串 `CString` 与借用视图 `CStr`、平台原生字符串容器 `OsString`、UTF-16 宽字符互转以及动态库运行时加载。C ABI 与布局规则见 [`layout-repr-c`](../semantic/09-layout-and-ffi.md#layout-repr-c)。

```ink
// 按目标平台条件编译的 C ABI 别名：
// CChar 在 Linux AArch64 上为 u8，其余为 i8；
// CLong/CULong 在 Windows 或 32 位目标上为 i32/u32，其余 64 位目标为 i64/u64；
// CWChar 在 Windows 上为 u16，其余为 i32。
public using CChar = /* i8 | u8 */;
public using CSChar = i8;
public using CUChar = u8;
public using CShort = i16;
public using CUShort = u16;
public using CInt = i32;
public using CUInt = u32;
public using CLong = /* i32 | i64 */;
public using CULong = /* u32 | u64 */;
public using CWChar = /* u16 | i32 */;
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

public struct NulError : Error, Display, Debug {
    public const nulPosition: usize;
}

public struct CStr : Display, Debug, Hashable {
    public static func fromPtr(ptr: *const u8) -> Self { /* ... */ } // ptr == nullptr 触发契约陷阱
    public static func fromPtrChecked(ptr: *const u8) -> optional[CStr] { /* ... */ }
    public func asPtr(&const self) -> *const u8 { /* ... */ }
    public func len(&const self) -> usize { /* ... */ }
    public func isEmpty(&const self) -> bool { /* ... */ }
    public func toBytes(&const self) -> slice[u8] { /* ... */ }
    public func asBytes(&const self) -> slice[u8] { /* ... */ }
    public func toBytesWithNul(&const self) -> slice[u8] { /* ... */ }
    public func toString(&const self) -> Result[string, IoError] { /* ... */ }
    public func toStringLossy(&const self) -> string { /* ... */ }
}

#[noncopyable]
public struct CString : Display, Debug, Hashable {
    public static func fromBytes(bytes: slice[u8]) -> Result[CString, NulError] { /* ... */ }
    public static func fromString(s: &const string) -> Result[CString, NulError] { /* ... */ }
    public func asPtr(&const self) -> *const u8 { /* ... */ }
    public func asCStr(&const self) -> CStr { /* ... */ }
    public func len(&const self) -> usize { /* ... */ }
    public func isEmpty(&const self) -> bool { /* ... */ }
    public func toBytes(&const self) -> slice[u8] { /* ... */ }
    public func asBytes(&const self) -> slice[u8] { /* ... */ }
    public func toBytesWithNul(&const self) -> slice[u8] { /* ... */ }
    public func toStringLossy(&const self) -> string { /* ... */ }
}

// 平台原生字符串容器（保留原始非 UTF-8 字节序列并提供 UTF-8 严格/有损视图）
#[noncopyable]
public struct OsString : Display, Debug, Hashable {
    public static func fromString(s: &const string) -> Self { /* ... */ }
    public static func fromBytes(bytes: slice[u8]) -> Self { /* ... */ }
    public func asBytes(&const self) -> slice[u8] { /* ... */ }
    public func toString(&const self) -> Result[string, IoError] { /* ... */ }
    public func toStringLossy(&const self) -> string { /* ... */ }
    public func push(&self, s: &const string) -> void { /* ... */ }
    public func pushBytes(&self, bytes: slice[u8]) -> void { /* ... */ }
    public func len(&const self) -> usize { /* ... */ }
    public func isEmpty(&const self) -> bool { /* ... */ }
    public func clone(&const self) -> Self { /* ... */ }
}

public func toUtf16(s: &const string) -> Result[List[u16], IoError] { /* ... */ }
public func toUtf16Z(s: &const string) -> Result[List[u16], IoError] { /* ... */ }
public func fromUtf16(units: slice[u16]) -> Result[string, IoError] { /* ... */ }

#[noncopyable]
public struct DynamicLibrary {
    public static func open(path: &const string) -> Result[DynamicLibrary, IoError] { /* ... */ }
    public func isOpen(&const self) -> bool { /* ... */ }
    public func symbolRaw(&const self, name: &const string) -> *u8 { /* ... */ }
    template[Fn: type]
    public func symbol(&const self, name: &const string) -> Result[Fn, IoError] { /* ... */ }
    public func close(&self) -> void { /* ... */ }
}
```

`CString.fromBytes` 与 `CString.fromString` 拒绝输入中的内部零字节并返回 `NulError(nulPosition)`；空输入成功生成仅含一个终止零字节的独占缓冲区。`asPtr()` 借出以零结尾的只读首地址，在 `CString` 被移动、改写或销毁后失效，调用方与 C 接口不得改写或释放该缓冲区；`asCStr()` 按已知长度 $O(1)$ 构造借用视图。`DynamicLibrary.open` 与 `symbol[Fn]` 失败时在 `IoError.message()` 中保留底层 `dlerror()` / `FormatMessageW` 诊断文本。
