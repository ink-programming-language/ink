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
| [02 类型与转换](02-types-and-conversions.md) | `type-` `conv-` `arith-` | 内置类型、标准库类型、别名、字面量推导、转换、算术与常量折叠 | P0 | `[DONE]` |
| [03 内存与生命周期](03-memory-and-ownership.md) | `mem-` `place-` `escape-` | 值与内联 RAII、`__deinit__`、`new`/`delete` 堆管理、破坏性 `move`、地点分类、可变性与不保证内存安全契约 | P0 | `[DONE]` |
| [04 调用与生命周期](04-calls-and-lifecycle.md) | `call-` `init-` `drop-` `closure-` | 参数传递（含模板 `forward` 转发模式与 `forward(expr)`）、重载决议、构造与确定性析构、`defer`、局部函数、闭包参数包捕获与类型推导 | P0 / P1 | `[DONE]` |
| [05 表达式与控制流](05-expressions-and-flow.md) | `op-` `iter-` `branch-` `flow-` | 运算符（含 `__deref__`、`__call__` 与引用下标）、可选链、结构化 `toString` 拼接、下标与集合、按值与引用迭代、`switch`、`#[noreturn]` 发散与分支结果类型 | P0 | `[DONE]` |
| [06 对象与接口](06-oop-and-interfaces.md) | `class-` `value-` `iface-` `extend-` | 继承、虚分派与虚析构、零 `vptr` 值类型、封闭式运行期 `interface` 与 `&Interface` / `*Interface` 存在类型、多接口合并与纯方法扩展 `extend` | P0 / P1 | `[DONE]` |
| [07 泛型](07-generics.md) | `gen-` | 两阶段检查、`where` 布尔断言、实参推导、参数包与值泛型 | P2 | `[DONE]` |
| [08 编译期与元编程](08-comptime-and-metaprog.md) | `ct-` `meta-` `attr-` `reflect-` | 物化、编译期控制流、预处理条件、资源上限、展开、`quote`、装饰器、属性与反射 | P2 | `[DONE]` |
| [09 布局与 FFI](09-layout-and-ffi.md) | `layout-` `ffi-` | 指针与胖指针槽位、记录/对齐（`#[align]`）/枚举布局、ABI、FFI 安全、外部链接与 AOT/VM 穿层边界 | P1 | `[DONE]` |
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
| `MutablePlace` | 具有持久存储且允许写入或绑定 `&T` 可变引用的左值地点 | [`place-category`](03-memory-and-ownership.md#place-category) |
| `ConstPlace` | 具有持久存储但禁止写入的只读左值地点 | [`place-category`](03-memory-and-ownership.md#place-category) |
| `Rvalue` | 无持久存储槽的临时值 | [`place-category`](03-memory-and-ownership.md#place-category) |
| `unmanaged` | 平凡可按位拷贝、可移动（非 `IsNonMovable`）、无内部可变性（非 `HasInteriorMut`）、无用户或递归析构函数（无 `__deinit__` / `__copy__`）、无虚表指针（无 `class`）、非引用/切片视图/裸 `Interface` 且非 `IsComptimeOnly` 的纯原生运行期值类型（含单槽 `*T` 与双槽 `*Interface` 指针；编译期查询原语 `std.builtin.isUnmanaged(T)`） | [`mem-unmanaged-def`](03-memory-and-ownership.md#mem-unmanaged-def) |
| RAII / `__deinit__` | `struct`、`class`（含虚析构）、`string` 与带捕获 `func(...) -> R` 的确定性作用域析构模型，配合破坏性 `move(expr)` 与可选 `__copy__` 管理资源；堆上动态对象由 `new` / `delete`、`std.core.allocArray` / `freeArray` 或标准库智能指针管理 | [`mem-class-raii`](03-memory-and-ownership.md#mem-class-raii) |
| `new` / `delete` | 单对象手动堆分配、Placement `new` 与确定性销毁语法：`new Type(args...)` 分配并构造单个 `Type` 返回 `*T`，`new[ptr] Type(args...)` 在已有未初始化槽位原地构造返回 `*T`，`delete expr` 销毁单个堆对象指针（含 `class` 虚析构与 `*Interface` 虚表 `delete_thunk`）并释放堆内存；动态长度堆数组由 `std.core.allocArray` / `freeArray` 提供 | [`mem-new-delete`](03-memory-and-ownership.md#mem-new-delete) |
| `IsComptimeOnly` | 仅限编译期使用的类型属性，包含此类成员的复合类型也受此限制 | [`ct-only-types`](08-comptime-and-metaprog.md#ct-only-types) |
| 封闭式运行期 `interface` | 专用于运行期动态多态（`&Interface` / `&const Interface` 与 `*Interface` / `*const Interface`）、仅含运行期实例方法且在类型主定义 `BaseClause` 中封闭实现的接口（零 `vptr` 支持 `struct` / `enum` / `union`，单 `vptr` 融入 `class` 虚表） | [`iface-polymorphism`](06-oop-and-interfaces.md#iface-polymorphism) |
| `std.core` | 随编译器默认加载的零依赖核心包（纯 Ink 源码，零 OS / 动态集合依赖），承载 `Range` 6 族、`swap`、`allocArray` / `freeArray` 及内置类型结构化协议扩展（`toString`、`__iter__` 等） | [`basic-prelude-builtin`](01-basic-concepts.md#basic-prelude-builtin) |
| 隐式 Prelude | 每个模块最外层自动挂载的词法作用域，自动导入 `std.builtin`、`std.core` 核心公开导出及指定上层标准库字面量桥接类型 | [`basic-prelude-builtin`](01-basic-concepts.md#basic-prelude-builtin) |

---

## 已废弃规则编号（禁止复用）

| 废弃编号 | 原所属文档 | 废弃原因 |
| :--- | :--- | :--- |
| `mem-move-destructive` | [03-memory-and-ownership.md](03-memory-and-ownership.md) | 历史重构阶段曾移除旧版移动规则，后续新版破坏性移动改由 [`mem-raii-move`](03-memory-and-ownership.md#mem-raii-move) 承载 |
| `mem-move-places` | [03-memory-and-ownership.md](03-memory-and-ownership.md) | 同上 |
| `mem-assign-overwrite` | [03-memory-and-ownership.md](03-memory-and-ownership.md) | 历史重构阶段废弃，后续新版覆盖赋值改由 [`mem-raii-assign`](03-memory-and-ownership.md#mem-raii-assign) 承载 |
| `drop-aggregate` | [04-calls-and-lifecycle.md](04-calls-and-lifecycle.md) | 历史重构阶段废弃，后续新版确定性聚合析构改由 [`drop-raii-aggregate`](04-calls-and-lifecycle.md#drop-raii-aggregate) 承载 |
| `escape-class-field-slice` | [03-memory-and-ownership.md](03-memory-and-ownership.md) | 历史重构阶段废弃（早期取消字段切片语句级留存禁令） |
| `extend-specialization` | [06-oop-and-interfaces.md](06-oop-and-interfaces.md) | 历史重构阶段取消包级 `extend` 偏序特化与精确交集覆盖检查；按类型分支特化改由函数体内的 `comptime if` 与 `typeInfo(T)` 表达 |
| `gen-where-subsumption` | [07-generics.md](07-generics.md) | 取消 `where` 约束范式展开与蕴含偏序消歧（Subsumption），`where (...)` 统一为实例化点求值的编译期布尔断言列表（见 [`gen-two-phase`](07-generics.md#gen-two-phase)） |
| `mem-class-gc` | [03-memory-and-ownership.md](03-memory-and-ownership.md) | 移除 GC 内存模型，`class` 改为 C++ 风格值/内联 RAII 与 `new` / `delete` 手动堆管理（见 [`mem-class-raii`](03-memory-and-ownership.md#mem-class-raii) 与 [`mem-new-delete`](03-memory-and-ownership.md#mem-new-delete)） |
| `mem-gc-cleanup` | [03-memory-and-ownership.md](03-memory-and-ownership.md) | 移除 GC 与 `GcCleanup` 清理队列，原生资源释放统一由确定性析构 `__deinit__`、`delete` 与 `defer` 承载（见 [`drop-raii-aggregate`](04-calls-and-lifecycle.md#drop-raii-aggregate)） |
| `match-exhaustiveness` | [05-expressions-and-flow.md](05-expressions-and-flow.md) | 移除运行期模式匹配（`match`），条件分支与离散常量多路分支分别由 `if` / `else` 与 [`switch`](05-expressions-and-flow.md#flow-switch) 承载 |
| `match-guard-or-reach` | [05-expressions-and-flow.md](05-expressions-and-flow.md) | 同上 |
| `match-eval-snapshot` | [05-expressions-and-flow.md](05-expressions-and-flow.md) | 同上 |
| `match-pattern-semantics` | [05-expressions-and-flow.md](05-expressions-and-flow.md) | 同上 |
| `ct-match` | [08-comptime-and-metaprog.md](08-comptime-and-metaprog.md) | 移除编译期模式匹配（`comptime match`），编译期分支统一使用 `comptime if` |
| `mem-unsafe-boundary` | [03-memory-and-ownership.md](03-memory-and-ownership.md) | 移除 `unsafe` 语法与内存安全边界机制，语言不保证内存安全，底层指针、无标签 `union` 读取与 FFI 直接可用（见 [`escape-ub-contract`](03-memory-and-ownership.md#escape-ub-contract)） |
| `mem-stack-only` | [03-memory-and-ownership.md](03-memory-and-ownership.md) | 移除 `IsStackOnly` 静态逃逸限制，语言不保证内存安全，悬垂借用属未定义行为（见 [`escape-ub-contract`](03-memory-and-ownership.md#escape-ub-contract)） |
| `escape-static-checks` | [03-memory-and-ownership.md](03-memory-and-ownership.md) | 移除过程内借用传播与静态逃逸检查，语言不保证内存安全（见 [`escape-ub-contract`](03-memory-and-ownership.md#escape-ub-contract)） |
| `escape-return-local` | [03-memory-and-ownership.md](03-memory-and-ownership.md) | 同上 |
| `escape-outer-slot` | [03-memory-and-ownership.md](03-memory-and-ownership.md) | 同上 |
| `escape-temp-array-slice` | [03-memory-and-ownership.md](03-memory-and-ownership.md) | 同上 |
| `escape-slice-raw-ptr` | [03-memory-and-ownership.md](03-memory-and-ownership.md) | 移除切片裸指针的 `unsafe` 与借用来源追踪规则，`asPtr()` / `asMutPtr()` 直接可用（见 [`type-builtin-compound`](02-types-and-conversions.md#type-builtin-compound)） |
| `escape-temp-ptr-capture` | [03-memory-and-ownership.md](03-memory-and-ownership.md) | 移除逃逸检查子规则；禁止对临时右值取 `&expr` 或绑定 `[&x = expr]` / `[&const x = expr]` 收归 [`type-builtin-compound`](02-types-and-conversions.md#type-builtin-compound) 与 [`closure-capture-ref`](04-calls-and-lifecycle.md#closure-capture-ref) |
| `flow-smart-cast` | [05-expressions-and-flow.md](05-expressions-and-flow.md) | 移除过程内流敏感控制流类型收窄（Smart Cast）；可空解包与多态向下转型统一由 `?.`、`orelse`、`dynCast`、`checkCast` 与 `is` 显式表达 |
| `iface-object-safety` | [06-oop-and-interfaces.md](06-oop-and-interfaces.md) | `interface` 收口为封闭式运行期动态多态接口，所有具体/已实例化 `interface` 均天然支持 `&Interface` / `*Interface` 存在类型，取消对象安全三条件区分（详见 [`iface-class-ref-self`](06-oop-and-interfaces.md#iface-class-ref-self)） |
| `iface-self-inheritance` | [06-oop-and-interfaces.md](06-oop-and-interfaces.md) | `interface` 取消独立 `Self` 与 `assoc`（编译期协议改由结构化方法 + `where` / `comptime func` 承载），不再区分 `Self` 依赖接口，亦不再限制非 `#[final] class` 实现编译期协议（详见 [`iface-class-ref-self`](06-oop-and-interfaces.md#iface-class-ref-self)） |
| `extend-orphan` | [06-oop-and-interfaces.md](06-oop-and-interfaces.md) | 取消事后 `extend T : Iface`、包级孤儿规则与包级一阶合一一致性检查；`interface` 实现封闭于类型主定义 `BaseClause`，`extend` 专用于导入级纯辅助方法扩展（详见 [`iface-polymorphism`](06-oop-and-interfaces.md#iface-polymorphism) 与 [`extend-methods`](06-oop-and-interfaces.md#extend-methods)） |
