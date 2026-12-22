# `ink::ide` 与 `ink::lsp` 增量分析与语言服务器架构

- **源码路径**：`src/include/ink/toolchain/{ide,lsp}/`、`src/lib/toolchain/{ide,lsp}/`、`src/tools/ink-lsp/`
- **CMake 目标**：库 `ink::ide`、`ink::lsp`；可执行文件 `ink-lsp`
- **依赖边界**见[工具链模块依赖图与隔离约束](../README.md#工具链模块依赖-dag严格无环)。

| 文档 | 内容与定位 |
| --- | --- |
| [`analysis.md`](analysis.md) | 协议无关增量分析内核：`VirtualFileSystem`、`AnalysisHost`、`AnalysisSnapshot`、失效传播与元编程/布局内省查询 |
| [`lsp.md`](lsp.md) | `ink-lsp` 参数、`JsonRpcTransport`、`LspServer`、LSP 3.17 能力映射与 `ink/*` 自定义协议扩展 |

---

### arch-ide-overview

**协议无关分析层与 LSP 传输层分离** `[DONE]`

语言服务按“语义查询引擎与传输协议解耦”原则拆分为两层：

1. **`ink::ide`** 不包含任何 JSON-RPC 或编辑器协议细节，直接基于 `core::SourceManager`、[`ink::frontend`](../../frontend/README.md#arch-frontend-boundary)、[`ink::sema`](../../sema/README.md#arch-sema-overview) 与 [`ink::inkmeta`](../../inkmeta/README.md#arch-inkmeta) 提供线程安全的不可变分析快照（`AnalysisSnapshot`），便于独立编写 C++ 单元测试与未来对接其他前端协议。
2. **`ink::lsp`** 负责 [文档坐标转换](lsp.md#文档坐标转换)、文件 URI 规范化、异步请求调度与取消、以及 JSON-RPC 2.0 帧编解码。
3. `ink::lsp` 将编辑器取消请求传给[语义查询](../../sema/query.md#arch-sema-query-cancellation)，收到取消结果时向等待响应的请求返回 `RequestCancelled`（`-32800`）。版本切换后的响应遵守[快照交付检查](analysis.md#arch-ide-snapshot-inputs)。
