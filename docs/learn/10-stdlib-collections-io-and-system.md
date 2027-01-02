# 第 10 章：标准库核心实践（集合、迭代、格式化与系统 I/O）

**学习目标**：
- 清晰掌握 Ink 标准库的分层导入规则（Prelude vs `std.core` vs `sysroot = true` 上层包）。
- 熟练使用 `std.collections` 中的 `List`、`Map`、`Set` 与扩展集合（`Deque`、`BinaryHeap`、`BTreeMap`、`BTreeSet`、`BitSet`）及自定义散列键。
- 掌握惰性函数式迭代流水线 `Iter[T]`（`std.core` + `std.iter`）与 `std.algo` 切片算法。
- 熟练使用 `std.fmt` 格式化与数值解析、`std.unicode`、`std.encoding`（JSON / Hex / Base64 / URL / 大小端）。
- 掌握系统编程常用库：`std.io`、`std.fs`、`std.path`、`std.time`、`std.env`、`std.process`、`std.net`、`std.rand`、`std.math`。

**前置知识**：[第 09 章：泛型编程、约束与参数包](09-generics-and-constraints.md)。

---

## 10.1 导航 `std.*`：哪些免导入，哪些要配 `ink.toml`？

在写业务代码前，先理清标准库的 3 层可见范围（详见[标准库索引](../std/README.md#上层标准库)与 [`basic-prelude-builtin`](../semantic/01-basic-concepts.md#basic-prelude-builtin)）：

| 层级 | 模块 | 是否需在 `ink.toml` 声明 | 源码中使用方式 |
| --- | --- | :---: | --- |
| **内建层** | `std.builtin` | 不需要 | 全部自动在 Prelude（标量、`string`、`slice`、`optional`、`move`、`cast` 等） |
| **核心层** | `std.core` | 不需要 | 命名空间与全部 `extend` 方法自动激活；仅 `Range*`、`swap`、`allocArray`、`freeArray` 进入无限定 Prelude；`Result`、`Ordering`、`Error`、`Display`、`Debug`、`Iter` 等须 `from std.core import Result;` 或 `std.core.Result` |
| **上层包** | `std.io`、`std.fmt`、`std.collections`、`std.fs`、`std.net`、`std.encoding`、`std.task` 等 25 个包 | **需要**：`"std.<name>" = { sysroot = true }` | 显式 `import` 或 `from ... import ...;` |

---

## 10.2 集合与散列：`std.collections` 与 `std.hash`

`std.collections` 中的所有容器均为 **`#[noncopyable]`** 独占所有权类型（传参请借用 `&const List[T]` / `&List[T]` 或显式 `move` / `.clone()`），且除 `BitSet` 外均支持类型化集合字面量（详见[标准库集合](../std/collections.md#集合类型)）：

```ink
from std.collections import List, Map, Set;
from std.io import printlnFmt;

func collectionsDemo() -> void {
    // 1. List[T]：动态连续数组
    var nums: List[i32] = [30, 10, 20];
    nums.push(40);
    nums.sort();                         // 原地内省排序 -> [10, 20, 30, 40]
    const last = nums.pop();             // optional[i32](40)

    // 2. Map[K, V]：保序哈希映射（按首次插入顺序迭代！）
    var ages: Map[string, i32] = ["alice": 30, "bob": 25];
    _ = ages.insert("carol", 28);

    // 注意：Map.get 返回 *const V（未命中为 nullptr），不是 optional！
    if (const p = ages.get("alice"); p != nullptr) {
        printlnFmt("alice is {}, last popped = {}", *p, last.valueOr(0));
    }

    for ((name, age) in ages) {
        printlnFmt("  {} => {}", name, age);
    }

    // 3. Set[T]：保序去重集合
    var tags: Set[string] = ["ink", "systems", "ink"];
    printlnFmt("unique tags = {}, has 'ink' = {}", tags.len(), "ink" in tags);
}
```

### 让自定义结构体作为 `Map` / `Set` 的键

`Map[K, V]` 与 `Set[T]` 只需 `K` 可移动且满足 `hasEq(K)`；为加速哈希定位，自定义键类型可实现 `std.core.Hashable` 并定义 `__eq__`（或直接用第 13 章的 `@deriveEq` + `@deriveHash` 自动生成！详见 [`std.hash`](../std/io_and_fmt.md#散列stdhash)）：

```ink
from std.core import Hashable, Hasher;
from std.hash import hashInto;

public struct GridPos : Hashable {
    public var x: i32;
    public var y: i32;

    public func __eq__(&const self, other: &const Self) -> bool {
        return self.x == other.x && self.y == other.y;
    }

    public func hash(&const self, hasher: &Hasher) -> void {
        hashInto(self.x, hasher);
        hashInto(self.y, hasher);
    }
}
```

> [!TIP]
> 除三大核心容器外，`std.collections` 还内置了双端队列 **`Deque[T]`**、最大优先队列 **`BinaryHeap[T]`**、有序映射/集合 **`BTreeMap[K, V]`** / **`BTreeSet[T]`** 和紧凑位向量 **`BitSet`**（详见[扩展集合](../std/collections.md#扩展集合)）。另注意：`Map` 默认使用确定性 SipHash 密钥以便支持 `comptime` 求值，处理不可信外部输入时可使用 `Map[K, V].withRandomState()` 抵御哈希碰撞攻击。

---

## 10.3 惰性迭代流水线（`Iter`）与切片算法（`std.algo`）

### 链式惰性流水线：`std.core.Iter[T]` + `std.iter`

数组、切片、有下界整型/字符 `Range*` 与集合均提供 `.iter()`（借用拷贝元素）；支持借用迭代的序列与集合按可变性提供 `.iterRef()` / `.iterMut()`（只读 `slice` 及 `Set`/`BTreeSet`/`BinaryHeap`/`BitSet` 不提供 `.iterMut()`）；拥有所有权的集合（`BitSet` 除外）另提供消费型 `.intoIter()`（移交所有权），返回一个零中间分配的惰性流水线 [`Iter[T]`](../std/core.md#惰性迭代流水线-iter)。如果同时 **`import std.iter;`**，还能激活依赖集合的高阶扩展方法 `collectList`、`collectSet`、`distinct`、`orderBy`、`groupBy`（详见[惰性流水线扩展](../std/generator.md#惰性迭代流水线与集合扩展)）：

```ink
import std.iter; // 激活 Iter 的 collectList / distinct / orderBy / groupBy 等扩展
from std.collections import List;
from std.io import printlnFmt;

func pipelineDemo() -> void {
    const raw: array[i32, 7] = [5, 2, 8, 2, 1, 9, 4];

    // 过滤偶数 -> 乘 10 -> 去重 -> 收集为 List[i32]
    const evens: List[i32] = raw.iter()
        .filter(lambda(x: &const i32) -> bool => (x % 2) == 0)
        .map(lambda(x: i32) -> i32 => x * 10)
        .distinct()
        .collectList();

    const total = evens.iter().sum();
    printlnFmt("evens.len = {}, sum = {}", evens.len(), total); // len=3 ([20, 80, 40]), sum=140
}
```

### 通用切片算法：`std.algo`

[`std.algo`](../std/system.md#通用切片算法stdalgo) 直接操作 `slice[T]` 与 `mut_slice[T]`（`array` 须切片为 `arr[..]` 或显式指定类型实参如 `sort[i32](arr)`，`List` 使用 `.asSlice()`/`.asMutSlice()`）：
- **排序与重排**：`sort`（内省排序）、`stableSort`（归并排序）、`sortBy`/`stableSortBy`、`reverse`、`rotateLeft`/`rotateRight`、`partition`、`nthElement`。
- **查找与比较**：`binarySearch`（命中返回 `Result.ok(index)`，未命中返回 `Result.err(insertPos)`）、`lowerBound`、`upperBound`、`minElement`、`maxElement`、`isSorted`。

---

## 10.4 格式化、字符串解析与编解码

### 1. `std.fmt` 格式化与 `StringBuilder`

[`std.fmt`](../std/io_and_fmt.md#文本格式化与解析stdfmt) 提供 `format`、`formatTo` 与可变缓冲区 `StringBuilder`：
- 占位符 `{}` 调用 `Display`（或内置默认格式），`{:?}` 调用 `Debug`；支持对齐宽度 `{:>8}`、`{:04}`、进制 `{:#x}`/`{:b}`/`{:o}`、浮点精度 `{:.2f}`；字面花括号写 `{{` / `}}`。
- 字符串解析位于 `std.fmt.strconv`（亦在 `std.fmt` 根重导出）：`parseI32`、`parseI64`、`parseU64`、`parseF64`、`parseBool`，严格校验空白与溢出并返回 `Result`（详见 [`std.fmt.strconv`](../std/io_and_fmt.md#字符串与数值转换stdfmtstrconv)）。
- 常用文本辅助：`std.fmt.split`、`join`、`replace`；Unicode 大小写与空白修剪见 [`std.unicode`](../std/net_rand_encoding.md#unicode-编解码与分类stdunicode)（`trimWhitespace`、`toLowercase`、`toUppercase`）。

```ink
from std.fmt import StringBuilder, format;
from std.fmt.strconv import parseI32;
from std.io import println;

func fmtDemo() -> void {
    var sb = StringBuilder();
    sb.pushStr("items: ");
    sb.pushInt(3);
    sb.pushStr(" -> ");
    sb.pushStr(format("hex={:#06x}, pi={:.2f}", cast[u32](255), 3.14159));
    println(sb.toString());

    var parsed = parseI32("1024");
    if (parsed.isOk()) {
        println(format("parsed = {}", parsed.take()));
    }
}
```

### 2. JSON 与二进制编解码：`std.encoding`

[`std.encoding`](../std/net_rand_encoding.md#二进制与文本编码stdencoding) 包含 5 个子模块：`endian`、`hex`、`base64`、`url` 和 `json`。其中 `std.encoding.json` 内置了基于编译期反射的结构化编解码 `toJson[T]` / `fromJson[T]`：

```ink
from std.encoding.json import fromJson, parse, stringifyPretty, toJson;
from std.io import println, printlnFmt;

public struct AppConfig {
    public var host: string;
    public var port: u16;
    public var debug: bool;
}

func jsonDemo() -> void {
    const cfg = AppConfig("127.0.0.1", 8080, true);
    const jsonVal = toJson(cfg);
    const text = stringifyPretty(jsonVal);
    println(text);

    const parsed = parse(text);
    if (parsed.isOk()) {
        var decoded = fromJson[AppConfig](parsed.value());
        if (decoded.isOk()) {
            const c = decoded.take();
            printlnFmt("Decoded: {}:{} (debug={})", c.host, c.port, c.debug);
        }
    }
}
```

---

## 10.5 I/O、文件系统、路径、时间、进程、网络与随机数

下面快速串联日常系统开发最常用的 10 个系统标准库包：

### 1. 文件与路径（`std.fs` + `std.path` + `std.io`）

`File` 实现了 `Reader`、`Writer`、`Seeker`、`Closer` 接口，且是 `#[noncopyable]` RAII 句柄，离开作用域自动关闭文件句柄（详见 [`std.fs`](../std/system.md#文件系统stdfs)、[`std.path`](../std/system.md#跨平台路径stdpath) 与 [`std.io`](../std/io_and_fmt.md#统一输入输出stdio)；`std.fs` 函数亦提供 `&const PathBuf` 重载）：

```ink
from std.fs import File, createDirAll, readToString, writeString;
from std.io import BufReader, printlnFmt;
from std.path import PathBuf;

func fileDemo() -> void {
    _ = createDirAll("notes");
    const p = PathBuf.fromString("notes").join("demo.txt");
    _ = writeString(p.asString(), "line 1\nline 2\n");

    // 方式一：一次性读入字符串
    const all = readToString(p.asString());
    if (all.isOk()) {
        printlnFmt("Full size = {} bytes", all.value().len());
    }

    // 方式二：带缓冲按行流式读取
    var opened = File.open(p.asString());
    if (opened.isOk()) {
        var reader = BufReader[File](opened.take());
        while (true) {
            var lineRes = reader.readLine();
            if (lineRes.isErr()) { break; }
            var opt = lineRes.take();
            if (!opt.hasValue()) { break; }
            printlnFmt("LINE: {}", opt.value());
        }
    }
}
```

### 2. 时间与计时（`std.time`）

[`std.time`](../std/system.md#时间与日历stdtime) 清晰区分单调时钟 `Instant`（用于耗时测量）与系统挂钟 `SystemTime` / `DateTime`（支持 RFC 3339 格式化与解析）：

```ink
from std.time import Instant, SystemTime;
from std.io import printlnFmt;

func timeDemo() -> void {
    const start = Instant.now();
    // ... 执行计算 ...
    const elapsed = start.elapsed();
    const utc = SystemTime.now().toUtcDateTime();
    printlnFmt("Elapsed = {} us, UTC = {}", elapsed.asMicros(), utc.toRfc3339());
}
```

### 3. 环境变量、平台查询与子进程（`std.env` / `std.platform` / `std.process`）

- [`std.env`](../std/system.md#进程环境stdenv)：`getVar("HOME")`、`currentDir()`、`tempDir()`、`args()`，并重导出 `std.platform` 的 `osName()`、`archName()`、`cpuCount()`。
- [`std.process`](../std/system.md#进程控制与子进程stdprocess)：`var cmd = Command("git"); const out = cmd.arg("--version").output();`（`arg(&self, ...)` 要求可变左值，故先绑定 `var cmd` 再链式调用）可安全并发排空子进程 stdout/stderr 避免管道死锁。

### 4. 网络、随机数与数学（`std.net` / `std.rand` / `std.math`）

- [`std.net`](../std/net_rand_encoding.md#网络通信stdnet)：同步 `TcpListener`/`TcpStream`/`UdpSocket` 与基于 OS I/O Reactor 的异步 `AsyncTcpListener`/`AsyncTcpStream`/`AsyncUdpSocket`（第 16 章实战）。
- [`std.rand`](../std/net_rand_encoding.md#随机数与熵源stdrand)：`Xoshiro256.fromEntropy()` / `Pcg64`、操作系统密码学熵源 `OsRng`、无偏区间抽样 `rangeU64`/`rangeI64` 与原位洗牌 `shuffle`。
- [`std.math`](../std/numeric.md#数学常量初等函数与整数数学)：编译期常量 `PI`/`E`/`SQRT_2`，浮点初等函数（`import std.math;` 激活 `x.sqrt()`、`x.sin()`、`x.fmod(y)` 等扩展），以及 `gcd`/`lcm`/`isqrt`/`approxEq`。

---

## 10.6 常见陷阱速查

| 误区 | 原因 | 正确做法 |
| --- | --- | --- |
| 写 `const v = map.get("k"); if (v.hasValue())` | 语义编译错误：`Map.get` 返回 `*const V`，不是 `optional[V]` | 用 `if (const p = map.get("k"); p != nullptr) { ... *p ... }` |
| 忘记 `import std.iter;` 直接调用 `.collectList()` | 语义编译错误：扩展方法未激活 | 加 `import std.iter;`（或使用 `Iter` 主定义的 `.collect[List[T]]()`） |
| 忘记在 `ink.toml` 声明 `"std.fs" = { sysroot = true }` | 编译错误：找不到包 `std.fs` | 所有上层 `std.*` 包均需在 `ink.toml` 中声明 `sysroot = true` |
| 用 `SystemTime` 测代码块耗时 | 系统挂钟可能因 NTP 校时回拨 | 测量耗时始终使用单调时钟 `Instant.now()` + `.elapsed()` |
| 向 `List` 借出元素引用（`const r: &i32 = list[0];`）或元素指针（`const p = &list[0];`）后再 `list.push(...)` | 运行期 UB：扩容会移动底层缓冲区使旧引用或指针悬垂 | 扩容完成后再借用，或通过下标索引访问 |

---

## 10.7 动手练习

1. **小项目：日志词频统计器**：创建一个工程，从命令行接收一个文本文件路径，用 `std.fs.File` + `BufReader[File]` 逐行读取，按空白切分单词并用 `Map[string, usize]` 统计频次，再用 `List` + `sortBy` 输出出现次数最多的前 5 个词。
2. **JSON 配置读写**：定义一个包含嵌套结构体与 `List[string]` 的配置类型，将其用 `std.encoding.json.toJsonStringPretty`（或 `toJson` + `stringifyPretty`）序列化写入磁盘，再读回并用 `parse` + `fromJson` 反序列化校验字段一致。

---

## 规范参考

- [标准库总览](../std/README.md#上层标准库)
- [集合 `std.collections`](../std/collections.md#集合类型)、[惰性流水线 `std.core.Iter`](../std/core.md#惰性迭代流水线-iter) 与 [`std.iter` 扩展](../std/generator.md#惰性迭代流水线与集合扩展)
- [`std.fmt`](../std/io_and_fmt.md#文本格式化与解析stdfmt)、[`std.io`](../std/io_and_fmt.md#统一输入输出stdio)、[`std.hash`](../std/io_and_fmt.md#散列stdhash)
- [`std.algo`](../std/system.md#通用切片算法stdalgo)、[`std.time`](../std/system.md#时间与日历stdtime)、[`std.path`](../std/system.md#跨平台路径stdpath)、[`std.fs`](../std/system.md#文件系统stdfs)、[`std.env`](../std/system.md#进程环境stdenv)、[`std.process`](../std/system.md#进程控制与子进程stdprocess)
- [`std.net`](../std/net_rand_encoding.md#网络通信stdnet)、[`std.rand`](../std/net_rand_encoding.md#随机数与熵源stdrand)、[`std.unicode`](../std/net_rand_encoding.md#unicode-编解码与分类stdunicode)、[`std.encoding`](../std/net_rand_encoding.md#二进制与文本编码stdencoding)、[`std.math`](../std/numeric.md#数学常量初等函数与整数数学)

---

上一章：[第 09 章：泛型编程、约束与参数包](09-generics-and-constraints.md) ｜ 下一章：[第 11 章：测试体系、调试与代码质量](11-testing-debugging-and-quality.md)
