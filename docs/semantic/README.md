# Ink 语义规范（Ink Semantic Specification）

本目录规定 Ink 的名称解析、类型与转换、内存模型、求值行为和编译期边界。语法结构见[主语言文法](../Ink-grammar-Rules.bnf)和[预处理文法](../Ink-Preprocessor-Rules.bnf)。编译器内部设计单列于[架构契约](architecture.md)。

## 状态标记约定

状态只说明语言规则或架构设计的确定程度。编译器当前支持的功能见[项目说明](../../README.md)。

| 标记 | 含义 |
| --- | --- |
| `[DONE]` | 规则已确定，可据此实现并编写测试 |
| `[PARTIAL]` | 主体规则已确定，仍含标为 `[OPEN]` 的子项 |
| `[OPEN]` | 规则待确定 |

## 文档目录与路线图

| 分册 | 规则前缀 | 主要内容 | 优先级 | 状态 |
| --- | --- | --- | --- | --- |
| [01 基础概念](01-basic-concepts.md) | `basic-` | 模块路径、循环导入、`#[init]`、作用域、Prelude、可见性与求值顺序 | P0 / P1 | `[PARTIAL]` |
| [02 类型与转换](02-types-and-conversions.md) | `type-` `conv-` `arith-` | 内置类型、标准库类型、别名、字面量推导、转换、`implOf`、算术与常量折叠 | P0 | `[DONE]` |
| [03 内存与借用](03-memory-and-ownership.md) | `mem-` `place-` `escape-` | 值与引用、非移动增量 GC、受限清理队列、`unsafe` 安全边界、地点分类、可变性与逃逸 | P0 | `[DONE]` |
| [04 调用与生命周期](04-calls-and-lifecycle.md) | `call-` `init-` `drop-` `closure-` | 参数传递、重载决议、构造、`defer`、局部函数与闭包推导（含 `unsafe` 函数值） | P0 / P1 | `[DONE]` |
| [05 表达式与控制流](05-expressions-and-flow.md) | `op-` `iter-` `match-` `branch-` `flow-` | 运算符、可选链、`ToString` 拼接、下标与集合、迭代、模式匹配、分支与类型收窄 | P0 | `[DONE]` |
| [06 对象与接口](06-oop-and-interfaces.md) | `class-` `value-` `iface-` `extend-` | 继承、虚分派、对象安全、`Box[T]` 显式装箱、`Self` 依赖接口、`extend` 孤儿与无重叠检查 | P0 / P1 | `[DONE]` |
| [07 泛型](07-generics.md) | `gen-` | 两阶段检查、`where` 布尔断言、实参推导、参数包与值泛型 | P2 | `[DONE]` |
| [08 编译期与元编程](08-comptime-and-metaprog.md) | `ct-` `meta-` `attr-` `reflect-` | 物化、编译期控制流、预处理条件、资源上限、展开、`quote`、装饰器、属性与反射 | P2 | `[DONE]` |
| [09 布局与 FFI](09-layout-and-ffi.md) | `layout-` `ffi-` | 指针与 GC 槽位、记录与枚举布局、ABI、FFI 安全、外部链接与 AOT/VM 穿层边界 | P1 | `[DONE]` |
| [编译器内部架构](architecture.md) | `arch-` | `ink::semantic` 数据结构、查询引擎、处理流程与预留接口 | P0–P2 | `[DONE]` |

## 稳定规则编号约定

每条规则使用全局唯一的 Rule ID。编号格式为 `<domain>-<topic>[-<sub>…]`，至少两段，可追加任意多个子项。各段只含小写 ASCII 字母和数字，以单个连字符分隔。首段取自分册的规则前缀，预留特性使用 `reserved-`。例如 `conv-implicit`、`mem-struct-copy` 和 `arith-comptime-vs-fold`。

- Markdown 标题只写编号，下一段首行写中文标题与状态。**三级规则**（`### <rule-id>`）必须标注状态。**四级子规则**（`#### <rule-id>`）省略状态时继承所属三级规则的状态。没有上级规则，或与上级状态不同时，必须显式标注。
- **规则编号与章节位置无关**，不含文件序号或章节号，重排章节、修改中文标题或状态时保持不变。跨文件移动规则时保留编号，更新链接路径。已废弃编号禁止复用。
- 语义规则使用**编号链接**，如 [`mem-struct-copy`](03-memory-and-ownership.md#mem-struct-copy)。语法规则使用**产生式名**，如 `Argument`、`Param` 和 `UnaryExpr`。引用时禁止用章节序号或 BNF 行号代替规则名。实现、诊断和测试可用同一编号追踪规则。

## 预留特性

两项特性在 Phase 1–7 的处理方式见 [`arch-sema-hir-hooks`](architecture.md#arch-sema-hir-hooks)。各自定稿后独立成册。

### reserved-try

**`try` 错误处理模型** `[OPEN]`

主文法在 `UnaryExpr` 中预留 `try`，错误处理语义待 Phase 8 确定。

### reserved-yield

**`yield` 协程与生成器** `[OPEN]`

协程状态机的切分规则待 MIR 层就绪后确定。

---

## 核心术语表

| 术语 | 简明定义 | 规范主出处 |
| :--- | :--- | :--- |
| `MutablePlace` | 具有持久存储且允许写入或绑定 `ref` 的左值地点 | [`place-category`](03-memory-and-ownership.md#place-category) |
| `ConstPlace` | 具有持久存储但禁止写入的只读左值地点 | [`place-category`](03-memory-and-ownership.md#place-category) |
| `Rvalue` | 无持久存储槽的临时值 | [`place-category`](03-memory-and-ownership.md#place-category) |
| `unmanaged` | 专用于 `unsafe` 底层缓冲、原生资源句柄与 FFI 边界的纯原生值类型，不含任何 GC 强引用（`class` / `string`）、动态 `interface`、闭包环境引用、`IsStackOnly` 视图 / 引用捕获或纯编译期类型（编译期查询原语 `std.builtin.isUnmanaged(T)`） | [`mem-unmanaged-def`](03-memory-and-ownership.md#mem-unmanaged-def) |
| `unsafe` 安全边界 | 将原生裸指针运算、无标签 `union` 字段读取、FFI 外部调用及底层非安全原语显式隔离至 `unsafe { ... }` / `unsafe(...)` / `unsafe func` / `unsafe lambda` 的机制，保证纯 Safe 代码无内存未定义行为 | [`mem-unsafe-boundary`](03-memory-and-ownership.md#mem-unsafe-boundary) |
| `GcCleanup` 清理队列 | 非移动精确增量 GC 下的跨帧原生资源兜底清理机制：仅传递 `unmanaged` 原生句柄至主线程安全点队列执行纯静态清理，禁止对象复活 | [`mem-gc-cleanup`](03-memory-and-ownership.md#mem-gc-cleanup) |
| `IsStackOnly` | 仅限栈上使用的非逃逸视图（`slice`/`mut_slice`）或引用捕获闭包类型属性，包含此类成员的复合值类型也受此限制，禁止存入 `class` 字段、运行期全局变量、`mut_slice` 元素、动态容器或擦除装箱闭包 | [`mem-stack-only`](03-memory-and-ownership.md#mem-stack-only) |
| `IsComptimeOnly` | 仅限编译期使用的类型属性，包含此类成员的复合类型也受此限制 | [`ct-only-types`](08-comptime-and-metaprog.md#ct-only-types) |
| 对象安全（Object Safety） | `interface` 允许直接作为运行期存在类型 `{data_ptr, vtable_ptr}` 使用的充要条件 | [`iface-object-safety`](06-oop-and-interfaces.md#iface-object-safety) |
| `Box[T]` | `std.core` 提供的 `#[final]` GC 显式装箱类，用于在零隐式装箱原则下将值类型显式包装并转发至对象安全运行期存在类型及跨 AOT/VM 动态接口 | [`iface-polymorphism`](06-oop-and-interfaces.md#iface-polymorphism) |
| `Self` 依赖接口 | 除接收者 `self` 与纯关联类型投影基底 `Self.Assoc` 外，契约中出现独立 `Self`、仅允许值类型与 `#[final] class` 实现且非对象安全的 `interface` | [`iface-self-inheritance`](06-oop-and-interfaces.md#iface-self-inheritance) |
| `std.core` | 随编译器默认加载的零依赖核心包（纯 Ink 源码，零 OS / 动态集合依赖），承载语法脱糖直接依赖的核心类型、协议接口及内置类型核心实现 | [`basic-prelude-builtin`](01-basic-concepts.md#basic-prelude-builtin) |
| 隐式 Prelude | 每个模块最外层自动挂载的词法作用域，自动导入 `std.builtin`、`std.core` 核心公开导出及指定上层标准库字面量桥接类型 | [`basic-prelude-builtin`](01-basic-concepts.md#basic-prelude-builtin) |

---

## 已废弃规则编号（禁止复用）

| 废弃编号 | 原所属文档 | 废弃原因 |
| :--- | :--- | :--- |
| `mem-move-destructive` | [03-memory-and-ownership.md](03-memory-and-ownership.md) | `struct` 采用无析构轻量值类型模型，移除 `__deinit__` / `__copy__` 与破坏性 `move` |
| `mem-move-places` | [03-memory-and-ownership.md](03-memory-and-ownership.md) | 同上 |
| `mem-assign-overwrite` | [03-memory-and-ownership.md](03-memory-and-ownership.md) | 无用户析构函数后覆盖赋值退化为常规求值后写入 |
| `drop-aggregate` | [04-calls-and-lifecycle.md](04-calls-and-lifecycle.md) | 语言不设用户析构函数，无需复合值类型成员逆序析构 |
| `escape-class-field-slice` | [03-memory-and-ownership.md](03-memory-and-ownership.md) | 栈上 `slice` / `mut_slice`、`ref` 与 `[ref]` 闭包改由 GC StackMap 托管内部指针统一保活与随迁，取消 `class` 字段与 `string` 切片的语句级留存禁令；`asPtr()` / `asMutPtr()` 裸指针边界改由 [`escape-slice-raw-ptr`](03-memory-and-ownership.md#escape-slice-raw-ptr) 承载 |
| `extend-specialization` | [06-oop-and-interfaces.md](06-oop-and-interfaces.md) | 取消包级 `extend` 偏序特化与精确交集覆盖检查，统一收口为无重叠孤儿规则 [`extend-orphan`](06-oop-and-interfaces.md#extend-orphan)；按类型分支特化改由函数体内的 `comptime if` / `comptime match` 与 `typeInfo(T)` 表达 |
| `gen-where-subsumption` | [07-generics.md](07-generics.md) | 取消 `where` 约束范式展开与蕴含偏序消歧（Subsumption），`where (...)` 统一为实例化点求值的编译期布尔断言列表（见 [`gen-two-phase`](07-generics.md#gen-two-phase)） |
