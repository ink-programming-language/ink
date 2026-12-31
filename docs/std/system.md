# 算法、时间、路径、文件系统、环境、进程与 FFI

本页列出 `std.algo`、`std.time`、`std.path`、`std.fs`、`std.env`、`std.process` 与 `std.ffi` 的公开接口。流协议与 `IoError` 见[统一输入输出](io_and_fmt.md#统一输入输出stdio)。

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
public func binarySearch(s: slice[T], value: &const T) -> optional[usize] { /* ... */ }

template[T: type] where (isMovable(T))
public func reverse(s: mut_slice[T]) -> void { /* ... */ }
template[T: type] where (isMovable(T))
public func rotateLeft(s: mut_slice[T], mid: usize) -> void { /* ... */ }
template[T: type] where (isMovable(T))
public func rotateRight(s: mut_slice[T], k: usize) -> void { /* ... */ }
template[T: type] where (isMovable(T) && !typeInfo(T).isComptimeOnly)
public func partition(s: mut_slice[T], pred: func(&const T) -> bool) -> usize { /* ... */ }
template[T: type] where (isMovable(T) && hasLt(T))
public func nthElement(s: mut_slice[T], nth: usize) -> void { /* ... */ }

template[T: type] where (isMovable(T) && hasLt(T))
public func sort(s: mut_slice[T]) -> void { /* ... */ }
template[T: type] where (isMovable(T) && !typeInfo(T).isComptimeOnly)
public func sortBy(s: mut_slice[T], cmp: func(&const T, &const T) -> Ordering) -> void { /* ... */ }
template[T: type] where (isMovable(T) && hasLt(T))
public func stableSort(s: mut_slice[T]) -> void { /* ... */ }
template[T: type] where (isMovable(T) && !typeInfo(T).isComptimeOnly)
public func stableSortBy(s: mut_slice[T], cmp: func(&const T, &const T) -> Ordering) -> void { /* ... */ }
```

`sort` 与 `sortBy` 采用内省排序（快速排序 + 堆排序回退 + 插入排序），最坏时间复杂度为 $O(n \log n)$；`stableSort` 与 `stableSortBy` 采用归并排序，保持等价元素的相对顺序。

## 时间与日历（std.time）

`std.time` 提供非负时间间隔 `Duration`、单调时钟 `Instant`、系统挂钟 `SystemTime`、UTC 日历时间 `DateTime` 及当前线程阻塞休眠 `sleep`。

```ink
public struct Duration : Display {
    public static comptime const ZERO: Duration;
    public func __construct__(&self, secs: u64 = 0, nanos: u32 = 0) -> void { /* ... */ }
    public static func fromSecs(secs: u64) -> Self { /* ... */ }
    public static func fromMillis(millis: u64) -> Self { /* ... */ }
    public static func fromMicros(micros: u64) -> Self { /* ... */ }
    public static func fromNanos(nanos: u64) -> Self { /* ... */ }
    public static func fromSecsF64(secs: f64) -> Self { /* ... */ }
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
    public func saturatingAdd(&const self, rhs: Duration) -> Duration { /* ... */ }
    public func saturatingSub(&const self, rhs: Duration) -> Duration { /* ... */ }
    public func mul(&const self, factor: u32) -> Duration { /* ... */ }
    public func div(&const self, divisor: u32) -> Duration { /* ... */ }
}

public struct Instant {
    public static func now() -> Self { /* ... */ }
    public func asRawNanos(&const self) -> u64 { /* ... */ }
    public func checkedDurationSince(&const self, earlier: Instant) -> optional[Duration] { /* ... */ }
    public func durationSince(&const self, earlier: Instant) -> Duration { /* ... */ }
    public func elapsed(&const self) -> Duration { /* ... */ }
    public func addDuration(&const self, d: Duration) -> Instant { /* ... */ }
    public func subDuration(&const self, d: Duration) -> Instant { /* ... */ }
}

public struct SystemTime {
    public static func now() -> Self { /* ... */ }
    public static func fromUnixTimestamp(secs: i64, nanos: u32 = 0) -> Self { /* ... */ }
    public func unixSecs(&const self) -> i64 { /* ... */ }
    public func subsecNanos(&const self) -> u32 { /* ... */ }
    public func durationSinceEpoch(&const self) -> optional[Duration] { /* ... */ }
    public func durationSince(&const self, earlier: SystemTime) -> optional[Duration] { /* ... */ }
    public func toUtcDateTime(&const self) -> DateTime { /* ... */ }
}

public struct DateTime : Display {
    public var year: i32;
    public var month: u8;
    public var day: u8;
    public var hour: u8;
    public var minute: u8;
    public var second: u8;
    public var nanos: u32;

    public static func fromUnixTimestamp(secs: i64, nanos: u32 = 0) -> Self { /* ... */ }
    public static func parseRfc3339(text: &const string) -> Result[DateTime, TimeParseError] { /* ... */ }
    public func toUnixTimestamp(&const self) -> i64 { /* ... */ }
    public func toRfc3339(&const self) -> string { /* ... */ }
}

public func sleep(duration: Duration) -> void { /* ... */ }
```

## 跨平台路径（std.path）

`std.path` 提供跨 Windows（盘符、UNC 与反斜杠）与 POSIX 路径处理的 `PathBuf` 与分隔符辅助函数。

```ink
public func isWindowsHost() -> bool { /* ... */ }
public func mainSeparator() -> char { /* ... */ }
public func mainSeparatorStr() -> string { /* ... */ }
public func isSeparatorByte(b: u8) -> bool { /* ... */ }

public struct PathBuf : Display {
    public func __construct__(&self, path: string = "") -> void { /* ... */ }
    public static func fromString(path: &const string) -> Self { /* ... */ }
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
    public func withExtension(&const self, ext: &const string) -> PathBuf { /* ... */ }
    public func components(&const self) -> List[string] { /* ... */ }
    public func normalize(&const self) -> PathBuf { /* ... */ }
}
```

## 文件系统（std.fs）

`std.fs` 提供 RAII 文件句柄 `File`、`OpenOptions`、`Metadata`、目录遍历以及常用文件与目录便捷操作。

```ink
public enum FileType {
    case Other = 0, File = 1, Directory = 2, Symlink = 3;
}

public struct Metadata {
    public var size: u64;
    public var fileType: FileType;
    public var readonly: bool;
    public var modified: SystemTime;
    public var created: SystemTime;
    public var accessed: SystemTime;
    public func isFile(&const self) -> bool { /* ... */ }
    public func isDir(&const self) -> bool { /* ... */ }
    public func isSymlink(&const self) -> bool { /* ... */ }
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
    public func syncAll(&self) -> Result[tuple[], IoError] { /* ... */ }
    public func syncData(&self) -> Result[tuple[], IoError] { /* ... */ }
    public func setLen(&self, size: u64) -> Result[tuple[], IoError] { /* ... */ }
    public func metadata(&const self) -> Result[Metadata, IoError] { /* ... */ }
    public func __deinit__(&self) -> void { /* ... */ }
}

public struct DirEntry {
    public var name: string;
    public var path: PathBuf;
    public var fileType: FileType;
}

public func metadata(path: &const string) -> Result[Metadata, IoError] { /* ... */ }
public func symlinkMetadata(path: &const string) -> Result[Metadata, IoError] { /* ... */ }
public func exists(path: &const string) -> bool { /* ... */ }
public func isFile(path: &const string) -> bool { /* ... */ }
public func isDir(path: &const string) -> bool { /* ... */ }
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
public func rename(from: &const string, to: &const string) -> Result[tuple[], IoError] { /* ... */ }
public func copyFile(src: &const string, dst: &const string) -> Result[tuple[], IoError] { /* ... */ }
public func symlink(target: &const string, linkPath: &const string, isDir: bool = false) -> Result[tuple[], IoError] { /* ... */ }
public func hardLink(src: &const string, dst: &const string) -> Result[tuple[], IoError] { /* ... */ }
public func readLink(path: &const string) -> Result[PathBuf, IoError] { /* ... */ }
public func canonicalize(path: &const string) -> Result[PathBuf, IoError] { /* ... */ }
public func readDir(path: &const string) -> Result[List[DirEntry], IoError] { /* ... */ }
```

## 进程环境与宿主机查询（std.env）

```ink
public enum Platform {
    case Unknown = 0, Windows = 1, Linux = 2, MacOS = 3;
}

public enum Arch {
    case Unknown = 0, X86_64 = 1, AArch64 = 2, X86 = 3, Arm = 4;
}

public func argCount() -> usize { /* ... */ }
public func argAt(index: usize) -> optional[string] { /* ... */ }
public func args() -> List[string] { /* ... */ }
public func getVar(name: &const string) -> optional[string] { /* ... */ }
public func setVar(name: &const string, value: &const string) -> Result[tuple[], IoError] { /* ... */ }
public func removeVar(name: &const string) -> Result[tuple[], IoError] { /* ... */ }
public func vars() -> List[tuple[string, string]] { /* ... */ }
public func varMap() -> Map[string, string] { /* ... */ }
public func currentDir() -> Result[PathBuf, IoError] { /* ... */ }
public func setCurrentDir(path: &const string) -> Result[tuple[], IoError] { /* ... */ }
public func currentExe() -> Result[PathBuf, IoError] { /* ... */ }
public func tempDir() -> Result[PathBuf, IoError] { /* ... */ }
public func homeDir() -> optional[PathBuf] { /* ... */ }
public func osPlatform() -> Platform { /* ... */ }
public func osArch() -> Arch { /* ... */ }
public func osName() -> string { /* ... */ }
public func archName() -> string { /* ... */ }
public func cpuCount() -> usize { /* ... */ }
```

## 进程控制与子进程（std.process）

```ink
public using CtrlCHandler = #[abi("C")] func(*u8) -> void;

public func pid() -> u32 { /* ... */ }
public func exit(code: i32) -> void { /* ... */ }
public func abort() -> void { /* ... */ }
public func setCtrlCHandler(handler: CtrlCHandler, userData: *u8 = nullptr) -> bool { /* ... */ }

public enum Stdio {
    case Inherit = 0, Null = 1, Piped = 2;
}

public struct ExitStatus {
    public var exitCode: i32;
    public func code(&const self) -> i32 { /* ... */ }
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
    public func stdin(&self) -> *File { /* ... */ }
    public func stdout(&self) -> *File { /* ... */ }
    public func stderr(&self) -> *File { /* ... */ }
    public func takeStdin(&self) -> optional[File] { /* ... */ }
    public func takeStdout(&self) -> optional[File] { /* ... */ }
    public func takeStderr(&self) -> optional[File] { /* ... */ }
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
    public func env(&self, key: string, value: string) -> &Self { /* ... */ }
    public func envClear(&self) -> &Self { /* ... */ }
    public func stdin(&self, cfg: Stdio) -> &Self { /* ... */ }
    public func stdout(&self, cfg: Stdio) -> &Self { /* ... */ }
    public func stderr(&self, cfg: Stdio) -> &Self { /* ... */ }
    public func spawn(&const self) -> Result[Child, IoError] { /* ... */ }
    public func status(&const self) -> Result[ExitStatus, IoError] { /* ... */ }
    public func output(&const self) -> Result[Output, IoError] { /* ... */ }
}
```

## 外部函数接口支持（std.ffi）

`std.ffi` 提供可移植 C ABI 类型别名、借用与拥有的零终止字符串、UTF-16 宽字符互转以及动态库运行时加载。C ABI 与布局规则见 [`layout-repr-c`](../semantic/09-layout-and-ffi.md#layout-repr-c)，基础 `std.core.CString` 见[C 字符串](string.md#c-字符串)。

```ink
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

public struct NulError : Error {
    public var nulPosition: usize;
}

public struct CStr {
    public static func fromPtr(ptr: *const u8) -> Self { /* ... */ }
    public func asPtr(&const self) -> *const u8 { /* ... */ }
    public func len(&const self) -> usize { /* ... */ }
    public func isEmpty(&const self) -> bool { /* ... */ }
    public func toBytes(&const self) -> slice[u8] { /* ... */ }
    public func toBytesWithNul(&const self) -> slice[u8] { /* ... */ }
    public func toString(&const self) -> Result[string, IoError] { /* ... */ }
    public func toStringLossy(&const self) -> string { /* ... */ }
}

#[noncopyable]
public struct CString {
    public static func fromBytes(bytes: slice[u8]) -> Result[CString, NulError] { /* ... */ }
    public static func fromString(s: &const string) -> Result[CString, NulError] { /* ... */ }
    public func asPtr(&const self) -> *const u8 { /* ... */ }
    public func asCStr(&const self) -> CStr { /* ... */ }
    public func len(&const self) -> usize { /* ... */ }
    public func isEmpty(&const self) -> bool { /* ... */ }
    public func toBytes(&const self) -> slice[u8] { /* ... */ }
    public func toBytesWithNul(&const self) -> slice[u8] { /* ... */ }
    public func toStringLossy(&const self) -> string { /* ... */ }
}

public func toUtf16(s: &const string) -> Result[List[u16], IoError] { /* ... */ }
public func toUtf16Z(s: &const string) -> Result[List[u16], IoError] { /* ... */ }
public func fromUtf16(units: slice[u16]) -> Result[string, IoError] { /* ... */ }

#[noncopyable]
public struct DynamicLibrary {
    public static func open(path: &const string) -> Result[DynamicLibrary, IoError] { /* ... */ }
    public func isOpen(&const self) -> bool { /* ... */ }
    public func symbolRaw(&const self, name: &const string) -> *u8 { /* ... */ }
    public func close(&self) -> void { /* ... */ }
}
```
