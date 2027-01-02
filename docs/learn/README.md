# Ink 循序渐进学习指南

欢迎来到 **Ink** 编程语言学习教程。本目录按由浅入深、循序渐进（Step by Step）的路线组织，带你从零搭建环境、写出第一个命令行程序，一路深入到所有权与 RAII、接口多态、泛型约束、标准库实战、测试调试、编译期求值与元编程、反射、内存布局与 FFI，以及多线程并发、异步协程与生成器。

> [!NOTE]
> 本目录定位为**学习与实践教程**，侧重概念建立、设计动机、完整示例与常见误区排查。所有语言条款、标准库接口定义与工具链规格均以[语义规范](../semantic/README.md)、[标准库参考](../std/README.md)、[词法规则](../Ink-Lexical-Rules.md)、[主语言文法](../Ink-grammar-Rules.bnf)和[工具链架构](../architecture/toolchain/README.md)为单一事实来源（SSOT）；各章正文与文末均提供直达对应规范的链接。

---

## 学习路线图

```mermaid
flowchart TD
    S1["第一阶段：入门与语言基础<br/>01 入门 → 02 类型与运算 → 03 控制流与函数 → 04 模块与工程"]
    S2["第二阶段：内存、所有权与抽象体系<br/>05 复合类型与错误 → 06 所有权与 RAII → 07 闭包与协议 → 08 OOP/接口/扩展 → 09 泛型与参数包"]
    S3["第三阶段：标准库与工程质量<br/>10 标准库核心实战 → 11 测试、调试与质量工具"]
    S4["第四阶段：高级课题与系统底层<br/>12 条件编译与 Comptime → 13 元编程与装饰器 → 14 编译期/运行期反射 → 15 布局与 FFI → 16 并发、异步与生成器"]

    S1 --> S2 --> S3 --> S4
```

---

## 完整课程目录

### 第一阶段：入门与语言基础

零基础上手 Ink 的语法直觉、基础类型、控制流和工程结构。

| 章节 | 主题 | 核心内容 |
| --- | --- | --- |
| [第 01 章](01-getting-started.md) | 环境准备与第一个 Ink 程序 | 安装工具链、`ink new --bin`、`ink.toml` 与 `src/mod.ink`、`std.io` 输出、命令行参数、`inkc` 单文件编译、注释与文档注释 |
| [第 02 章](02-variables-types-and-operators.md) | 变量、基础类型与运算符 | `var` / `const` 深度不可变、标量与指针宽度整型、字面量规则与 `comptime_int`、显式 `cast[T]`、回绕与陷阱语义、元组/数组/切片/字符串/范围 |
| [第 03 章](03-control-flow-and-functions.md) | 控制流与函数 | `if`/`elif`/`else`（语句与表达式）、前置初始化头、`switch` 范围与枚举穷举、循环与 `for-in`、默认与命名实参、重载规则、引用传参与 `#[noreturn]` |
| [第 04 章](04-modules-packages-and-toolchain.md) | 模块、包管理与日常工程工具链 | 包目录映射、`import` / `from ... import` / 相对导入、模块级 `private` 可见性、工作区 `ink.toml` / `ink.lock`、全局初始化与 `#[init]`、`ink fmt` / `ink lint` / `ink doc` / `ink lsp` |

### 第二阶段：内存管理、所有权与抽象体系

掌握 Ink 最核心的系统编程模型：无 GC 的确定性 RAII、移动语义、闭包、接口多态、`extend` 与泛型。

| 章节 | 主题 | 核心内容 |
| --- | --- | --- |
| [第 05 章](05-structs-enums-unions-and-errors.md) | 结构体、枚举、联合体与错误处理 | `struct` 合成构造与方法、纯标量 `enum`、无标签 `union` 与平凡联合体、透明别名 `using`、无异常设计下的 `optional[T]`、`Result[T, E]` 与 `panic` 取舍 |
| [第 06 章](06-ownership-memory-and-lifecycle.md) | 内存模型、所有权、RAII 与生命周期 | 三类地点（`MutablePlace`/`ConstPlace`/`Rvalue`）、`unmanaged`、引用与原生指针、`?.` 与 `orelse`、`#[mutable]`、破坏性 `move` 与槽位恢复、四件套拷贝/赋值协议、`__construct__`/`__init__`/`__deinit__`、`defer`、`new`/`delete`、智能指针与 UB 契约 |
| [第 07 章](07-closures-and-operators.md) | 闭包（Lambda）与运算符重载协议 | `lambda` 显式捕获（值/移动/引用/初始化捕获）、匿名闭包 vs 双槽 `func` vs 单槽 `func_ptr`、类型推导、`__*__` 运算符协议、自定义下标双路径写回、`for-in` 迭代协议与集合字面量构造协议 |
| [第 08 章](08-oop-interfaces-and-extensions.md) | 面向对象、接口多态与类型扩展 | `class` 单继承与显式 `#[virtual]`/`#[override]`/`#[final]`、两阶段构造与虚表回退、切片与 `is`/`dynCast`/`checkCast`、零开销值类型 `interface` 胖指针、`extend` 扩展与分层查找 |
| [第 09 章](09-generics-and-constraints.md) | 泛型编程、约束与参数包 | `template[...]` 类型与值参数、布尔谓词 `where(...)`、两阶段检查与 SFINAE 边界、5 步模板推导、参数包 `Ts...` 与 `Pattern...`、`forward` 完美转发、严格不变性与特化惯用法 |

### 第三阶段：标准库与工程质量

把语言特性与标准库、测试和诊断工具结合，写出可维护的真实工程代码。

| 章节 | 主题 | 核心内容 |
| --- | --- | --- |
| [第 10 章](10-stdlib-collections-io-and-system.md) | 标准库核心实践 | Prelude 与 `sysroot = true` 依赖、`List`/`Map`/`Set` 与扩展集合、惰性 `Iter` 流水线与 `std.algo`、`std.fmt` 格式化与解析、JSON/Base64/Hex 编码、`std.io`/`std.fs`/`std.path`/`std.time`/`std.env`/`std.process`/`std.net`/`std.rand` |
| [第 11 章](11-testing-debugging-and-quality.md) | 测试体系、调试与代码质量 | `#[test]` 与 `std.test`、单元测试/集成测试/文档测试/UI 编译失败测试四套体系、`[test.cases]` 陷阱断言、`std.debug` 回溯、`#[allow(...)]`、DWARF/CodeView 调试视图、`ink meta` 与 `ink demangle` |

### 第四阶段：高级课题与系统底层

深入 Ink 的编译期计算、卫生元编程、反射、原生 ABI 互操作和现代并发异步模型。

| 章节 | 主题 | 核心内容 |
| --- | --- | --- |
| [第 12 章](12-comptime-and-conditional-compilation.md) | 条件编译与编译期计算（Comptime） | Layer 1 预处理 `#if` vs Layer 2 `comptime if`、`comptime const`/`var`/`func`/`comptime(...)`/`comptime { ... }`、`comptime for` 双路径展开、`typeof`、纯编译期类型与跨期物化规则、编译期文件沙箱与资源上限 |
| [第 13 章](13-metaprogramming-and-decorators.md) | 元编程：Quote、代码拼接、属性与装饰器 | `quote[CodeKind]` 9 种片段、`$(x)`/`$(xs)...`/`${ ... }`/`$#(...)`、多阶段转义 `$$(...)`、词法卫生、5 阶段展开顺序与 `declShape`、自定义 `attribute` 与 `decorator`（`Member`/`Augment`/`TopLevel`/`Wrap`/静态校验）、`std.derive` 实战 |
| [第 14 章](14-reflection.md) | 编译期与运行期反射 | `TypeKind` 与规范命名、`typeInfo(T)` 全量编译期反射与自定义属性记录借用、`#[reflect]` 运行期反射句柄、类型安全字段指针访问与边界、动态类型构建的 `[OPEN]` 现状说明 |
| [第 15 章](15-layout-ffi-and-interop.md) | 内存布局、ABI 与 C/C++ 互操作（FFI） | 默认布局与最小尺寸、虚表/接口表/胖指针 ABI、`#[repr("C")]`/`#[align(N)]`/`#[tag]`/`#[packed]` 与未对齐地点、调用约定与 C 变参、FFI 安全白名单、不透明类型、`#[linkImport]`/`#[linkExport]`、位有效性契约、`std.ffi` 与 `ink ffi` |
| [第 16 章](16-concurrency-async-and-generators.md) | 多线程并发、异步协程与生成器 | 并发内存模型与数据竞争、`std.concurrency` 线程/互斥锁/读写锁/同步通道、`std.atomic` 原子操作与内存序、`async`/`await`/`Task[T]` 与冷启动、结构化并发（`LocalExecutor`/`join`/`race`/`timeout`/`TaskGroup`/`MultiThreadExecutor`）、取消清理、`generator`/`async generator`/`for await` |

---

## 10 个核心设计印象（写给有其他语言经验的读者）

如果你熟悉 C++、Rust、Swift、Go 或 Python，先记住以下 10 条直觉，学习过程会顺畅很多：

1. **系统级 AOT，无 GC，无异常**：`struct` 和 `class` 都是内联值语义 + 确定性 RAII（`__deinit__`）；可恢复错误显式使用 `optional[T]` 和 `Result[T, E]`，不可恢复违约触发确定性运行期陷阱（Trap）。
2. **显式优于隐式**：没有隐式数值拓宽（`i32` 不能隐式转 `i64`）、没有隐式 `optional` 包装、没有 `as` 强转（`as` 只用于导入别名，转换一律写 `cast[T](x)` / `dynCast[T](p)` 等）、闭包禁止隐式捕获外层变量，捕获须显式写在捕获列表 `lambda[&x](...)` 中。
3. **泛型用方括号 `[]`，约束用布尔表达式 `where (...)`**：例如 `template[T: type] where (T is Display && isMovable(T))`，不使用 `<>`，也没有独立的 Trait Bound 语法。
4. **没有 `match`，没有 `unsafe` 块**：多路常量/范围/枚举分支用无隐式贯穿的 `switch`；原生指针、无标签 `union` 与 FFI 可直接使用，编译器对已知危险模式（移出后使用、锁守卫顺序、持锁挂起等）提供静态诊断，其余内存安全契约由程序员保证。
5. **引用和指针默认可变，加 `const` 变只读**：`&T` / `*T` 可写，`&const T` / `*const T` 只读；拥有型 `const` 变量具有深度不可变性（除非字段显式标 `#[mutable]`）。
6. **`private` 是模块级可见性**：所有顶层声明、复合类型成员与 `extend` 成员默认 `private`（`interface` 成员与 `enum` 变体恒继承宿主可见性），同一模块内的任意代码（包括自由函数和同模块 `extend`）均可访问，跨模块不可见。
7. **类方法默认非虚**：普通 `class` 实例方法默认非虚（`__deinit__` 隐式为虚析构除外），须显式标 `#[virtual]` 才参与动态分派；覆写基类虚方法或替换接口默认方法必须标 `#[override]`，实现无体接口抽象方法则禁止标 `#[override]`。
8. **值类型零开销实现 `interface`**：`struct` / `enum` / `union` 实现 `interface` 不增加对象尺寸、不插入 `vptr`；多态通过双槽胖指针视图 `&I` / `*I` 实现。
9. **一等编译期与卫生元编程**：`comptime` 解释器可直接执行常规函数、查询 `typeInfo(T)` 反射信息，并通过 `quote` + `$(...)` + `@decorator` 在编译期安全生成代码。
10. **统一工程入口是 `src/mod.ink`**：不论可执行程序还是库包，包根模块都是 `src/mod.ink`（而非 `main.ink` 或 `lib.ink`），由 `ink.toml` 管理依赖、`[features]` 与构建配置。

---

## 本教程中的约定说明

- **错误分类明确标注**：教程中的反例均会注明失败阶段与后果，严格区分四类现象：
  - **编译错误**：在词法、预处理、语法、语义检查或编译期求值阶段被拒绝，无法生成可执行产物。
  - **编译告警（Lint）**：允许通过编译，但提示潜在缺陷，可用 `#[allow(...)]` 或 CLI `-A` 抑制，也可用 `-D` 升级为错误。
  - **确定性运行期陷阱（Trap）**：语言明确要求在运行期中止进程的可预测失败（如整数除零、切片越界、对空 `optional` 调用 `.value()`）。
  - **未定义行为（UB）**：违反运行期契约且编译器不保证插入检查的情形（如解引用空指针、悬垂引用、数据竞争、跨 FFI 传入非法位模式）。
- **标准库依赖提示**：`std.builtin` 与 `std.core` 由编译器自动提供（其中 `std.core` 的非 Prelude 名称如 `Result` 需显式 `from std.core import Result;`）；其余上层标准库（如 `std.io`、`std.collections`、`std.task`）在工程项目中需先在 `ink.toml` 的 `[dependencies]` 中声明 `"std.<pkg>" = { sysroot = true }`，再于源码中 `import`。
- **动手验证**：鼓励边学边敲代码，使用 `ink new --bin playground` 建一个练习包，随时用 `ink run`、`ink check` 和 `ink test` 验证每一章的示例与练习题。

准备好了吗？让我们从 **[第 01 章：环境准备与第一个 Ink 程序](01-getting-started.md)** 开始！
