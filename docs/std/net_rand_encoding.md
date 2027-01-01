# 网络、随机数、Unicode、编码与派生宏

本页列出 `std.net`、`std.rand`、`std.unicode`、`std.encoding` 与 `std.derive` 的公开接口。

## 网络通信（std.net）

`std.net` 提供 IPv4/IPv6（含 RFC 5952 规范压缩格式化与 IPv4 映射地址解析）与套接字地址解析（严格端口十进制校验）、主机名解析、同步 TCP/UDP 套接字、异步读写接口 `AsyncReader`/`AsyncWriter`，以及基于 [`std.task.waitIoReady`](task.md#让出与定时等待) OS I/O Reactor 驱动的真非阻塞异步 TCP 与 UDP 套接字。

```ink
public interface AsyncReader {
    func read(&self, buf: mut_slice[u8]) -> Task[Result[usize, IoError]];
}

public interface AsyncWriter {
    func write(&self, buf: slice[u8]) -> Task[Result[usize, IoError]];
    func flush(&self) -> Task[Result[tuple[], IoError]];
}

public struct Ipv4Addr : Display {
    public var octets: array[u8, 4];
    public static comptime const LOCALHOST: Ipv4Addr;
    public static comptime const UNSPECIFIED: Ipv4Addr;
    public static comptime const BROADCAST: Ipv4Addr;
    public static func parse(text: &const string) -> optional[Ipv4Addr] { /* ... */ }
    public func isLoopback(&const self) -> bool { /* ... */ }
    public func isUnspecified(&const self) -> bool { /* ... */ }
    public func isPrivate(&const self) -> bool { /* ... */ }
    public func toString(&const self) -> string { /* ... */ }
}

public struct Ipv6Addr : Display {
    public var octets: array[u8, 16];
    public static comptime const LOCALHOST: Ipv6Addr;
    public static comptime const UNSPECIFIED: Ipv6Addr;
    public static func fromSegments(a: u16, b: u16, c: u16, d: u16, e: u16, f: u16, g: u16, h: u16) -> Self { /* ... */ }
    public static func parse(text: &const string) -> optional[Ipv6Addr] { /* ... */ }
    public func segments(&const self) -> array[u16, 8] { /* ... */ }
    public func isLoopback(&const self) -> bool { /* ... */ }
    public func isUnspecified(&const self) -> bool { /* ... */ }
    public func toString(&const self) -> string { /* ... */ }
}

public struct IpAddr : Display {
    public static func v4(addr: Ipv4Addr) -> Self { /* ... */ }
    public static func v6(addr: Ipv6Addr) -> Self { /* ... */ }
    public static func parse(text: &const string) -> optional[IpAddr] { /* ... */ }
    public func isV4(&const self) -> bool { /* ... */ }
    public func isV6(&const self) -> bool { /* ... */ }
    public func asV4(&const self) -> optional[Ipv4Addr] { /* ... */ }
    public func asV6(&const self) -> optional[Ipv6Addr] { /* ... */ }
    public func toString(&const self) -> string { /* ... */ }
}

public struct SocketAddr : Display {
    public var ip: IpAddr;
    public var port: u16;
    public static func v4(a: u8, b: u8, c: u8, d: u8, port: u16) -> Self { /* ... */ }
    public static func v6(addr: Ipv6Addr, port: u16) -> Self { /* ... */ }
    public static func parse(text: &const string) -> optional[SocketAddr] { /* ... */ }
    public func toString(&const self) -> string { /* ... */ }
}

public enum Shutdown {
    case Read = 0, Write = 1, Both = 2;
}

public func lookupHost(host: &const string, port: u16) -> Result[List[SocketAddr], IoError] { /* ... */ }

#[noncopyable]
public struct TcpStream : Reader, Writer, Closer {
    public static func connect(addr: SocketAddr) -> Result[TcpStream, IoError] { /* ... */ }
    public static func connectTimeout(addr: SocketAddr, timeout: Duration) -> Result[TcpStream, IoError] { /* ... */ }
    public func localAddr(&const self) -> Result[SocketAddr, IoError] { /* ... */ }
    public func peerAddr(&const self) -> Result[SocketAddr, IoError] { /* ... */ }
    public func setNodelay(&self, nodelay: bool) -> Result[tuple[], IoError] { /* ... */ }
    public func setNonblocking(&self, nonblocking: bool) -> Result[tuple[], IoError] { /* ... */ }
    public func setReadTimeout(&self, timeout: optional[Duration]) -> Result[tuple[], IoError] { /* ... */ }
    public func setWriteTimeout(&self, timeout: optional[Duration]) -> Result[tuple[], IoError] { /* ... */ }
    public func shutdown(&self, how: Shutdown) -> Result[tuple[], IoError] { /* ... */ }
}

#[noncopyable]
public struct TcpListener : Closer {
    public static func bind(addr: SocketAddr, backlog: i32 = 128) -> Result[TcpListener, IoError] { /* ... */ }
    public func localAddr(&const self) -> SocketAddr { /* ... */ }
    public func setNonblocking(&self, nonblocking: bool) -> Result[tuple[], IoError] { /* ... */ }
    public func accept(&self) -> Result[tuple[TcpStream, SocketAddr], IoError] { /* ... */ }
}

#[noncopyable]
public struct UdpSocket : Closer {
    public static func bind(addr: SocketAddr) -> Result[UdpSocket, IoError] { /* ... */ }
    public func localAddr(&const self) -> SocketAddr { /* ... */ }
    public func setNonblocking(&self, nonblocking: bool) -> Result[tuple[], IoError] { /* ... */ }
    public func sendTo(&self, data: slice[u8], target: SocketAddr) -> Result[usize, IoError] { /* ... */ }
    public func recvFrom(&self, buf: mut_slice[u8]) -> Result[tuple[usize, SocketAddr], IoError] { /* ... */ }
}

#[noncopyable]
public struct AsyncTcpStream : AsyncReader, AsyncWriter, Closer {
    public static async func connect(addr: SocketAddr) -> Task[Result[AsyncTcpStream, IoError]] { /* ... */ }
    public static async func connectTimeout(addr: SocketAddr, dur: Duration) -> Task[Result[AsyncTcpStream, IoError]] { /* ... */ }
    public async func read(&self, buf: mut_slice[u8]) -> Task[Result[usize, IoError]] { /* ... */ }
    public async func write(&self, buf: slice[u8]) -> Task[Result[usize, IoError]] { /* ... */ }
    public async func flush(&self) -> Task[Result[tuple[], IoError]] { /* ... */ }
    public async func writeAll(&self, data: slice[u8]) -> Task[Result[tuple[], IoError]] { /* ... */ }
    public func localAddr(&const self) -> Result[SocketAddr, IoError] { /* ... */ }
    public func peerAddr(&const self) -> Result[SocketAddr, IoError] { /* ... */ }
    public func setNodelay(&self, nodelay: bool) -> Result[tuple[], IoError] { /* ... */ }
    public func shutdown(&self, how: Shutdown) -> Result[tuple[], IoError] { /* ... */ }
    public func intoSplit(self) -> tuple[AsyncTcpReadHalf, AsyncTcpWriteHalf] { /* ... */ }
}

#[noncopyable]
public struct AsyncTcpReadHalf : AsyncReader {
    public async func read(&self, buf: mut_slice[u8]) -> Task[Result[usize, IoError]] { /* ... */ }
    public func localAddr(&const self) -> Result[SocketAddr, IoError] { /* ... */ }
    public func peerAddr(&const self) -> Result[SocketAddr, IoError] { /* ... */ }
}

#[noncopyable]
public struct AsyncTcpWriteHalf : AsyncWriter {
    public async func write(&self, buf: slice[u8]) -> Task[Result[usize, IoError]] { /* ... */ }
    public async func flush(&self) -> Task[Result[tuple[], IoError]] { /* ... */ }
    public async func writeAll(&self, data: slice[u8]) -> Task[Result[tuple[], IoError]] { /* ... */ }
    public func shutdown(&self, how: Shutdown) -> Result[tuple[], IoError] { /* ... */ }
    public func localAddr(&const self) -> Result[SocketAddr, IoError] { /* ... */ }
    public func peerAddr(&const self) -> Result[SocketAddr, IoError] { /* ... */ }
}

#[noncopyable]
public struct AsyncTcpListener : Closer {
    public static func bind(addr: SocketAddr, backlog: i32 = 128) -> Result[AsyncTcpListener, IoError] { /* ... */ }
    public func localAddr(&const self) -> SocketAddr { /* ... */ }
    public async func accept(&self) -> Task[Result[tuple[AsyncTcpStream, SocketAddr], IoError]] { /* ... */ }
}

#[noncopyable]
public struct AsyncUdpSocket : Closer {
    public static func bind(addr: SocketAddr) -> Result[AsyncUdpSocket, IoError] { /* ... */ }
    public func localAddr(&const self) -> SocketAddr { /* ... */ }
    public async func sendTo(&self, data: slice[u8], target: SocketAddr) -> Task[Result[usize, IoError]] { /* ... */ }
    public async func recvFrom(&self, buf: mut_slice[u8]) -> Task[Result[tuple[usize, SocketAddr], IoError]] { /* ... */ }
}
```

## 随机数与熵源（std.rand）

`std.rand` 提供 `Rng` 接口、高质量伪随机数生成器 `Xoshiro256` 与 `Pcg64`、操作系统密码学熵源 `OsRng`，以及无偏整数区间、浮点分布和洗牌抽样算法。

```ink
public interface Rng {
    func nextU64(&self) -> u64;
    func fillBytes(&self, dst: mut_slice[u8]) -> void;
}

public struct Xoshiro256 : Rng {
    public func __construct__(&self, seed: u64) -> void { /* ... */ }
    public static func fromSeed(seed: u64) -> Self { /* ... */ }
    public static func fromEntropy() -> Self { /* ... */ }
}

public struct Pcg64 : Rng {
    public func __construct__(&self, seed: u64, stream: u64 = 1) -> void { /* ... */ }
    public static func fromSeed(seed: u64, stream: u64 = 1) -> Self { /* ... */ }
    public static func fromEntropy() -> Self { /* ... */ }
}

public struct RandError : Error {
    public func message(&const self) -> string { /* ... */ }
    public func code(&const self) -> i32 { /* ... */ }
}

public struct OsRng : Rng {
    public func __construct__(&self) -> void { /* ... */ }
    public func tryFillBytes(&const self, dst: mut_slice[u8]) -> Result[tuple[], RandError] { /* ... */ }
}

public func fillOsBytes(dst: mut_slice[u8]) -> Result[tuple[], RandError] { /* ... */ }
public func nextU32(rng: &Rng) -> u32 { /* ... */ }
public func nextBool(rng: &Rng) -> bool { /* ... */ }
public func nextF32(rng: &Rng) -> f32 { /* ... */ }
public func nextF64(rng: &Rng) -> f64 { /* ... */ }
public func rangeU64(rng: &Rng, low: u64, high: u64) -> u64 { /* ... */ }
public func rangeI64(rng: &Rng, low: i64, high: i64) -> i64 { /* ... */ }
public func rangeUsize(rng: &Rng, low: usize, high: usize) -> usize { /* ... */ }
public func rangeF64(rng: &Rng, low: f64, high: f64) -> f64 { /* ... */ }

template[T: type] where (isMovable(T))
public func shuffle(rng: &Rng, s: mut_slice[T]) -> void { /* ... */ }

template[T: type]
public func choose(rng: &Rng, s: slice[T]) -> *const T { /* ... */ }
```

`rangeU64`、`rangeI64` 与 `rangeUsize` 使用拒绝采样返回半开区间 `[low, high)` 内的无偏均匀整数。`shuffle` 执行原位 Fisher-Yates 洗牌。`Pcg64` 采用 128 位状态推进（PCG-XSL-RR-128/64）。`OsRng.fillBytes` 在操作系统熵源不可用时调用 `std.debug.panic` 而非静默填充零字节；需要可恢复错误处理时使用 `OsRng.tryFillBytes` 或 `fillOsBytes`。

## Unicode 编解码与分类（std.unicode）

```ink
public func validateUtf8(bytes: slice[u8]) -> Result[tuple[], Utf8Error] { /* ... */ }
public func encodeUtf8(ch: char, dst: mut_slice[u8]) -> usize { /* ... */ }
public func decodeUtf8At(bytes: slice[u8], offset: usize) -> optional[tuple[char, usize]] { /* ... */ }
public func isHighSurrogate(unit: u16) -> bool { /* ... */ }
public func isLowSurrogate(unit: u16) -> bool { /* ... */ }
public func encodeUtf16(s: &const string) -> List[u16] { /* ... */ }
public func decodeUtf16(units: slice[u16]) -> Result[string, Utf8Error] { /* ... */ }
public func encodeUtf32(s: &const string) -> List[u32] { /* ... */ }
public func decodeUtf32(codePoints: slice[u32]) -> Result[string, Utf8Error] { /* ... */ }

public func isWhitespace(ch: char) -> bool { /* ... */ }
public func isControl(ch: char) -> bool { /* ... */ }
public func isDecimalDigit(ch: char) -> bool { /* ... */ }
public func isUppercase(ch: char) -> bool { /* ... */ }
public func isLowercase(ch: char) -> bool { /* ... */ }
public func isAlphabetic(ch: char) -> bool { /* ... */ }
public func isAlphanumeric(ch: char) -> bool { /* ... */ }
public func toLowercaseChar(ch: char) -> char { /* ... */ }
public func toUppercaseChar(ch: char) -> char { /* ... */ }
public func toLowercase(s: &const string) -> string { /* ... */ }
public func toUppercase(s: &const string) -> string { /* ... */ }
public func trimWhitespace(s: &const string) -> string { /* ... */ }
```

`toLowercase` 支持上下文敏感的希腊语词尾 Sigma（`Σ` 按 Unicode SpecialCasing `Final_Sigma` 规则映射为 `ς` 或 `σ`）；单字符与字符串大小写转换覆盖 ASCII、Latin-1/Latin Extended、希腊语与西里尔语（含 `Ё`/`ё`）。

## 二进制与文本编码（std.encoding）

`std.encoding` 包含五个子模块并在包根提供常用类型别名：

| 子模块 | 公开能力 |
| --- | --- |
| `std.encoding.endian` | 大小端读写（`readU16Le`/`Be`、`readU32Le`/`Be`、`readU64Le`/`Be`、有符号及 `f32`/`f64` 变体与对应 `write*`）及边界检查流 `ByteReader`、`ByteWriter` |
| `std.encoding.hex` | `encode`、`encodeUpper`、`decode` 与 `HexError` |
| `std.encoding.base64` | RFC 4648 标准与 URL 安全编解码（严格校验非零尾部填充位）：`encode`、`encodeNoPad`、`encodeUrl`、`encodeUrlNoPad`、`decode`、`decodeUrl` 与 `Base64Error` |
| `std.encoding.url` | RFC 3986 百分号编解码 `percentEncode`、`percentDecode`，表单组件编解码 `encodeFormComponent`、`decodeFormComponent`，查询串 `parseQuery`、`encodeQuery` 与 `UrlError` |
| `std.encoding.json` | 严格 RFC 8259 JSON DOM `JsonValue`（标签联合表示与 `JsonKind`）、`parse`、`stringify`、`stringifyPretty`、`JsonError`，以及基于编译期反射的结构化编解码 `toJson[T]` 与 `fromJson[T]`（支持整数范围校验、浮点、定长数组、`optional[T]`、`List[T]`、结构体与枚举） |

```ink
// std.encoding.json 反射编解码接口
template[T: type]
public func toJson(value: &const T) -> JsonValue { /* ... */ }

template[T: type] where (isMovable(T))
public func fromJson(value: &const JsonValue) -> Result[T, JsonError] { /* ... */ }
```

## 编译期派生装饰器（std.derive）

`std.derive` 基于[装饰器](../semantic/08-comptime-and-metaprog.md#meta-decorator-slots)与[编译期反射](../semantic/10-reflection.md#meta-reflect-comptime)为自定义结构体或类自动生成协议实现与常用方法。

```ink
public decorator[target = [MetaTarget.Struct, MetaTarget.Class], role = DecoratorRole.Member]
deriveEq(_: TypeDeclInfo) -> Code[CodeKind.TypeMember] { /* ... */ }

public decorator[target = [MetaTarget.Struct, MetaTarget.Class], role = DecoratorRole.Augment]
deriveHash(_: TypeDeclInfo) -> TypeAugment { /* ... */ }

public decorator[target = [MetaTarget.Struct, MetaTarget.Class], role = DecoratorRole.Augment]
deriveDebug(_: TypeDeclInfo) -> TypeAugment { /* ... */ }

public decorator[target = MetaTarget.Struct, role = DecoratorRole.Member]
deriveClone(_: TypeDeclInfo) -> Code[CodeKind.TypeMember] { /* ... */ }

public decorator[target = MetaTarget.Struct, role = DecoratorRole.Member]
deriveDefault(_: TypeDeclInfo) -> Code[CodeKind.TypeMember] { /* ... */ }
```

| 装饰器 | 生成内容 |
| --- | --- |
| `@deriveEq` | 生成按实例字段声明顺序逐项比较的 `public func __eq__(&const self, other: &const Self) -> bool` |
| `@deriveHash` | 增补 `std.core.Hashable` 基接口并生成逐字段调用 `std.hash.hashInto` 的 `hash(&const self, hasher: &std.core.Hasher) -> void` |
| `@deriveDebug` | 增补 `std.core.Debug` 基接口并生成输出 `"规范类型名 { 字段: 调试值, ... }"` 的 `debugTo(&const self, out: &std.core.TextSink) -> void` |
| `@deriveClone` | 生成按字段拷贝或递归调用 `.clone()` 的 `public func clone(&const self) -> Self`（支持 `#[noncopyable]` 结构体） |
| `@deriveDefault` | 生成按字段零值、`defaultValue()` 或无参构造就地初始化的 `public static func defaultValue() -> Self` |
