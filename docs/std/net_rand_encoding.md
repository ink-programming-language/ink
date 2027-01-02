# 网络、随机数、Unicode、编码与派生宏

本页列出 `std.net`、`std.rand`、`std.unicode`、`std.encoding` 与 `std.derive` 的公开接口。

## 网络通信（std.net）

`std.net` 提供 IPv4/IPv6（含 RFC 5952 规范压缩、§5 IPv4 映射混合格式 `::ffff:a.b.c.d` 与链路本地 `scopeId` 解析/格式化）与套接字地址解析（严格端口十进制校验）、同步与线程池异步主机名解析、同步 TCP/UDP 套接字、基于 [`std.task.waitIoReady`](task.md#让出与定时等待) OS I/O Reactor 驱动的真非阻塞异步 TCP 与 UDP 套接字，并重导出 [`std.task`](task.md#异步-io-协议与辅助函数) 的规范异步流接口 `AsyncReader` 与 `AsyncWriter`。

```ink
public using AsyncReader = std.task.AsyncReader;
public using AsyncWriter = std.task.AsyncWriter;

public struct Ipv4Addr : Display, Debug, Hashable {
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

public struct Ipv6Addr : Display, Debug, Hashable {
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

public struct IpAddr : Display, Debug, Hashable {
    public static func v4(addr: Ipv4Addr) -> Self { /* ... */ }
    public static func v6(addr: Ipv6Addr) -> Self { /* ... */ }
    public static func parse(text: &const string) -> optional[IpAddr] { /* ... */ }
    public func isV4(&const self) -> bool { /* ... */ }
    public func isV6(&const self) -> bool { /* ... */ }
    public func asV4(&const self) -> optional[Ipv4Addr] { /* ... */ }
    public func asV6(&const self) -> optional[Ipv6Addr] { /* ... */ }
    public func toString(&const self) -> string { /* ... */ }
}

public struct SocketAddr : Display, Debug, Hashable {
    public var ip: IpAddr;
    public var port: u16;
    public var scopeId: u32;
    public static func v4(a: u8, b: u8, c: u8, d: u8, port: u16) -> Self { /* ... */ }
    public static func v6(addr: Ipv6Addr, port: u16, scopeId: u32 = 0) -> Self { /* ... */ }
    public static func parse(text: &const string) -> optional[SocketAddr] { /* ... */ }
    public func toString(&const self) -> string { /* ... */ }
}

public enum Shutdown {
    case Read = 0, Write = 1, Both = 2;
}

public func lookupHost(host: &const string, port: u16) -> Result[List[SocketAddr], IoError] { /* ... */ }
public func asyncLookupHost(host: string, port: u16, pool: &const ThreadPool) -> Task[Result[List[SocketAddr], IoError]] { /* ... */ }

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
    public async func readExact(&self, buf: mut_slice[u8]) -> Task[Result[tuple[], IoError]] { /* ... */ }
    public async func readToEnd(&self) -> Task[Result[List[u8], IoError]] { /* ... */ }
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
    public async func readExact(&self, buf: mut_slice[u8]) -> Task[Result[tuple[], IoError]] { /* ... */ }
    public async func readToEnd(&self) -> Task[Result[List[u8], IoError]] { /* ... */ }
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

`std.rand` 提供 `Rng` 与密码学标记接口 `CryptoRng`、高质量伪随机数生成器 `Xoshiro256` 与 `Pcg64`、操作系统密码学熵源 `OsRng`，以及无偏半开/闭区间整数、浮点分布和洗牌抽样算法。

```ink
public interface Rng {
    func nextU64(&self) -> u64;
    func fillBytes(&self, dst: mut_slice[u8]) -> void;
}

public interface CryptoRng : Rng {}

public struct Xoshiro256 : Rng {
    public func __construct__(&self, seed: u64) -> void { /* ... */ }
    public static func fromSeed(seed: u64) -> Self { /* ... */ }
    public static func fromEntropy() -> Self { /* ... */ }
    public static func tryFromEntropy() -> Result[Self, RandError] { /* ... */ }
    public func jump(&self) -> void { /* ... */ }
    public func longJump(&self) -> void { /* ... */ }
}

public struct Pcg64 : Rng {
    public func __construct__(&self, seed: u64, stream: u64 = 1) -> void { /* ... */ }
    public static func fromSeed(seed: u64, stream: u64 = 1) -> Self { /* ... */ }
    public static func fromEntropy() -> Self { /* ... */ }
    public static func tryFromEntropy() -> Result[Self, RandError] { /* ... */ }
}

public struct RandError : Error, Display, Debug {
    public func message(&const self) -> string { /* ... */ }
    public func code(&const self) -> i32 { /* ... */ }
}

public struct OsRng : CryptoRng {
    public func __construct__(&self) -> void { /* ... */ }
    public func tryFillBytes(&const self, dst: mut_slice[u8]) -> Result[tuple[], RandError] { /* ... */ }
}

public func fillOsBytes(dst: mut_slice[u8]) -> Result[tuple[], RandError] { /* ... */ }
template[R: type] where (R is Rng) public func nextU32(rng: &R) -> u32 { /* ... */ }
template[R: type] where (R is Rng) public func nextBool(rng: &R) -> bool { /* ... */ }
template[R: type] where (R is Rng) public func nextF32(rng: &R) -> f32 { /* ... */ }
template[R: type] where (R is Rng) public func nextF64(rng: &R) -> f64 { /* ... */ }
template[R: type] where (R is Rng) public func rangeU64(rng: &R, low: u64, high: u64) -> u64 { /* ... */ }
template[R: type] where (R is Rng) public func rangeU64Inclusive(rng: &R, low: u64, high: u64) -> u64 { /* ... */ }
template[R: type] where (R is Rng) public func rangeI64(rng: &R, low: i64, high: i64) -> i64 { /* ... */ }
template[R: type] where (R is Rng) public func rangeI64Inclusive(rng: &R, low: i64, high: i64) -> i64 { /* ... */ }
template[R: type] where (R is Rng) public func rangeUsize(rng: &R, low: usize, high: usize) -> usize { /* ... */ }
template[R: type] where (R is Rng) public func rangeUsizeInclusive(rng: &R, low: usize, high: usize) -> usize { /* ... */ }
template[R: type] where (R is Rng) public func rangeF64(rng: &R, low: f64, high: f64) -> f64 { /* ... */ }

template[R: type, T: type] where (R is Rng && isMovable(T))
public func shuffle(rng: &R, s: mut_slice[T]) -> void { /* ... */ }

template[R: type, T: type] where (R is Rng)
public func choose(rng: &R, s: slice[T]) -> *const T { /* ... */ }
```

`rangeU64`/`rangeI64`/`rangeUsize` 返回无偏半开区间 `[low, high)`，`range*Inclusive` 返回无偏闭区间 `[low, high]`（含全类型边界）。`shuffle` 执行原位 Fisher-Yates 洗牌。`Pcg64` 采用 128 位状态推进（PCG-XSL-RR-128/64）。`OsRng.fillBytes` 在操作系统熵源不可用时调用 `std.debug.panic` 而非静默填充零字节；需要可恢复错误处理时使用 `OsRng.tryFillBytes`、`fillOsBytes` 或 `tryFromEntropy`。

## Unicode 编解码与分类（std.unicode）

`std.unicode` 基于内置 `utf8proc 2.9.0` 提供完整 Unicode 15.1 字符分类、显示宽度、规范化（NFC/NFD/NFKC/NFKD）、大小写映射与 Case Folding、UAX #29 字素簇分割以及 UTF-8/UTF-16（含 LE/BE 与有损解码）/UTF-32 编解码。

```ink
public comptime const UNICODE_VERSION: string; // "15.1.0"
public comptime const REPLACEMENT_CHAR: char;  // U+FFFD

public struct Utf16Error : Error, Display, Debug { /* index, msg */ }
public struct Utf32Error : Error, Display, Debug { /* index, codePoint, msg */ }

public enum GeneralCategory { /* Cn, Lu, Ll, Lt, Lm, Lo, Mn, Mc, Me, Nd, Nl, No, Pc, Pd, Ps, Pe, Pi, Pf, Po, Sm, Sc, Sk, So, Zs, Zl, Zp, Cc, Cf, Cs, Co */ }

public func validateUtf8(bytes: slice[u8]) -> Result[tuple[], Utf8Error] { /* ... */ }
public func encodeUtf8(ch: char, dst: mut_slice[u8]) -> usize { /* ... */ }
public func decodeUtf8At(bytes: slice[u8], offset: usize) -> optional[tuple[char, usize]] { /* ... */ }
public func isHighSurrogate(unit: u16) -> bool { /* ... */ }
public func isLowSurrogate(unit: u16) -> bool { /* ... */ }
public func encodeUtf16(s: &const string) -> List[u16] { /* ... */ }
public func decodeUtf16(units: slice[u16]) -> Result[string, Utf16Error] { /* ... */ }
public func decodeUtf16Lossy(units: slice[u16]) -> string { /* ... */ }
public func encodeUtf16Le(s: &const string) -> List[u8] { /* ... */ }
public func encodeUtf16Be(s: &const string) -> List[u8] { /* ... */ }
public func decodeUtf16Le(bytes: slice[u8]) -> Result[string, Utf16Error] { /* ... */ }
public func decodeUtf16Be(bytes: slice[u8]) -> Result[string, Utf16Error] { /* ... */ }
public func encodeUtf32(s: &const string) -> List[u32] { /* ... */ }
public func decodeUtf32(codePoints: slice[u32]) -> Result[string, Utf32Error] { /* ... */ }
public func encodeUtf32Le(s: &const string) -> List[u8] { /* ... */ }
public func encodeUtf32Be(s: &const string) -> List[u8] { /* ... */ }
public func decodeUtf32Le(bytes: slice[u8]) -> Result[string, Utf32Error] { /* ... */ }
public func decodeUtf32Be(bytes: slice[u8]) -> Result[string, Utf32Error] { /* ... */ }

public func generalCategory(ch: char) -> GeneralCategory { /* ... */ }
public func charWidth(ch: char) -> i32 { /* ... */ }
public func strWidth(s: &const string) -> usize { /* ... */ }
public func isWhitespace(ch: char) -> bool { /* ... */ }
public func isControl(ch: char) -> bool { /* ... */ }
public func isDecimalDigit(ch: char) -> bool { /* ... */ }
public func isUppercase(ch: char) -> bool { /* ... */ }
public func isLowercase(ch: char) -> bool { /* ... */ }
public func isAlphabetic(ch: char) -> bool { /* ... */ }
public func isAlphanumeric(ch: char) -> bool { /* ... */ }
public func toLowercaseChar(ch: char) -> char { /* ... */ }
public func toUppercaseChar(ch: char) -> char { /* ... */ }
public func toTitlecaseChar(ch: char) -> char { /* ... */ }
public func toLowercase(s: &const string) -> string { /* ... */ }
public func toUppercase(s: &const string) -> string { /* ... */ }
public func normalizeNfc(s: &const string) -> string { /* ... */ }
public func normalizeNfd(s: &const string) -> string { /* ... */ }
public func normalizeNfkc(s: &const string) -> string { /* ... */ }
public func normalizeNfkd(s: &const string) -> string { /* ... */ }
public func isNfc(s: &const string) -> bool { /* ... */ }
public func caseFold(s: &const string) -> string { /* ... */ }
public func eqIgnoreCase(a: &const string, b: &const string) -> bool { /* ... */ }
public func graphemes(s: &const string) -> List[string] { /* ... */ }
public func trimWhitespace(s: &const string) -> string { /* ... */ }
```

`toLowercase` 支持上下文敏感的希腊语词尾 Sigma（`Final_Sigma`），`toUppercase` 支持 SpecialCasing 展开（如 `ß -> SS` 及拉丁连字）。

## 二进制与文本编码（std.encoding）

`std.encoding` 包含五个子模块并在包根提供常用类型别名（`ByteReader`、`ByteWriter`、`EndianError`、`HexError`、`Base64Error`、`Url`、`UrlError`、`JsonError`、`JsonKind`、`JsonValue`、`ParseOptions`、`ToJson`）：

| 子模块 | 公开能力 |
| --- | --- |
| `std.encoding.endian` | 大小端读写（`readU16Le`/`Be`、`readU32Le`/`Be`、`readU64Le`/`Be`、有符号及 `f32`/`f64` 变体与对应 `write*`）及边界检查流 `ByteReader`、`ByteWriter` |
| `std.encoding.hex` | `encode`、`encodeUpper`、`decode`、`decodeBytes` 与 `HexError`（实现 `Display`/`Debug`） |
| `std.encoding.base64` | RFC 4648 标准与 URL 安全编解码（严格校验非零尾部填充位）：`encode`、`encodeNoPad`、`encodeUrl`、`encodeUrlNoPad`、`decode`、`decodeBytes`、`decodeStrict`、`decodeNoPad`、`decodeUrl`、`decodeUrlBytes`、`decodeUrlStrict`、`decodeUrlNoPad` 与 `Base64Error`（实现 `Display`/`Debug`） |
| `std.encoding.url` | RFC 3986 百分号编解码 `percentEncode`、`percentDecode`、`percentDecodeBytes`，WHATWG 表单组件编解码 `encodeFormComponent`、`decodeFormComponent`，查询串 `parseQuery`、`encodeQuery`，RFC 3986 `Url` 解析器与 `UrlError`（实现 `Display`/`Debug`） |
| `std.encoding.json` | 严格 RFC 8259 JSON DOM `JsonValue`（实现 `Display`/`Debug`，对象采用随机化 SipHash 抗 HashDoS，迭代析构防深层栈溢出）、`JsonKind`、`ParseOptions`、`parse`、`parseWithOptions`、`parseBytes`、`parseBytesWithOptions`、`stringify`、`stringifyPretty`、`JsonValue.tryFromFloat`、`JsonError`（含 `offset`/`line`/`column`，实现 `Display`/`Debug`）、自定义序列化接口 `ToJson`，以及基于编译期反射的结构化编解码 `toJson[T]`、`toJsonString[T]`、`toJsonStringPretty[T]`、`fromJson[T]` 与 `fromJsonString[T]` |

```ink
// std.encoding.json 自定义与反射编解码接口
public interface ToJson {
    func toJson(&const self) -> JsonValue;
}

public struct ParseOptions {
    public var maxDepth: usize;           // 默认 128
    public var rejectDuplicateKeys: bool; // 默认 false
}

template[T: type]
public func toJson(value: &const T) -> JsonValue { /* ... */ }
template[T: type]
public func toJsonString(value: &const T) -> string { /* ... */ }
template[T: type]
public func toJsonStringPretty(value: &const T, indent: usize = 2) -> string { /* ... */ }

template[T: type]
public func fromJson(value: &const JsonValue) -> Result[T, JsonError] { /* ... */ }
template[T: type]
public func fromJsonString(text: &const string) -> Result[T, JsonError] { /* ... */ }
```

`toJson` 与 `fromJson` 支持基础标量、`char`、`string`、`JsonValue`、定长数组、`tuple`、`optional[T]`、`List[T]`、`Map[string, V]`、`Set[T]`、公开字段结构体与枚举（序列化为变体名字符串，反序列化兼容变体名与数字判别值）。为保护类型封装，含非 `public` 实例字段的结构体在未实现 `ToJson` 时会被 `toJson`/`fromJson` 在编译期拒绝。

## 编译期派生装饰器（std.derive）

`std.derive` 基于[装饰器](../semantic/08-comptime-and-metaprog.md#meta-decorator-slots)与[编译期反射](../semantic/10-reflection.md#meta-reflect-comptime)为自定义结构体或类自动生成协议实现与常用方法（支持 `#[packed]` 类型与接口引用字段深拷贝）。

```ink
public decorator[target = [MetaTarget.Struct, MetaTarget.Class], role = DecoratorRole.Member]
deriveEq(_: TypeDeclInfo) -> Code[CodeKind.TypeMember] { /* ... */ }

public decorator[target = [MetaTarget.Struct, MetaTarget.Class], role = DecoratorRole.Member]
deriveOrd(_: TypeDeclInfo) -> Code[CodeKind.TypeMember] { /* ... */ }

public decorator[target = [MetaTarget.Struct, MetaTarget.Class], role = DecoratorRole.Augment]
deriveHash(_: TypeDeclInfo) -> TypeAugment { /* ... */ }

public decorator[target = [MetaTarget.Struct, MetaTarget.Class], role = DecoratorRole.Augment]
deriveDebug(_: TypeDeclInfo) -> TypeAugment { /* ... */ }

public decorator[target = [MetaTarget.Struct, MetaTarget.Class], role = DecoratorRole.Augment]
deriveDisplay(_: TypeDeclInfo) -> TypeAugment { /* ... */ }

public decorator[target = MetaTarget.Struct, role = DecoratorRole.Member]
deriveClone(_: TypeDeclInfo) -> Code[CodeKind.TypeMember] { /* ... */ }

public decorator[target = MetaTarget.Struct, role = DecoratorRole.Member]
deriveDefault(_: TypeDeclInfo) -> Code[CodeKind.TypeMember] { /* ... */ }
```

| 装饰器 | 生成内容 |
| --- | --- |
| `@deriveEq` | 生成按实例字段声明顺序逐项比较的 `public func __eq__(&const self, other: &const Self) -> bool` |
| `@deriveOrd` | 生成按实例字段声明顺序词典序比较的 `__lt__`、`__le__`、`__gt__`、`__ge__` 与 `cmp(&const self, other: &const Self) -> Ordering` |
| `@deriveHash` | 增补 `std.core.Hashable` 基接口并生成逐字段调用 `std.hash.hashInto` 的 `hash(&const self, hasher: &std.core.Hasher) -> void` |
| `@deriveDebug` | 增补 `std.core.Debug` 基接口并生成输出 `"规范类型名 { 字段: 调试值, ... }"` 的 `debugTo(&const self, out: &std.core.TextSink) -> void` |
| `@deriveDisplay` | 增补 `std.core.Display` 基接口并生成逐字段格式化输出的 `formatTo(&const self, out: &std.core.TextSink) -> void` |
| `@deriveClone` | 生成按字段拷贝或递归调用 `.clone()` 的 `public func clone(&const self) -> Self`（支持 `#[noncopyable]` 结构体） |
| `@deriveDefault` | 生成优先使用字段默认初始化表达式、否则按零值/`defaultValue()`/无参构造初始化的 `public static func defaultValue() -> Self` |
