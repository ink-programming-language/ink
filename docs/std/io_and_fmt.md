# 格式化、I/O、散列、调试与测试

本页列出 `std.fmt`、`std.io`、`std.hash`、`std.debug` 与 `std.test` 的公开数据结构、协议与函数。基础类型自身的 `toString()` 见 [std.core 的 `toString()`](formatting.md#文本格式化)，基础协议 `Error`、`Hasher`、`Hashable`、`TextSink`、`Display` 与 `Debug` 见 [std.core 基础扩展](core.md#基础协议与结果类型)。

## 文本格式化与解析（std.fmt）

`std.fmt` 提供可变字符串缓冲区 `StringBuilder`、格式说明符解析、变参格式化与常用字符串切分拼接函数；子模块 `std.fmt.strconv` 提供严格的整数、浮点与布尔解析及进制格式化。

```ink
#[noncopyable]
public struct StringBuilder : TextSink {
    public func __construct__(&self) -> void { /* ... */ }
    public static func withCapacity(capacity: usize) -> Self { /* ... */ }
    public func len(&const self) -> usize { /* ... */ }
    public func isEmpty(&const self) -> bool { /* ... */ }
    public func capacity(&const self) -> usize { /* ... */ }
    public func reserve(&self, additional: usize) -> void { /* ... */ }
    public func clear(&self) -> void { /* ... */ }
    public func pushByte(&self, b: u8) -> void { /* ... */ }
    public func writeBytes(&self, bytes: slice[u8]) -> void { /* ... */ }
    public func writeStr(&self, s: &const string) -> void { /* ... */ }
    public func pushStr(&self, s: &const string) -> void { /* ... */ }
    public func pushChar(&self, ch: char) -> void { /* ... */ }
    public func pushRepeat(&self, b: u8, count: usize) -> void { /* ... */ }
    public func pushInt(&self, v: i64) -> void { /* ... */ }
    public func pushUInt(&self, v: u64) -> void { /* ... */ }
    public func pushBool(&self, v: bool) -> void { /* ... */ }
    public func pushFloat(&self, v: f64) -> void { /* ... */ }
    public func asBytes(&const self) -> slice[u8] { /* ... */ }
    public func toString(&const self) -> string { /* ... */ }
    public func intoString(self) -> string { /* ... */ }
}

public enum FormatAlign {
    case Default, Left, Right, Center;
}

public struct FormatSpec {
    public var fill: u8;
    public var align: FormatAlign;
    public var signPlus: bool;
    public var alternate: bool;
    public var zeroPad: bool;
    public var width: usize;
    public var hasPrecision: bool;
    public var precision: usize;
    public var kind: u8;
}

public func parseFormatSpec(specBytes: slice[u8]) -> FormatSpec { /* ... */ }

template[T: type]
public func formatValue(out: &TextSink, value: &const T, spec: &const FormatSpec) -> void { /* ... */ }

template[Ts: type...]
public func formatTo(out: &TextSink, fmtStr: &const string, args: &const Ts...) -> void { /* ... */ }

template[Ts: type...]
public func format(fmtStr: &const string, args: &const Ts...) -> string { /* ... */ }

public func split(s: &const string, sep: &const string) -> List[string] { /* ... */ }
public func join(parts: slice[string], sep: &const string) -> string { /* ... */ }
public func replace(s: &const string, from: &const string, to: &const string) -> string { /* ... */ }
```

格式串中的 `{}` 按顺序格式化对应实参，`{{` 与 `}}` 分别转义为字面 `{` 与 `}`。`{:...}` 支持填充字符、对齐（`<`、`>`、`^`）、`+`、`#`、`0` 零填充、最小宽度、`.precision` 及格式种类（`?` 调试输出、`x`/`X` 十六进制、`b` 二进制、`o` 八进制、`f` 定点浮点）。

### 字符串与数值转换（std.fmt.strconv）

```ink
public enum ParseIntErrorKind {
    case Empty, InvalidDigit, PosOverflow, NegOverflow, InvalidRadix;
}

public struct ParseIntError : Error {
    public var kind: ParseIntErrorKind;
}

public struct ParseFloatError : Error {
    public var msg: string;
}

public struct ParseBoolError : Error {}

public func parseI8(s: &const string, radix: u32 = 10) -> Result[i8, ParseIntError] { /* ... */ }
public func parseI16(s: &const string, radix: u32 = 10) -> Result[i16, ParseIntError] { /* ... */ }
public func parseI32(s: &const string, radix: u32 = 10) -> Result[i32, ParseIntError] { /* ... */ }
public func parseI64(s: &const string, radix: u32 = 10) -> Result[i64, ParseIntError] { /* ... */ }
public func parseIsize(s: &const string, radix: u32 = 10) -> Result[isize, ParseIntError] { /* ... */ }
public func parseU8(s: &const string, radix: u32 = 10) -> Result[u8, ParseIntError] { /* ... */ }
public func parseU16(s: &const string, radix: u32 = 10) -> Result[u16, ParseIntError] { /* ... */ }
public func parseU32(s: &const string, radix: u32 = 10) -> Result[u32, ParseIntError] { /* ... */ }
public func parseU64(s: &const string, radix: u32 = 10) -> Result[u64, ParseIntError] { /* ... */ }
public func parseUsize(s: &const string, radix: u32 = 10) -> Result[usize, ParseIntError] { /* ... */ }
public func parseF32(s: &const string) -> Result[f32, ParseFloatError] { /* ... */ }
public func parseF64(s: &const string) -> Result[f64, ParseFloatError] { /* ... */ }
public func parseBool(s: &const string) -> Result[bool, ParseBoolError] { /* ... */ }

public func formatIntRadix(value: i64, radix: u32, upper: bool = false) -> string { /* ... */ }
public func formatUIntRadix(value: u64, radix: u32, upper: bool = false) -> string { /* ... */ }
public func formatHex(value: u64) -> string { /* ... */ }
public func formatHexUpper(value: u64) -> string { /* ... */ }
public func formatBinary(value: u64) -> string { /* ... */ }
public func formatOctal(value: u64) -> string { /* ... */ }
```

整数解析接受 `radix` 范围 `2..=36`，不跳过前后空白，溢出或非法数字返回对应的 `ParseIntErrorKind`。`parseBool` 仅接受 `"true"` 与 `"false"`。以上符号在包根 `std.fmt` 亦有导出。

## 统一输入输出（std.io）

`std.io` 定义流式读写协议、跨平台错误分类、标准输入输出流及内存与缓冲适配器。

```ink
public enum IoErrorKind {
    case NotFound = 0, PermissionDenied = 1, ConnectionRefused = 2, ConnectionReset = 3;
    case ConnectionAborted = 4, NotConnected = 5, AddrInUse = 6, AddrNotAvailable = 7;
    case BrokenPipe = 8, AlreadyExists = 9, WouldBlock = 10, InvalidInput = 11;
    case InvalidData = 12, TimedOut = 13, WriteZero = 14, Interrupted = 15;
    case UnexpectedEof = 16, Unsupported = 17, OutOfMemory = 18, Other = 19;
}

public struct IoError : Error {
    public var kind: IoErrorKind;
    public var osCode: i32;
    public var msg: string;
    public static func fromOsError(osErr: i32) -> Self { /* ... */ }
    public func rawOsError(&const self) -> optional[i32] { /* ... */ }
}

public enum SeekOrigin {
    case Start = 0, Current = 1, End = 2;
}

public struct SeekFrom {
    public var origin: SeekOrigin;
    public var offset: i64;
    public static func start(pos: u64) -> Self { /* ... */ }
    public static func current(delta: i64) -> Self { /* ... */ }
    public static func end(delta: i64) -> Self { /* ... */ }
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

// 非拥有借用适配器，配合泛型 BufReader[R] / BufWriter[W] / LimitReader[R] 使用
public struct BorrowedReader : Reader { /* ... */ }
public struct BorrowedWriter : Writer { /* ... */ }

public func writeAll(dst: &Writer, data: slice[u8]) -> Result[tuple[], IoError] { /* ... */ }
public func readExact(src: &Reader, buf: mut_slice[u8]) -> Result[tuple[], IoError] { /* ... */ }
public func readAll(src: &Reader) -> Result[List[u8], IoError] { /* ... */ }
public func readToString(src: &Reader) -> Result[string, IoError] { /* ... */ }
public func copy(dst: &Writer, src: &Reader) -> Result[u64, IoError] { /* ... */ }
```

### 标准流、缓冲器与内存流

```ink
public struct Stdin : Reader {
    public func isTty(&const self) -> bool { /* ... */ }
}
public struct Stdout : Writer, TextSink {
    public func isTty(&const self) -> bool { /* ... */ }
}
public struct Stderr : Writer, TextSink {
    public func isTty(&const self) -> bool { /* ... */ }
}

public func stdin() -> Stdin { /* ... */ }
public func stdout() -> Stdout { /* ... */ }
public func stderr() -> Stderr { /* ... */ }
public func print(s: &const string) -> void { /* ... */ }
public func println(s: &const string) -> void { /* ... */ }
public func eprint(s: &const string) -> void { /* ... */ }
public func eprintln(s: &const string) -> void { /* ... */ }

template[Ts: type...]
public func printFmt(fmtStr: &const string, args: &const Ts...) -> void { /* ... */ }
template[Ts: type...]
public func printlnFmt(fmtStr: &const string, args: &const Ts...) -> void { /* ... */ }
template[Ts: type...]
public func eprintFmt(fmtStr: &const string, args: &const Ts...) -> void { /* ... */ }
template[Ts: type...]
public func eprintlnFmt(fmtStr: &const string, args: &const Ts...) -> void { /* ... */ }

#[noncopyable]
public struct ByteBuffer : Reader, Writer, Seeker { /* ... */ }
public struct Cursor : Reader, Seeker { /* ... */ }

template[R: type] where (isMovable(R)) #[noncopyable]
public struct BufReader : BufRead { /* getRef, getMut, intoInner */ }
public func bufReaderRef(inner: &Reader, capacity: usize = 8192) -> BufReader[BorrowedReader] { /* ... */ }

template[W: type] where (isMovable(W)) #[noncopyable]
public struct BufWriter : Writer { /* getRef, getMut, intoInner -> Result[W, IoError] */ }
public func bufWriterRef(inner: &Writer, capacity: usize = 8192) -> BufWriter[BorrowedWriter] { /* ... */ }

template[R: type] where (isMovable(R))
public struct LimitReader : Reader { /* limit, getRef, getMut, intoInner */ }
public func limitReaderRef(inner: &Reader, limit: u64) -> LimitReader[BorrowedReader] { /* ... */ }

public struct Discard : Writer { /* ... */ }
public struct Empty : Reader { /* ... */ }
```

- `writeAll`、`readExact`、`readAll` 与 `copy` 在遇到 `IoErrorKind.Interrupted` 时自动重试；写入零字节返回 `IoErrorKind.WriteZero`，读取提前遇到流尾时 `readExact` 返回 `IoErrorKind.UnexpectedEof`。
- `BufReader[R]`、`BufWriter[W]` 与 `LimitReader[R]` 独占底层流并在构造时检查流接口实现；若需包装借用流，使用 `bufReaderRef`/`bufWriterRef`/`limitReaderRef`。
- `BufReader[R].readLine` 读取一行 UTF-8 文本并去除结尾的 `\n`（以及紧邻其前的 `\r`）；到达流尾且无未读字节时返回无值。
- `BufWriter[W]` 在刷新遇到部分写入失败时保留尚未写出的尾部字节；析构时尝试刷新缓冲并释放内部缓冲区。

## 散列（std.hash）

`std.hash` 提供 64 位 FNV-1a 散列器、SipHash-1-3 散列器与泛型散列分发。

```ink
public func defaultSeed() -> u64 { /* ... */ }
public func mixHash64(v: u64) -> u64 { /* ... */ }
public func combineHash(seed: u64, value: u64) -> u64 { /* ... */ }
public func randomHashKeys() -> tuple[u64, u64] { /* ... */ }

public struct FnvHasher : Hasher {
    public func __construct__(&self, seed: u64 = 0xCBF29CE484222325) -> void { /* ... */ }
    public func write(&self, bytes: slice[u8]) -> void { /* ... */ }
    public func writeU64(&self, value: u64) -> void { /* ... */ }
    public func finish(&const self) -> u64 { /* ... */ }
}

public struct SipHasher : Hasher {
    public func __construct__(&self) -> void { /* ... */ }
    public static func random() -> Self { /* ... */ }
    public static func withKeys(k0: u64, k1: u64) -> Self { /* ... */ }
    public func write(&self, bytes: slice[u8]) -> void { /* ... */ }
    public func writeU64(&self, value: u64) -> void { /* ... */ }
    public func finish(&const self) -> u64 { /* ... */ }
}

template[T: type]
public comptime func isBuiltinHashable() -> bool { /* ... */ }
template[T: type]
public comptime func isHashable() -> bool { /* ... */ }

template[T: type]
public func hashInto(value: &const T, hasher: &Hasher) -> void { /* ... */ }
template[T: type]
public func hashValue(value: &const T) -> u64 { /* ... */ }
template[T: type]
public func hashValueWithKeys(value: &const T, k0: u64, k1: u64) -> u64 { /* ... */ }
template[T: type]
public func hashValueKeyed(value: &const T) -> u64 { /* ... */ }
template[T: type]
public func hashValueDeterministic(value: &const T, seed: u64 = 0xCBF29CE484222325) -> u64 { /* ... */ }
public func hashBytes(bytes: slice[u8]) -> u64 { /* ... */ }
```

- `SipHasher()`、`SipHasher.withKeys`、`FnvHasher`、`hashInto` 与 `hashValue` 均不依赖运行期 FFI，可在编译期和运行期使用。`SipHasher.random()`、`defaultSeed()` 与 `hashValueKeyed` 在运行期使用进程级随机种子。
- `hashInto` 对 `f32` 与 `f64` 归一化所有 `NaN` 和正负零，保证与[集合键等价关系](collections.md#成员查询)一致。自定义类型实现 `std.core.Hashable` 后即可参与 `hashInto`、`Map` 与 `Set` 散列定位。

## 调试、恐慌与回溯（std.debug）

`std.debug` 提供运行期恐慌入口、断言、自定义恐慌钩子与调用栈回溯采集解析。

```ink
public using NativePanicHook = #[abi("C")] func(*const u8, usize, *const u8, usize, u32, *u8) -> void;

public func panic(msg: &const string) -> void { /* ... */ }
public func panicAt(msg: &const string, file: &const string, line: u32) -> void { /* ... */ }
public func assert(cond: bool) -> void { /* ... */ }
public func assertMsg(cond: bool, msg: &const string) -> void { /* ... */ }
public func debugAssert(cond: bool, msg: &const string = "debug assertion failed") -> void { /* ... */ }
public func unreachable() -> void { /* ... */ }
public func unreachableMsg(msg: &const string) -> void { /* ... */ }
public func todo() -> void { /* ... */ }
public func todoMsg(msg: &const string) -> void { /* ... */ }
public func setPanicHook(hook: NativePanicHook, userData: *u8 = nullptr) -> void { /* ... */ }
public func clearPanicHook() -> void { /* ... */ }
public func dbgPrint(label: &const string, rendered: &const string) -> void { /* ... */ }

public struct StackFrame {
    public var address: usize;
    public var symbol: string;
    public var file: string;
    public var line: u32;
    public func toString(&const self) -> string { /* ... */ }
}

#[noncopyable]
public struct Backtrace {
    public static func capture(maxFrames: usize = 64) -> Self { /* ... */ }
    public static func captureSkip(maxFrames: usize, skipFrames: usize) -> Self { /* ... */ }
    public func len(&const self) -> usize { /* ... */ }
    public func isEmpty(&const self) -> bool { /* ... */ }
    public func frameAddress(&const self, index: usize) -> optional[usize] { /* ... */ }
    public func resolveFrame(&const self, index: usize) -> optional[StackFrame] { /* ... */ }
    public func toString(&const self) -> string { /* ... */ }
}
```

`panic` 与 `panicAt` 先调用已注册的恐慌钩子（若有），向标准错误输出恐慌消息，并以运行期恐慌码中止进程。

## 测试断言（std.test）

`std.test` 为单元测试和集成测试提供格式化断言函数，断言失败时通过 `std.debug.panic` 报告左右值或状态详情。

```ink
public func fail(msg: &const string) -> void { /* ... */ }
public func assert(cond: bool, msg: &const string = "assertion failed") -> void { /* ... */ }

template[T: type] where (hasEq(T))
public func assertEq(left: &const T, right: &const T, msg: &const string = "") -> void { /* ... */ }
template[T: type] where (hasEq(T))
public func assertNe(left: &const T, right: &const T, msg: &const string = "") -> void { /* ... */ }
template[T: type] where (hasLt(T))
public func assertLt(left: &const T, right: &const T, msg: &const string = "") -> void { /* ... */ }
template[T: type] where (hasLe(T))
public func assertLe(left: &const T, right: &const T, msg: &const string = "") -> void { /* ... */ }
template[T: type] where (hasGt(T))
public func assertGt(left: &const T, right: &const T, msg: &const string = "") -> void { /* ... */ }
template[T: type] where (hasGe(T))
public func assertGe(left: &const T, right: &const T, msg: &const string = "") -> void { /* ... */ }

public func assertApproxEq(left: f64, right: f64, epsilon: f64 = 1e-9, msg: &const string = "") -> void { /* ... */ }
public func assertContains(haystack: &const string, needle: &const string, msg: &const string = "") -> void { /* ... */ }

template[T: type]
public func assertSome(opt: &const optional[T], msg: &const string = "expected optional to have value") -> void { /* ... */ }
template[T: type]
public func assertNone(opt: &const optional[T], msg: &const string = "expected optional to be empty") -> void { /* ... */ }
template[T: type, E: type]
public func assertOk(res: &const Result[T, E], msg: &const string = "expected Result.ok") -> void { /* ... */ }
template[T: type, E: type]
public func assertErr(res: &const Result[T, E], msg: &const string = "expected Result.err") -> void { /* ... */ }
```
