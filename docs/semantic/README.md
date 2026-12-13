# Ink 语义规范（Ink Semantic Specification）

本目录定义 Ink 语言在 Layer 2 语法分析之后、进入 MIR / 后端降低之前的静态语义规则、类型系统契约、名称解析、内存模型与编译期求值边界，与 [Ink-grammar-Rules.bnf](../Ink-grammar-Rules.bnf) 和 [Ink-Preprocessor-Rules.bnf](../Ink-Preprocessor-Rules.bnf) 配套维护。

编译器内部实现架构（如 `SemaSession`、`QueryEngine`、`DefId`、属性两阶段解码管线等）独立记录于 [architecture.md](architecture.md)，与对外可见的语言规范正文解耦。

---

## 状态标记约定

- `[DONE]` 已拍定，可直接作为 `ink::semantic` 实现与测试用例编写依据。
- `[PARTIAL]` 主体规则已拍定，但文档内包含标注为 `[OPEN]` 的子项待后续阶段细化。
- `[OPEN]` 尚待专题讨论或进入对应开发阶段前敲定。

---

## 稳定规则编号约定

本规范为每条独立规则分配全局唯一、语义化、与章节位置无关的**稳定规则编号（Rule ID）**：

- **格式**：`<domain>-<topic>` 或 `<domain>-<topic>-<sub>`（纯小写 ASCII 字母、数字与连字符 `-`，如 `conv-implicit`、`mem-struct-copy`、`escape-return-local`）。
- **原生标题锚点**：每条规则以自身编号作为纯 Markdown 标题（`### <rule-id>` 或 `#### <rule-id>`），中文标题与状态标记置于紧随其后的首行；因此其原生标题锚点在 CLion、GitHub、VS Code 等所有 Markdown 阅读器中均严格等于 `#<rule-id>`，不依赖 HTML `<a id>`，且修改中文标题或 `[OPEN]` → `[DONE]` 状态时锚点不会失效。
- **稳定性**：
  - 规则编号不携带文件序号或章节序号；新增规则、调整章节顺序或跨文件迁移时，既有规则编号保持不变。
  - 已废弃的规则编号不得复用于其他语义规则。
- **跨文档与代码引用**：
  - 规范文档内部及文档之间统一通过规则编号互相引用（例如 [`mem-struct-copy`](03-memory-and-ownership.md#mem-struct-copy)），禁止使用易失效的“第 X 章第 Y 条”或 BNF 行号引用；引用语法规则时统一使用 [Ink-grammar-Rules.bnf](../Ink-grammar-Rules.bnf) 中的产生式名（如 `Argument`、`Param`、`UnaryExpr`）。
  - `ink::semantic` 实现注释、诊断文档及 `src/testcase/semantic/` 单元测试注释可直接标注对应规则编号（如 `// escape-return-local`），建立“规范 ↔ 实现 ↔ 测试”三向追踪。

### 编号域前缀总表

| 前缀 | 所属文档 | 覆盖范围 |
| :--- | :--- | :--- |
| `basic-*` | [01-basic-concepts.md](01-basic-concepts.md) | 程序模型、模块路径与循环导入、全局变量静态初始化与 `#[init]`、命名空间、作用域、声明上下文、Prelude、可见性、重载、执行序 |
| `type-*` / `conv-*` / `arith-*` | [02-types-and-conversions.md](02-types-and-conversions.md) | 内置/标准库类型边界、`void`、透明 `using` 类型别名、枚举判别值、字面量推导、隐式转换白名单、显式转换原语（`cast`/`dynCast`/`checkCast`/`constCast`/`ptrCast`）与 `implOf` 矩阵、整数与浮点算术溢出/IEEE 754 与常量折叠 |
| `mem-*` / `place-*` / `escape-*` | [03-memory-and-ownership.md](03-memory-and-ownership.md) | `class`/`struct`/`union` 内存模型、轻量值类型按位拷贝、`unmanaged` 四象限、地点分类与元组解构赋值、可变性、借用与逃逸 |
| `call-*` / `init-*` / `drop-*` / `closure-*` | [04-calls-and-lifecycle.md](04-calls-and-lifecycle.md) | 参数传递（值/`ref`/`const ref`）、调用点重载决议、构造与 `__init__`、`defer` 全延迟求值与 LIFO、局部函数非捕获与 `lambda` 闭包及类型推导 |
| `op-*` / `iter-*` / `match-*` / `branch-*` / `flow-*` | [05-expressions-and-flow.md](05-expressions-and-flow.md) | 运算符协议、复合赋值求值语义、可空运算与可选链（`?.`/`??`）、`string` 运算与 `ToString` 拼接脱糖、默认比较、数组/切片下标与集合字面量、`is`/`!is` 类型测试、`for-in` 协议、普通 `for` 循环与循环静态发散、模式匹配穷尽性/求值快照与解构、`IfExpr`/`MatchExpr` 结果类型、Smart Cast |
| `class-*` / `value-*` / `iface-*` / `extend-*` | [06-oop-and-interfaces.md](06-oop-and-interfaces.md) | `class` 继承、虚分派与 `super` 非虚静态分派、值类型无继承、`interface` 存在类型、对象安全、`Self` 依赖接口继承边界与多接口消歧、`extend` 包级孤儿规则、模板参数唯一推导约束、全范围查重、严格偏序特化与可见性 |
| `gen-*` | [07-generics.md](07-generics.md) | 两阶段模板检查、`where` 偏序消歧（Subsumption）、泛型实参推导、参数包与值泛型约束 |
| `ct-*` / `meta-*` / `attr-*` / `reflect-*` | [08-comptime-and-metaprog.md](08-comptime-and-metaprog.md) | 纯编译期类型、跨期物化、`comptime var`、`typeof`、`comptime match` / `comptime for`、阶段 0 预处理条件、`comptime` 上限与 IO、展开序、反射、统一 `Attribute`（含 14 个内置属性总表）与运行期 Tag/`#[reflect]` |
| `layout-*` / `ffi-*` | [09-layout-and-ffi.md](09-layout-and-ffi.md) | 指针/胖指针 ABI 与 GC 槽位、默认布局、`#[repr("C")]`、`#[packed]`、`#[tag(IntType)]` 与 `enum` 布局、FFI 安全类型与有效位型契约、`#[abi(...)]`、`#[linkImport]`/`#[linkExport]` |
| `arch-*` | [architecture.md](architecture.md) | 编译器 `ink::semantic` 内部数据结构、Query 引擎与处理管线契约 |

---

## 文档目录与路线图

| 文档 | 主题 | 优先级 | 状态 |
| :--- | :--- | :--- | :--- |
| [01-basic-concepts.md](01-basic-concepts.md) | 基础概念：模块、初始化序、命名空间、Prelude、可见性、重载与执行序 | P0 / P1 | `[PARTIAL]` |
| [02-types-and-conversions.md](02-types-and-conversions.md) | 类型系统、内置类型、字面量推导、隐式转换与整数算术 | P0 | `[DONE]` |
| [03-memory-and-ownership.md](03-memory-and-ownership.md) | 值/引用内存模型、轻量值拷贝、可变性、地点分类与借用逃逸 | P0 | `[DONE]` |
| [04-calls-and-lifecycle.md](04-calls-and-lifecycle.md) | 参数传递（`ref`/`const ref`）、重载决议、构造、`defer`、闭包与 Lambda 类型推导 | P0 / P1 | `[PARTIAL]` |
| [05-expressions-and-flow.md](05-expressions-and-flow.md) | 运算符协议、可空运算、`for-in`、普通 `for` 循环、模式匹配、分支结果类型与 Smart Cast | P0 | `[DONE]` |
| [06-oop-and-interfaces.md](06-oop-and-interfaces.md) | `class` 继承与虚分派、值类型接口、`interface` 对象安全与 `extend` | P0 / P1 | `[DONE]` |
| [07-generics.md](07-generics.md) | 泛型模板两阶段检查、`where` 偏序消歧与实参推导 | P2 | `[DONE]` |
| [08-comptime-and-metaprog.md](08-comptime-and-metaprog.md) | `comptime` 求值、反射、`quote`/`@decorator` 与统一 `Attribute` | P2 | `[DONE]` |
| [09-layout-and-ffi.md](09-layout-and-ffi.md) | 内存布局、`#[repr("C")]`、`#[packed]`、`#[tag(IntType)]` 与 FFI 外部链接 | P1 | `[DONE]` |
| [architecture.md](architecture.md) | `ink::semantic` 编译器内部架构与阶段占位契约 | P0–P2 | `[DONE]` |

### 预留特性路线图（待专题设计后独立成册）

#### reserved-try

**`try` 错误处理模型** `[OPEN]`

对应 [Ink-grammar-Rules.bnf](../Ink-grammar-Rules.bnf) `UnaryExpr` 中预留的 `try` 语法，暂留空待 Phase 8 专题拍板；Phase 1–7 内部占位契约见 [`arch-sema-hir-hooks`](architecture.md#arch-sema-hir-hooks)。定稿后独立升格为错误处理规范分册。

#### reserved-yield

**`yield` 协程 / 生成器** `[OPEN]`

暂留空，待 MIR 层就绪后再设计状态机切分规范；Phase 1–7 内部占位契约见 [`arch-sema-hir-hooks`](architecture.md#arch-sema-hir-hooks)。定稿后独立升格为协程规范分册。

---

## 核心术语表

| 术语 | 简明定义 | 规范主出处 |
| :--- | :--- | :--- |
| `MutablePlace` | 具有持久存储且允许写入或绑定 `ref` 的左值地点 | [`place-category`](03-memory-and-ownership.md#place-category) |
| `ConstPlace` | 具有持久存储但禁止写入的只读左值地点 | [`place-category`](03-memory-and-ownership.md#place-category) |
| `Rvalue` | 无持久存储槽的临时值 | [`place-category`](03-memory-and-ownership.md#place-category) |
| `unmanaged` | 不包含任何 GC 强引用（`class` / `string`）、动态 `interface`、闭包环境引用、`IsStackOnly` 视图 / 引用捕获或纯编译期类型（`IsComptimeOnly`）的运行期纯原生值类型（编译期查询原语 `std.builtin.isUnmanaged(T)`） | [`mem-unmanaged-def`](03-memory-and-ownership.md#mem-unmanaged-def) |
| `IsStackOnly` | 仅限栈上使用的非逃逸视图（`slice`/`mut_slice`）或引用捕获闭包类型属性，向包含它的复合值类型传染，禁止存入 `class` 字段、运行期全局变量、动态容器或擦除装箱闭包 | [`mem-stack-only`](03-memory-and-ownership.md#mem-stack-only) |
| `IsComptimeOnly` | 仅限编译期使用且会向包含它的复合类型传染的类型属性 | [`ct-only-types`](08-comptime-and-metaprog.md#ct-only-types) |
| 对象安全（Object Safety） | `interface` 允许直接作为运行期存在类型 `{data_ptr, vtable_ptr}` 使用的充要条件 | [`iface-object-safety`](06-oop-and-interfaces.md#iface-object-safety) |
| `Self` 依赖接口 | 除接收者 `self` 与纯关联类型投影基底 `Self.Assoc` 外，契约中出现独立 `Self`、不随 `class` 继承自动传递且非对象安全的 `interface` | [`iface-self-inheritance`](06-oop-and-interfaces.md#iface-self-inheritance) |
| 偏序消歧（Subsumption） | 基于 `where` 约束蕴含关系判定更特化模板或条件 `extend` 的可判定规则 | [`gen-where-subsumption`](07-generics.md#gen-where-subsumption) |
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
