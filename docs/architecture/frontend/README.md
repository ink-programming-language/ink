# `ink::frontend` 前端模块架构

### arch-frontend-boundary

**前端子模块划分、依赖隔离与共享上下文** `[DONE]`

`ink::frontend` 对应 `src/include/ink/frontend/` 与 `src/lib/frontend/`，负责 Layer 0 词法分析、Layer 1 条件预处理与 Layer 2 主语言语法分析，产出只读 AST 与延迟片段 Token 树。

| 子目录 | 实现文档 | 核心类 | 规范出处 |
| --- | --- | --- | --- |
| `frontend/tokenizer/` | [词法分析器](tokenizer.md) | `Tokenizer`、`TokenizedBuffer`、`Token` | [词法规则](../../Ink-Lexical-Rules.md) |
| `frontend/preprocessor/` | [条件预处理器](preprocessor.md) | `Preprocessor`、`PreprocessorEnvironment`、`PreprocessedBuffer` | [预处理文法](../../Ink-Preprocessor-Rules.bnf)、[`ct-preprocess-cond`](../../semantic/08-comptime-and-metaprog.md#ct-preprocess-cond) |
| `frontend/parser/`、`frontend/ast/` | [主语言解析器与 AST 契约](parser.md) | `Parser`、`TokenCursor`、`ParsedUnit`、`ParsedCodeSlot`、`ASTContext` | [主语言文法](../../Ink-grammar-Rules.bnf) |

**依赖隔离边界**

- `ink::frontend` 仅依赖 `ink::core`、`src/include/ink/target/`（当前为纯头文件目录，计划独立为 `ink::target` CMake 接口目标）、LLVM Support / Clang `UnicodeCharSets.h` 与 `utf8proc`。
- `ink::frontend` 与 `ink::target` 禁止引入 `ink::hir`、`ink::sema`、`ink::inkmeta` 或 `ink::codegen` 的头文件或命名空间。
- [依赖检查脚本](../../../cmake/CheckFrontendDependencies.cmake)目前覆盖 `ink_core` 与 `ink_frontend`。配置时由 `ink_check_frontend_target_dependencies` 检查 CMake 目标图，CTest 的 `FrontendDependencyBoundaryTest` 以 `-P` 模式执行 `ink_check_frontend_source_dependencies`，扫描头文件和源码中的 include 及命名空间引用。
- `preprocessor.h` 公开包含目标平台头文件，因此还需将 `src/include/ink/target/` 纳入源码扫描，并将 `ink_target` 纳入目标图检查。新增 `hir`、`sema`、`inkmeta` 或 `codegen` 目标时须同步扩展两处检查。
- 所有前端阶段共用 [`FrontendContext`](../../../src/include/ink/frontend/context.h)（借用 `core::SourceManager` 与 `core::DiagnosticEngine`），不在库内持有工具级会话状态。 `FrontendContext` 按值保存[本次请求](../sema/session.md#arch-sema-config)的 `FrontendConfigLimits`，含 `PreprocessorMaxNestingDepth` 和 `ParserMaxRecursionDepth`，以只读 `limits()` 提供给预处理器和解析器。默认值由 [`config.def`](../../../src/include/ink/core/config/config.def) 提供。
- 语法树在构造完成后对下游语义分析只读；下游统一经 [`QuoteSpliceEngine`](../sema/expand.md#arch-sema-quote-splice) 调用 [`Parser::parseCodeSlot`](../../../src/include/ink/frontend/parser/parser.h) 将 `Code[Kind]` 片段解析为新分配在会话 `ASTContext` 中的子树，绝不原地篡改原始 AST 节点。

### arch-frontend-name-pool

**名称驻留与并发访问** `[DONE]`

[`core::NamePool`](../../../src/include/ink/core/name/name_pool.h) 现要求外部同步。允许并发调用前，把同步边界收进该进程单例。所有入口共用一把锁，`intern` 独占，`find`、`text`、`contains`、`size` 在读锁内完成查找与视图获取。锁内调用私有无锁辅助函数，避免递归获取锁。已驻留的字串地址稳定且不可变，视图在解锁后继续有效。不得在锁内回调解析器或诊断消费者。

普通解析、quote 回放、元数据解码及 IDE 请求走相同入口。并行以不同递归上限编译两包，同时驻留相同和不同名称，交错查询原有视图，核对同名身份、文本和每包诊断与串行结果一致。
