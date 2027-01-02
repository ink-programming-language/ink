# Ink 标准库

各页用 Ink 源码列出核心数据结构和接口，`{ /* ... */ }` 表示省略函数体。片段可以省略私有字段和私有构造器。文件名不指定 Ink 模块路径。已有实现见 [`src/std`](../../src/std)。

## std.builtin

- [`slice[T]` 与 `mut_slice[T]`](builtin.md#切片) 的长度和首地址
- [`string`](string.md#字节视图) 的字节长度和只读视图
- [`optional[T]`](optional.md#可选值) 的构造、取值、更新、拷贝与赋值

## std.core

- [基础协议、结果类型与原始内存辅助](core.md#基础协议与结果类型)（`Result[T, E]`、`Ordering`、`Error`、`Hasher`、`Hashable`、`TextSink`、`Display`、`Debug`、`MaybeUninit[T]`、`ManuallyDrop[T]`、`Cell[T]`、`replace`/`forget`/`zeroed`、字节块复制比较填充与 `min`/`max`/`clamp`）
- [整数上下界](numeric.md#整数上下界)、[整数检查运算与位操作](numeric.md#整数检查运算与位操作)、[浮点常量与位模式](numeric.md#浮点常量与位模式)、[字符构造](numeric.md#字符构造)
- [字符串扩展](string.md#字符串扩展)、[`CharIterator`](string.md#字符迭代器)
- [数组长度](core.md#数组长度)、[指针运算](core.md#指针运算)、[无检查借用](core.md#无检查借用)
- [数组与切片迭代](core.md#数组与切片迭代)、[数组与切片的成员包含](core.md#成员包含)、[惰性迭代流水线 `Iter`](core.md#惰性迭代流水线-iter)
- [动态堆数组](memory.md#动态堆数组)、[槽位交换](memory.md#槽位交换)
- [范围类型](range.md#范围类型)、[范围包含](range.md#范围包含)、[范围迭代](range.md#范围迭代)
- [内置类型的 `toString()`](formatting.md#文本格式化)

## 上层标准库

以下各行用 `import` 后的规范包名标识根模块，对应清单见 [`src/std/std_build_manifest.json`](../../src/std/std_build_manifest.json)。包内查找见 [`basic-module-path`](../semantic/01-basic-concepts.md#basic-module-path)，构建输入见[标准库依赖](../architecture/toolchain/driver/inkc.md#arch-driver-bootstrap-identity)。

| 包与根模块 | 公开接口 |
| --- | --- |
| `std.atomic` | [内存序与线程栅栏](memory.md#内存序与线程栅栏)、[原子值 `Atomic[T]` 与 `AtomicPtr[T]`](memory.md#原子值) |
| `std.platform` | [宿主机平台、架构、路径/库后缀与 CPU 核数查询](system.md#宿主机平台查询stdplatform) |
| `std.debug` | [恐慌、断言、钩子与调用栈回溯](io_and_fmt.md#调试恐慌与回溯stddebug) |
| `std.hash` | [FNV-1a / FastHasher / SipHash / RandomState / SHA-256 与泛型散列](io_and_fmt.md#散列stdhash) |
| `std.memory` | [低层内存操作、分配器与智能指针](memory.md#低层内存操作与智能指针)（`Box`、`Rc`/`Weak`、`Arc`/`ArcWeak`、`PoolAllocator`）与[区域分配器 `Arena`](memory.md#区域分配器) |
| `std.fmt` | [`StringBuilder`、变参格式化与字符串切分拼接](io_and_fmt.md#文本格式化与解析stdfmt)及[`std.fmt.strconv` 解析与进制格式化](io_and_fmt.md#字符串与数值转换stdfmtstrconv) |
| `std.io` | [流协议、错误分类与辅助函数](io_and_fmt.md#统一输入输出stdio)、[标准流、缓冲器与内存流](io_and_fmt.md#标准流缓冲器与内存流) |
| `std.test` | [单元测试与集成测试断言辅助函数](io_and_fmt.md#测试断言stdtest) |
| `std.collections` | [集合](collections.md#集合类型)包括 [`List`](collections.md#列表)、[`Map`](collections.md#映射)、[`Set`](collections.md#元素集合) 与[扩展集合](collections.md#扩展集合)（`Deque`、`BinaryHeap`、`BTreeMap`、`BTreeSet`、`BitSet`），另见[通用接口](collections.md#通用接口)、[成员查询](collections.md#成员查询)、[迭代](collections.md#迭代)与[字面量构造](collections.md#字面量构造) |
| `std.algo` | [通用切片排序、查找、划分与选择算法](system.md#通用切片算法stdalgo) |
| `std.math` | [数学库的浮点取余 `fmod`](numeric.md#浮点取余)与[数学常量、初等函数及整数数学](numeric.md#数学常量初等函数与整数数学) |
| `std.time` | [`Duration`、`Instant`、`SystemTime` 与 `DateTime`](system.md#时间与日历stdtime) |
| `std.path` | [跨平台路径 `PathBuf` 与分隔符辅助函数](system.md#跨平台路径stdpath) |
| `std.fs` | [文件 `File`、`OpenOptions`、`Metadata` 与目录操作](system.md#文件系统stdfs) |
| `std.env` | [命令行参数、环境变量与工作目录查询](system.md#进程环境stdenv) |
| `std.process` | [`Command`、`Child`、`Output`、退出状态与进程控制](system.md#进程控制与子进程stdprocess) |
| `std.ffi` | [C ABI 别名、`CStr`/`CString`、UTF-16 转换与 `DynamicLibrary`](system.md#外部函数接口支持stdffi) |
| `std.concurrency` | [互斥锁与守卫](memory.md#互斥锁)（`RawMutex`/`Mutex[T]`）、[高级并发原语、OS 线程与同步通道](memory.md#高级并发原语与线程)（并重导出 `std.atomic` 原语） |
| `std.task` | [任务](task.md#任务)、[本地执行器](task.md#本地执行器)、[让出与定时等待](task.md#让出与定时等待)、[异步 I/O 协议](task.md#异步-io-协议与辅助函数)、[并发等待](task.md#并发等待)、[任务组](task.md#任务组)、[竞争等待](task.md#竞争等待)、[超时](task.md#超时)、[回调适配](task.md#回调适配)、[后台工作](task.md#后台工作)与[多线程执行器与异步同步/通道子模块](task.md#多线程执行器与异步同步原语)（`std.task.sync`、`std.task.channel`） |
| `std.iter` | [同步生成器](generator.md#同步生成器)、[同步迭代适配器](generator.md#同步迭代适配器)、[异步生成器](generator.md#异步生成器)与[惰性迭代流水线与集合扩展](generator.md#惰性迭代流水线与集合扩展) |
| `std.net` | [IP/套接字地址、DNS 解析、同步与异步 TCP/UDP](net_rand_encoding.md#网络通信stdnet) |
| `std.rand` | [`Rng`、`Xoshiro256`、`Pcg64`、`OsRng` 与无偏分布/洗牌](net_rand_encoding.md#随机数与熵源stdrand) |
| `std.unicode` | [UTF-8/16/32 编解码、字符分类与大小写映射](net_rand_encoding.md#unicode-编解码与分类stdunicode) |
| `std.encoding` | [大小端、Hex、Base64、URL 与 JSON（含反射编解码）](net_rand_encoding.md#二进制与文本编码stdencoding) |
| `std.derive` | [编译期派生装饰器 `@deriveEq`/`@deriveOrd`/`@deriveHash`/`@deriveDebug`/`@deriveDisplay`/`@deriveClone`/`@deriveDefault`](net_rand_encoding.md#编译期派生装饰器stdderive) |

## 语言文档

名称查找见[隐式 Prelude](../semantic/01-basic-concepts.md#basic-prelude-builtin)，内置原语和保留名称见[预声明清单](../semantic/01-basic-concepts.md#basic-prelude-reserved)。反射接口见[编译期反射](../semantic/10-reflection.md#meta-reflect-comptime)与[运行期反射](../semantic/10-reflection.md#reflect-runtime)。
