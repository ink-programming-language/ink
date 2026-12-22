# Ink 工具链实现架构索引

### arch-toolchain-overview

**工具链分层架构、目录与模块映射、无环依赖 DAG** `[PARTIAL]`

本目录定义位于编译器核心库（[`ink::core`](../../../src/include/ink/core/diagnostic/diagnostic.h)、[`ink::target`](../sema/session.md#arch-sema-target)、[`ink::frontend`](../frontend/README.md#arch-frontend-boundary)、[`ink::hir`](../hir/README.md#arch-hir)、[`ink::sema`](../sema/README.md#arch-sema-overview)、[`ink::inkmeta`](../inkmeta/README.md#arch-inkmeta)、[`ink::codegen`](../codegen/README.md#arch-codegen)）之上的**工具链库层**与**命令行／常驻服务工具层**的目标实现架构。

所有语言规则、标准库接口、编译器核心类与 `.inkmeta` 格式分别以各自原有文档为唯一事实来源（SSOT）；本目录只定义工具链侧的模块划分、命令行参数、清单与锁文件格式、核心类与 C++23 接口、工具链诊断码及与既有编译管线的对接边界，不复述语言条款或底层编译器内部实现。

## 目录、库模块与可执行文件映射

本目录遵循[架构总览](../README.md#arch-overview)的同构约定：库头文件位于 `src/include/ink/toolchain/<sublib>/`，库实现位于 `src/lib/toolchain/<sublib>/`，各独立命令行与常驻服务入口位于 `src/tools/<tool>/`。

| 文档子目录 / 分册 | 库源码目录（`include` / `lib`） | CMake 库目标 | C++ 命名空间 | 对应可执行工具（`src/tools/`） | 核心职责 | 阶段 |
| --- | --- | --- | --- | --- | --- | --- |
| [diagnostics.md](diagnostics.md) | `core/diagnostic/`（共享扩展） | `ink::core` | `ink::core` | 全部工具共用 | `INK-D`/`INK-W`/`INK-L` 诊断域注册、统一退出码、公共 CLI 约定、JSON/SARIF 诊断格式化 | P0 |
| [driver/](driver/README.md) | `toolchain/driver/` | `ink::driver_options`、`ink::driver` | `ink::driver` | `inkc`、`ink-link` | 单包/单文件编译器驱动、目标三元组与 Sysroot 解析、程序核验、启动桩合成与原生链接/归档驱动 | P0 |
| [workspace/](workspace/README.md) | `toolchain/workspace/` | `ink::workspace_model`、`ink::workspace` | `ink::workspace` | `ink` | 统一工程入口与子命令分发、`ink.toml`/`ink.lock` 解析、包依赖 DAG、代际缓存管理与并发增量构建 | P0/P1 |
| [inspect/](inspect/README.md) | `toolchain/demangle/`、`toolchain/inspect/` | `ink::demangle`、`ink::inspect` | `ink::demangle`、`ink::inspect` | `ink-demangle`、`ink-meta` | 确定性符号反修饰、`.inkmeta` 容器检查/校验/转储、HIR 文本打印与跨版本 ABI Diff | P0 |
| [ide/](ide/README.md) | `toolchain/ide/`、`toolchain/lsp/` | `ink::ide`、`ink::lsp` | `ink::ide`、`ink::lsp` | `ink-lsp` | 协议无关增量语义分析、内存覆盖 VFS、布局与元编程展开预览、LSP 3.17 JSON-RPC 常驻服务 | P1 |
| [quality/](quality/README.md) | `toolchain/{fmt,lint,testing,docgen}/` | `ink::fmt`、`ink::lint`、`ink::testing`、`ink::docgen` | `ink::fmt`、`ink::lint`、`ink::testing`、`ink::docgen` | `ink-fmt`、`ink-lint`、`ink-test`、`ink-doc` | 无损源码格式化、扩展静态检查与自动修复、多类测试发现与执行、API 文档生成 | P1/P2 |
| [ecosystem/](ecosystem/README.md) | `toolchain/{ffigen,manager}/` | `ink::ffigen`、`ink::toolchain_mgr` | `ink::ffigen`、`ink::toolchain_mgr` | `ink-ffi`、`inkup`（及 `share/ink/debug/`） | C/C++ FFI 双向头文件生成、DWARF/CodeView 调试信息与调试器视图、多版本工具链与交叉 Sysroot 管理 | P2/P3 |

> [!NOTE]
> - 历史原型工具 `ink-tokenize` 不作为长期独立工具保留；分词、预处理、AST、展开后 AST、HIR 与 LLVM IR 的检查输出统一收敛到 [`inkc --emit`](driver/inkc.md#arch-driver-inkc)。历史命令行记录见 [`docs/command-line.md`](../../command-line.md)。
> - 依据[仓库协作规范](../../../AGENTS.md)，进程文本输出与日志统一经 `spdlog`，**每个 `src/tools/<tool>/` 可执行文件自行配置 stdout/stderr 对应的 `spdlog` logger 与 sink，不得在库层抽取公共 CLI 输出模块**；所有工具链库通过 `core::DiagnosticEngine`、`std::expected<T, E>` 或内存字符串/结构化结果交付数据。

## 工具链模块依赖 DAG（严格无环）

```mermaid
flowchart LR
    core["ink::core"]
    target["ink::target"]
    frontend["ink::frontend"]
    hir["ink::hir"]
    sema["ink::sema"]
    inkmeta["ink::inkmeta"]
    codegen["ink::codegen"]

    demangle["ink::demangle"]
    opts["ink::codegen_options"]
    spec["ink::driver_options"]
    model["ink::workspace_model"]
    driver["ink::driver"]
    workspace["ink::workspace"]
    inspect["ink::inspect"]
    fmt["ink::fmt"]
    lint["ink::lint"]
    ide["ink::ide"]
    lsp["ink::lsp"]
    testing["ink::testing"]
    docgen["ink::docgen"]
    ffigen["ink::ffigen"]
    tcmgr["ink::toolchain_mgr"]

    demangle --> core
    spec --> target
    spec --> sema
    spec --> opts
    model --> spec
    codegen --> opts
    driver --> spec
    driver --> codegen
    driver --> demangle
    workspace --> model
    workspace --> driver
    metacli["ink-meta"]
    metacli --> inspect
    metacli --> spec
    inspect --> inkmeta
    inspect --> demangle
    fmt --> frontend
    lint --> inkmeta
    ide --> inkmeta
    ide --> model
    ide --> fmt
    ide --> lint
    lsp --> ide
    lsp --> model
    testing --> workspace
    testing --> docgen
    docgen --> inkmeta
    ffigen --> inkmeta
    ffigen --> spec
    tcmgr --> core
    tcmgr --> target
```

**共享配置与工程图**

CMake 目标按头文件和实现依赖拆分，命名空间保持不变。头文件必须能单独包含，不能借完整驱动的聚合头间接取得配置。

- `ink::codegen_options` 是只含[代码生成选项枚举](../codegen/driver.md#arch-codegen-driver)的接口目标。`ink::driver_options` 提供 `driver::TargetSpecRequest`、`ResolvedTargetSpec`、`TargetSpecResolver`、`SysrootLocator`、`CrateType` 和 `ConfigLimitOverrides`。目标描述与解析只用平台和前端支持库，不构造 LLVM 目标机。
- `ink::workspace_model` 提供[清单、锁文件及源码发现](workspace/manifest.md#arch-workspace-manifest)、`WorkspaceGraph`、`BuildPlanOptions` 与 `WorkspaceResolver`。`ink::workspace` 增加缓存、回退、构建与链接执行。分析工具直接消费工程图。工作区形式的格式化由外层解析文件列表，`ink::fmt` 不读取工程图。
- 物理 ABI 比较统一使用 [`hir::TargetAbiClassifier`](../codegen/abi.md#目标-abi-分类结果)。构建检查遍历分析工具及其可执行入口的直接、传递、接口和私有链接依赖，包含可选 Clang 组件启用的配置。另做公开头独立编译，任何经完整驱动、调度器或后端组件绕回代码生成层的路径均须失败。

**关键依赖隔离约束**

1. **`ink::fmt` 隔离语义层**：仅依赖 `ink::core`、`ink::target` 与 `ink::frontend`，严禁引入 `hir`/`sema`/`inkmeta`/`codegen`，保证存在语义错误或缺失依赖包时仍可低延迟格式化。
2. **分析类库隔离代码生成层**：`ink::inspect`、`ink::lint`、`ink::ide`、`ink::lsp`、`ink::docgen` 与 `ink::ffigen` 均不得依赖 `ink::codegen` 或链接 LLVM 代码生成后端，降低静态体积与内存占用（`ink::ffigen` 的 C 头文件导入模块按构建选项独立链接 Clang 前端组件）。
3. **`ink::demangle` 零上层依赖**：仅依赖 `ink::core`，供 `ink::driver`、`ink::inspect` 及外部调试辅助共用，避免因反修饰引入整套 `ink::sema`。
4. **`ink::toolchain_mgr` 隔离编译管线**：仅依赖 `ink::core` 与 `ink::target`（用于目标三元组与平台规范化），不依赖前端或后端库。

---

### arch-toolchain-prereqs

**工具链对底层模块的前置接口扩展与 `[OPEN]` 语言依赖边界** `[PARTIAL]`

下列扩展归属既有基础/编译器模块，在对应工具链阶段落地前须按原模块归属补齐（本节仅登记接口契约索引，不覆盖原模块既有定义）：

| 目标底层模块 | 前置扩展项 | 消费方 | 归属文档与约束 |
| --- | --- | --- | --- |
| `ink::core` | [诊断域注册](diagnostics.md#arch-toolchain-diagnostics)、[诊断有效级别](diagnostics.md#arch-core-diagnostic-severity) | 全部工具、`ink::fmt`、`ink::lint`、`ink::ide` | [`core::TextEdit` 与结构化输出](diagnostics.md#arch-toolchain-cli-common) |
| `ink::target` | 补齐 [`arch-sema-target`](../sema/session.md#arch-sema-target) 所列 `TargetBackend`、`abiEnvironment()`、`abiFlags()`、`RiscV32`/`RiscV64` 与平台修饰，供 `TargetSpecResolver` 构造规范目标 | `ink::driver_options`、`ink::toolchain_mgr` | 唯一目标语义定义见 [`arch-sema-target`](../sema/session.md#arch-sema-target) |
| `ink::frontend` | 1. 在 `Tokenizer` 增加可选无损 Trivia 收集模式（记录空白、换行、行/块注释区间，零影响默认编译路径）；<br>2. 在 `Preprocessor` 增加可选非活跃 `#if`/`#elif`/`#else` 区间记录表 | `ink::fmt`、`ink::ide`、`ink::docgen` | 不改变 [`Ink-Lexical-Rules.md`](../../Ink-Lexical-Rules.md) 词法契约与 [`arch-frontend-boundary`](../frontend/README.md#arch-frontend-boundary) |
| `ink::sema` | 接入[语义查询取消协议](../sema/query.md#arch-sema-query-cancellation) | `ink::ide`、`ink::lsp` | [快照输入与发布](ide/analysis.md#arch-ide-snapshot-inputs) |
| `ink::codegen` & 根 `CMakeLists.txt` | 1. 落实 [多目标 LLVM 构建选项](../codegen/README.md#构建系统与前序模块前置接口约定) 并新增可选 `INK_ENABLE_LLD` 开关以支持内建 `lld` 链接器；<br>2. 新增 `DebugInfoEmitter`（封装 `llvm::DIBuilder` 发射 DWARF / CodeView） | `ink::driver`、`ink::workspace`、`ecosystem/debug.md` | 调试信息生成受 [无异常与优化护栏](../codegen/emit.md#arch-codegen-functions)约束 |

**显式保留的 `[OPEN]` 语言前置依赖**

下列工具链行为依赖语义或词法规范中尚未定案的规则；在对应语言规则转为 `[DONE]` 前，工具链架构仅预留抽象钩子并标为 `[OPEN]`，严禁在工具链实现中擅自定案：

| 未决议题 | 规范状态 | 受影响工具与钩子 |
| --- | --- | --- |
| 程序入口点（`main` 签名、命令行参数与退出码传递、异常终止清理） | [`basic-program-entry`](../../semantic/01-basic-concepts.md#basic-program-entry) `[OPEN]` | [`inkc --crate-type=bin`](driver/inkc.md#arch-driver-inkc)、[`ink-link --kind=exe`](driver/linker.md#arch-driver-linker)、[`ink run`](workspace/scheduler.md#arch-workspace-cli)、[`ink-test`](quality/testing.md#arch-quality-testing) 运行桩入口 |
| 文档注释词法或属性形式（如专用注释 Trivia vs `#[doc(...)]`） | `[OPEN]`（[`Ink-Lexical-Rules.md`](../../Ink-Lexical-Rules.md#3-注释) 当前不产出注释 Token） | [`ink-doc`](quality/docgen.md#arch-quality-docgen) 的 `DocCommentExtractor`、[`ink-lsp`](ide/analysis.md#arch-ide-analysis) 的 Hover 文档渲染、[`ink-test --doc`](quality/testing.md#arch-quality-testing) 提取器 |
| 单元测试声明标记协议（内置属性 vs `@test` 装饰器 + `#[init]` 注册） | `[OPEN]` | [`ink-test`](quality/testing.md#arch-quality-testing) 的 `TestDiscoveryHook` 与测试桩合成 |
| 外部扩展 Lint 名称在 `#[allow(...)]` 中的命名约定（防触发 [`INK-S9014`](../sema/diagnostics.md#语义告警与-lint-表-ink-s9000)） | `[OPEN]` | [`ink-lint`](quality/lint.md#arch-quality-lint) 与 [`arch-sema-lint-allow`](../sema/diagnostics.md#arch-sema-lint-allow) 的抑制联动 |

---

### arch-toolchain-roadmap

**分阶段实施路线** `[DONE]`

[`inkc --crate-type=dylib`](driver/inkc.md#arch-driver-inkc) 的交付方式与后续装载范围见 [`ink-link`](driver/linker.md#arch-driver-linker)。[`ink-meta diff`](inspect/meta.md#arch-inspect-diff) 的检查范围与 [`ffi-library-boundary`](../../semantic/09-layout-and-ffi.md#ffi-library-boundary) 的跨版本承诺分别定义。

1. **阶段 P0（最小闭环自举）**：落地 `ink::core` 诊断域与 JSON 输出、`ink::demangle`（`ink-demangle`）、`ink::driver`（`inkc`、`ink-link`）与 `ink::inspect`（`ink-meta`），先验收 `std.builtin` → `std.core` → 多包编译、包发布、启动计划核验、静态归档与 `.inkmeta` 审计。[程序入口](../../semantic/01-basic-concepts.md#basic-program-entry)确定后再验收完整可执行程序链接。
2. **阶段 P1（日常工程闭环）**：落地 `ink::workspace`（`ink` CLI 与 `ink.toml`/`ink.lock` 并行构建）、`ink::fmt`（`ink-fmt`）、`ink::testing`（`ink-test`，先接入 `ink::docgen` 的模型接口，文档测试受[前置依赖](#arch-toolchain-prereqs)约束）与 `ink::ide`/`ink::lsp`（`ink-lsp` 诊断、跳转、补全、悬停与 `#if` 灰显）。
3. **阶段 P2（深度工程与互操作）**：落地 `ink-lsp` 元编程展开与布局预览、`ink::lint`（`ink-lint` 与 `FixIt`）、`ink::docgen`（`ink-doc`）、`ink::ffigen`（`ink-ffi` 双向 C 绑定）与 `DebugInfoEmitter` + 调试器 Pretty-Printers。
4. **阶段 P3（多版本与交叉分发）**：落地 `ink::toolchain_mgr`（`inkup` 工具链与多目标预编译 Sysroot 管理）及远程包仓库发布流程。
