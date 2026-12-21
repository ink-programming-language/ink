# Ink 编译器架构实现索引

### arch-overview

**编译器分层管线、模块目录映射与设计总则** `[DONE]`

本目录定义 Ink 编译器前端、语义分析、高层语义 IR、包级语义元数据与代码生成的目标实现架构。所有语言语义、文法产生式、词法规则与标准库契约分别以[词法规则](../Ink-Lexical-Rules.md)、[预处理文法](../Ink-Preprocessor-Rules.bnf)、[主语言文法](../Ink-grammar-Rules.bnf)、[语义规范](../semantic/README.md)与[标准库](../std/README.md)为唯一事实来源（SSOT）；本目录只定义实现这些规则的 C++ 模块划分、类与字段、核心接口、状态机、确定性算法与诊断码映射，不复述或改写语言条款。当前实现进度见[项目说明](../../README.md)。

**目标编译管线**

```text
.ink 源码
  ──▶ frontend/tokenizer     (Layer 0 词法分析 → TokenizedBuffer)
  ──▶ frontend/preprocessor  (Layer 1 条件裁剪 → PreprocessedBuffer)
  ──▶ frontend/parser + ast  (Layer 2 语法分析 → ParsedUnit / AST)
  ──▶ sema                   (三层混合驱动语义分析 + 编译期求值 + 流敏感校验)
  ──▶ hir                    (单层定型与展开语义 IR → HirModule / HirFuncBody)
  ├──▶ inkmeta               (包级语义元数据原子落盘 → .inkmeta)
  └──▶ codegen               (目标专属 LLVM IR → AOT .o/.obj 或 InkVM MachineModule)
```

## 目录与 C++ 模块一一映射

`docs/architecture/` 的子目录结构与源码树 `src/include/ink/`、`src/lib/` 严格同构；测试目录遵循[仓库协作规范](../../AGENTS.md)的目录约定（既有前端测试按职责分置于 `src/testcase/{tokenizer,preprocessor,parser}`，不另建 `src/testcase/frontend/`）。

| 文档目录 | 头文件目录 | 实现目录 | CMake 目标 | C++ 命名空间 | 核心职责 |
| --- | --- | --- | --- | --- | --- |
| [frontend/](frontend/README.md) | `src/include/ink/frontend/` | `src/lib/frontend/` | `ink::frontend` | `ink::frontend`（及子命名空间 `tokenizer` / `preprocessor` / `parser` / `ast`） | 词法分析、Layer 1 条件预处理、Layer 2 主文法解析与不可变 AST |
| [sema/](sema/README.md) | `src/include/ink/sema/` | `src/lib/sema/` | `ink::sema` | `ink::sema` | 语义分析驱动、符号解析、声明展开、类型与布局、符号修饰、泛型单态化、类型检查与脱糖、流分析、编译期求值、反射与可达性 |
| [hir/](hir/README.md) | `src/include/ink/hir/` | `src/lib/hir/` | `ink::hir` | `ink::hir` | 单层定型语义 IR：规范类型表、布局表与目标栈字节计算、局部槽、清理作用域、结构化语句、定型表达式与 `HirBuilder` |
| [inkmeta/](inkmeta/README.md) | `src/include/ink/inkmeta/` | `src/lib/inkmeta/` | `ink::inkmeta` | `ink::inkmeta` | 独立编译与增量复用的 `.inkmeta` 逻辑模式、序列化器、按需加载器与二进制容器 |
| [codegen/](codegen/README.md) | `src/include/ink/codegen/` | `src/lib/codegen/` | `ink::codegen` | `ink::codegen` | 目标 LLVM ABI 降低、静态数据与无异常函数 LLVM IR 发射、后端发射与 `PackageCompiler`（当前优先面向 AOT 落地） |

> [!NOTE]
> `core`（`src/include/ink/core/`）、`target`（`src/include/ink/target/`，当前为纯头文件目录，计划独立为 `ink::target` CMake 接口目标）、`runtime`（`src/include/ink/runtime/`、`src/lib/runtime/`）、`backend/vm`（`src/include/ink/backend/vm/`）与 `backend/llvm_inkvm`（`src/include/ink/backend/llvm_inkvm/`）为既有基础层与后端层；VM 契约文档位于根目录的 `VM-*.md`（如 [VM 链接器](../VM-Linker.md)与[VM 调用约定](../VM-Calling-Convention.md)），不在本目录重复定义。

## 模块依赖 DAG（严格无环）

```mermaid
flowchart LR
    core["ink::core"]
    target["ink::target"]
    frontend["ink::frontend"]
    hir["ink::hir"]
    sema["ink::sema"]
    inkmeta["ink::inkmeta"]
    vm["ink::vm / ink::llvm_inkvm"]
    codegen["ink::codegen"]

    vm --> core
    frontend --> core
    frontend --> target
    hir --> core
    hir --> target
    hir --> frontend
    sema --> core
    sema --> target
    sema --> frontend
    sema --> hir
    inkmeta --> core
    inkmeta --> target
    inkmeta --> frontend
    inkmeta --> hir
    inkmeta --> sema
    codegen --> core
    codegen --> target
    codegen --> frontend
    codegen --> hir
    codegen --> sema
    codegen --> inkmeta
    codegen --> vm
```

- **硬依赖边界**：`ink::frontend` 与 `ink::target` 严格禁止依赖 `ink::hir`、`ink::sema`、`ink::inkmeta`、`ink::codegen`、`ink::vm` 或 `ink::llvm_inkvm`（对应 C++ 命名空间 `ink::backend::llvm_inkvm`；边界检查与测试同步要求见[前端边界](frontend/README.md#arch-frontend-boundary)）。
- **`ink::sema` 与 `ink::inkmeta` 的依赖反转**：`ink::sema` 通过抽象基类 [`ModuleInterface`](sema/session.md#arch-sema-session) 访问依赖包，不直接包含 `inkmeta` 头文件；`ink::inkmeta` 继承实现 [`InkMetaModuleProvider`](inkmeta/schema.md#arch-inkmeta-reuse)，由 [`PackageCompiler`](codegen/driver.md#arch-codegen-driver) 注入到 [`SemaSession`](sema/session.md#arch-sema-session)。
- **符号修饰、`sret` 判定与外部平台修饰归属**：平台外部符号修饰（`TargetContext::decorateExternalSymbol`）归属 `ink::target`（[`arch-sema-target`](sema/session.md#arch-sema-target)），目标 ABI 间接返回判定（`usesIndirectSretReturn`）与 Win32/Win64 参数字节后缀计算（`computeWin32ParamStackBytes`）归属 `ink::hir`（[`arch-hir-types`](hir/types.md#arch-hir-types)），确定性符号修饰器 [`SymbolMangler`](sema/types.md#arch-sema-mangler) 归属 `ink::sema`，使 `sema`、`inkmeta` 与 `codegen` 均按严格无环 DAG 复用，严禁反向依赖 `ink::codegen`。

## 全局工程实现契约

所有 `docs/architecture/` 中的类与接口设计严格遵守[仓库协作规范](../../AGENTS.md)与以下底层约束：

1. **零 C++ 异常**：全部自有模块在目标级关闭异常，禁止 `try`/`catch`/`throw`。可恢复错误统一通过 `std::expected<T, E>`、`std::optional<T>`、`bool` 或错误节点（如 `hir::SemTypeKind::Error`）配合 [`core::DiagnosticEngine`](../../src/include/ink/core/diagnostic/diagnostic_engine.h) 报告；内部不变量破坏及在 [`diagnostic_ice.def`](../../src/include/ink/core/diagnostic/diagnostic_ice.def) 登记的不可恢复错误通过 `reportICE` 触发终止（外部 `.inkmeta` 损坏、用户可配语义上限及代码生成 I/O 失败属 `DiagnosticClass::User`，绝不触发 ICE）。
2. **统一诊断与日志**：所有源码错误与告警经 `core::DiagnosticEngine` 发射，诊断码按域划分（既有域：`Tokenizer` `0x01` / `INK-T`、`Parser` `0x02` / `INK-P`、`VM` `0x04` / `INK-V`、`Preprocessor` `0x05` / `INK-PP`、`Core` `0x08` / `INK-C`；计划扩展域：`Semantic` `0x03` / `INK-S`、`InkMeta` `0x06` / `INK-M`、`CodeGen` `0x07` / `INK-G`，定义于 [`diagnostic.h`](../../src/include/ink/core/diagnostic/diagnostic.h)）。进程文本输出统一经 `spdlog`。
3. **Arena 平凡析构与确定性顺序**：`ASTArena` 与 `HirArena` 中的 AST/HIR 节点及切片均连续分配并满足 `std::is_trivially_destructible_v`；含 `std::string`/`std::vector` 等非平凡成员的语义详情表与常量池由 [`SemaSession`](sema/session.md#arch-sema-session) 容器统一持有与释放。跨模块顺序（重载、展开顺序、初始化钩子、接口索引、`.inkmeta` 写入）禁止依赖哈希表迭代顺序或指针地址，一律按展开序号、UTF-8 字节序或规范类型键排序。
4. **未决语言规则的显式留白**：对规范中标为 `[OPEN]` 的议题（[`basic-program-entry`](../semantic/01-basic-concepts.md#basic-program-entry)、[`basic-vis-consistency`](../semantic/01-basic-concepts.md#basic-vis-consistency)、[`Map` 全限定路径](../semantic/01-basic-concepts.md#basic-prelude-reserved)、[并发内存模型](../semantic/01-basic-concepts.md#basic-exec-order)、[`reserved-try`](../semantic/README.md#reserved-try)、[`reserved-yield`](../semantic/README.md#reserved-yield) 与[动态类型](../semantic/10-reflection.md#reflect-dynamic-type)），架构只预留清晰接口钩子并标注 `[OPEN]`，绝不擅自定案。
