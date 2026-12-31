# `ink::frontend` 前端模块架构

### arch-frontend-boundary

**前端子模块划分、依赖隔离与共享上下文** `[DONE]`

`ink::frontend` 对应 `src/include/ink/frontend/` 与 `src/lib/frontend/`，负责 Layer 0 词法分析、Layer 1 条件预处理与 Layer 2 主语言语法分析，产出只读 AST 与延迟片段 Token 树。

| 子目录 | 实现文档 | 入口与类型 | 规范出处 |
| --- | --- | --- | --- |
| `frontend/tokenizer/` | [词法分析器](tokenizer.md) | `tokenize`、`TokenizedBuffer`、`Token` | [词法规则](../../Ink-Lexical-Rules.md) |
| `frontend/preprocessor/` | [条件预处理器](preprocessor.md) | `preprocess`、`PreprocessorEnvironment`、`PreprocessedBuffer` | [预处理文法](../../Ink-Preprocessor-Rules.bnf)、[`ct-preprocess-cond`](../../semantic/08-comptime-and-metaprog.md#ct-preprocess-cond) |
| `frontend/parser/`、`frontend/ast/` | [主语言解析器与 AST 契约](parser.md) | `parse`、`parseCodeSlot`、`TokenCursor`、`ParsedUnit`、`ParsedCodeSlot`、`ASTContext` | [主语言文法](../../Ink-grammar-Rules.bnf) |

**依赖隔离边界**

- `ink::lexical` 仅依赖 `ink::core`、`utf8proc` 与 Clang `UnicodeCharSets.h`；`ink::frontend` 仅依赖 `ink::core`、`ink::target`、`ink::lexical` 与 LLVM Support（不得直接包含 Clang 私有头）。
- `ink::frontend`、`ink::lexical` 与 `ink::target` 禁止引入 `ink::hir`、`ink::sema`、`ink::inkmeta` 或 `ink::codegen` 的头文件或命名空间。
- [依赖检查脚本](../../../cmake/CheckFrontendDependencies.cmake)覆盖 `ink_core`、`ink_target`、`ink_lexical` 与 `ink_frontend`。配置时由 `ink_check_frontend_library_dependencies` 和 `ink_check_frontend_test_dependencies` 分别检查 CMake 目标图，包括经辅助目标引入的依赖。CTest 的 `FrontendDependencyBoundaryTest` 以 `-P` 模式执行 `ink_check_frontend_source_dependencies`，扫描头文件和源码中的 include 及命名空间引用。新增上层模块时同步扩展两处检查。运行库的边界见[架构总览](../README.md#目录与-c-模块一一映射)。
- 所有前端阶段共用 [`FrontendContext`](../../../src/include/ink/frontend/context.h)（借用 `core::SourceManager` 与 `core::DiagnosticEngine`），不在库内持有工具级会话状态。 `FrontendContext` 按值保存[本次请求](../sema/session.md#arch-sema-config)的 `FrontendConfigLimits`，含 `PreprocessorMaxNestingDepth` 和 `ParserMaxRecursionDepth`，以只读 `limits()` 提供给预处理器和解析器。默认值由 [`config.def`](../../../src/include/ink/core/config/config.def) 提供。
- 语法树在构造完成后对下游语义分析只读。`ParsedUnit` 和 `ParsedCodeSlot` 通过指向常量的指针发布节点，子节点引用和回放借用的表达式同样只读。下游统一经 [`QuoteSpliceEngine`](../sema/expand.md#arch-sema-quote-splice) 调用 [`parser::parseCodeSlot`](parser.md#arch-frontend-cursor) 回放 `Code[Kind]` 片段，绝不原地篡改原始 AST 节点。

### arch-frontend-name-pool

**名称驻留与并发访问** `[DONE]`

[`core::NamePool`](../../../src/include/ink/core/name/name_pool.h) 在进程单例内同步。所有入口共用一把锁，`intern` 独占，`find`、`text`、`contains`、`size` 在读锁内完成查找与视图获取。锁内调用私有无锁辅助函数，避免递归获取锁。已驻留的字串地址稳定且不可变，视图在解锁后继续有效。不得在锁内回调解析器或诊断消费者。

普通解析、quote 回放、元数据解码及 IDE 请求走相同入口。并行以不同递归上限编译两包，同时驻留相同和不同名称，交错查询原有视图，核对同名身份、文本和每包诊断与串行结果一致。
