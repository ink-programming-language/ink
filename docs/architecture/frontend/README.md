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
- `ink::frontend` 与 `ink::target` **严禁**引入 `ink::hir`、`ink::sema`、`ink::inkmeta`、`ink::codegen`、`ink::vm` 或 `ink::backend::llvm_inkvm`（CMake 目标别名 `ink::llvm_inkvm`、头文件路径 `ink/backend/llvm_inkvm/`）的头文件或命名空间；当前 [`CheckFrontendDependencies.cmake`](../../../cmake/CheckFrontendDependencies.cmake) 分两步执行（同时覆盖 `ink_core` 与 `ink_frontend`）：配置期由 `ink_check_frontend_target_dependencies` 在 CMake 目标图中拦截 `ink_ir`/`ink_vm*`/`ink_runtime_stub*`/`ink_semantic`（计划同步补入 `ink_llvm_inkvm` 并纳入 `ink_target` 扫描根），CTest `FrontendDependencyBoundaryTest` 以 `-P` 脚本模式仅执行 `ink_check_frontend_source_dependencies` 源码文本扫描（额外拦截 `backend` 路径，计划同步将 `src/include/ink/target/` 纳入扫描根以防止 `preprocessor.h` 公开包含的 `target` 目录绕过边界检查）；新增 `hir`/`sema`/`inkmeta`/`codegen` 目标时须同步扩展上述两处检查。
- 所有前端阶段共用 [`FrontendContext`](../../../src/include/ink/frontend/context.h)（借用 `core::SourceManager` 与 `core::DiagnosticEngine`），不在库内持有工具级会话状态。
- 语法树在构造完成后对下游语义分析只读；下游统一经 [`QuoteSpliceEngine`](../sema/expand.md#arch-sema-quote-splice) 调用 [`Parser::parseCodeSlot`](../../../src/include/ink/frontend/parser/parser.h) 将 `Code[Kind]` 片段解析为新分配在会话 `ASTContext` 中的子树，绝不原地篡改原始 AST 节点。
