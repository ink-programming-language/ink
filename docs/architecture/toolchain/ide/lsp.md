# `ink-lsp` 语言服务器协议适配与启动参数

- **源码路径**：`src/include/ink/toolchain/lsp/`（`transport.h`、`protocol_codec.h`、`lsp_server.h`）、`src/lib/toolchain/lsp/`、`src/tools/ink-lsp/`

---

### arch-ide-lsp

**`ink-lsp` 启动参数、LSP 3.17 能力映射与 `ink/*` 自定义扩展** `[DONE]`

## 命令行语法与参数表

> 公共选项（`-h`/`--help`、`-V`/`--version`）与 `spdlog` 通道隔离规则见[公共 CLI 契约](../diagnostics.md#arch-toolchain-cli-common)。`--target`、`--feature`、`--config`、`--sysroot` 的参数形式沿用 [`inkc`](../driver/inkc.md#arch-driver-inkc)。

工作区模式下，`LspServerOptions::FeatureRequests` 记录 `--feature` 的布尔请求。对选中根，真值写入 `BuildPlanOptions::ExtraFeatures`，假值写入 `RequiredDisabledFeatures`，统一交给[工作区求值](../workspace/manifest.md#arch-workspace-features)。只用[分析主机](analysis.md#增量失效与包边界策略)接收的工程图解析文件归属与包级配置。独立文件沿用 `inkc` 的注入方式。

```text
ink-lsp [OPTIONS]
```

| 参数 | 说明 |
| --- | --- |
| `--stdio` | 经 stdin/stdout 传输 JSON-RPC 2.0 帧（默认模式；stdout 严禁混入日志） |
| `--socket <HOST:PORT>` / `--pipe <NAME>` | 经 TCP 套接字或平台命名管道承载 JSON-RPC（便于远程与多编辑器调试） |
| `--workspace <DIR>` | 指定初始工作区根（通常由客户端 `initialize.rootUri` 提供） |
| `--log-file <PATH>` / `--log-level <trace\|debug\|info\|warn\|error>` | 将 `spdlog` 诊断日志写至指定文件与级别 |
| `--worker-threads <N>` | 后台查询线程池大小（默认按宿主核心数上限 4 线程） |
| `--memory-limit-mb <N>` | 限制缓存 AST/HIR 快照内存上限，超限时回收非活跃包快照 |
| `--allow-ide-comptime-io` | 显式允许 IDE 分析执行清单声明的编译期只读文件 I/O（默认严格禁用包外读取） |

## 文档坐标转换

请求位置和响应范围均通过[快照输入](analysis.md#arch-ide-snapshot-inputs)转换。`LspServer` 通过与 `AnalysisHost` 共用的 `Vfs` 同步文件，将 URI 映射到规范路径，按 `Snap.document(Path)` 的 `Utf8Text` 和 `NegotiatedEncoding` 调用 `OffsetCoordinateMapper`。发出诊断、关联位置、跳转、引用和编辑前调用 `Host.isCurrent(Snap)`，逐文件核对 URI 与版本。过期诊断丢弃，过期请求重新分析或返回内容已变更。转换失败时不猜测坐标。跨文件编辑还须满足[重命名的源码条件](analysis.md#ink-专属-ide-查询能力)，任一目标失效则撤销整批。支持版本化编辑的客户端接收对应的 `DocumentVersion`。

回归在 A 的重命名请求处理期间向 B 的首行插入中文，在重算完成前交付旧结果，检查无旧诊断、无部分编辑。关闭覆盖层再用同一版本号重开，仍须拒绝旧结果。

遇到附带[签名预览](analysis.md#无源码签名预览)的无源码位置，`LspServer` 为 `DocumentKey` 分配只读虚拟 URI，并在返回该 URI 前将预览文本登记到 `SignaturePreviews`。只读 URI 不参与源码同步。用 `Utf8Text` 和 `NameSpan` 换算签名预览中的声明位置，诊断中明确标为声明预览。诊断位置无法对应到声明时保留原路径、行号、字节列和消息，不发送不准确的 `Location`。原文件字节列不能直接充当 UTF-16 列。例如 `中` 和 `abc` 都占三个 UTF-8 字节，分别对应一个和三个 UTF-16 码元。验收时分别协商两种编码，核对返回的区间在对应的预览文本中都选中同一声明名。

## 协议能力与自定义扩展表

| LSP 方法 | 委托的 `AnalysisSnapshot` / `AnalysisHost` 接口 | 说明 |
| --- | --- | --- |
| `textDocument/didOpen\|didChange\|didClose\|didSave` | `VirtualFileSystem` + `AnalysisHost::applyFileChanges` | 增量文本同步（支持增量 Range 更新），触发后台防抖诊断发布 |
| `textDocument/publishDiagnostics` | `AnalysisSnapshot::diagnostics` | 按[文档坐标转换](#文档坐标转换)映射 `DiagnosticRelatedInformation` 至 LSP `relatedInformation`，携带诊断码 `INK-*` 和[有效级别](../diagnostics.md#arch-core-diagnostic-severity) |
| `textDocument/hover` | `AnalysisSnapshot::hover` | 渲染签名、字节布局、`IsFfiSafe` 与 `comptime` 求值预览 |
| `textDocument/definition` / `references` / `rename` | `gotoDefinition` / `findReferences` / `prepareAndComputeRename` | 按[文档坐标转换](#文档坐标转换)处理跨包 `.inkmeta` 只读预览和源码位置 |
| `textDocument/completion` | `completions` | 区分普通成员、`extend` 扩展与 `comptime` 候选项 |
| `textDocument/signatureHelp` | [`signatureHelp`](analysis.md#签名帮助) | 逐候选映射签名和形参标签，沿用查询给出的活动形参与选中重载，不从补全文本或逗号数量推断 |
| `textDocument/semanticTokens/full` / `inlayHint` | `semanticTokens` / `inlayHints` | 含推导出类型、参数标签与隐式移动提示 |
| `textDocument/formatting` / `rangeFormatting` | `formatFile` | 复用 [`ink::fmt`](../quality/fmt.md#arch-quality-fmt) |
| `textDocument/codeAction` | [`ink::lint`](../quality/lint.md#arch-quality-lint) `FixSuggestion` | 暴露 `QuickFix` 与导入补全动作 |
| `ink/signaturePreview`（自定义请求） | [已登记的虚拟文档](#文档坐标转换) | 接收预览 URI，返回所对应的只读签名文本。未登记或已失效时返回 `null`，不能按 URI 打开任意文件 |
| `ink/inactiveRanges`（自定义通知/请求） | `inactivePreprocessorRanges` | 返回当前配置下 `#if` 裁剪区间数组，供编辑器灰显 |
| `ink/expandMeta`（自定义请求） | `expandMetaAt` | 返回 `@decorator`/`quote`/`comptime if\|for` 展开后源码与展开链 |
| `ink/viewLayout`（自定义请求） | `inspectLayoutAt` | 返回结构体/类/联合体/枚举的字段偏移、填充与 FFI 资格视图 |
| `ink/viewHir`（自定义请求） | `viewHirAt` | 返回当前函数定型降级后的 HIR 文本视图 |

## 核心类与核心接口

```cpp
namespace ink::lsp
{
    enum class PositionEncoding : std::uint8_t
    {
        Utf16,
        Utf8,
    };

    struct LspServerOptions
    {
            std::optional<std::string> InitialWorkspaceDir;
            driver::TargetSpecRequest DefaultTargetSpec;
            std::vector<std::pair<std::string, bool>> FeatureRequests;
            std::uint32_t WorkerThreads = 4;
            std::uint64_t MemoryLimitBytes = 1024ULL * 1024ULL * 1024ULL;
            bool AllowComptimeIo = false;
    };

    class JsonRpcTransport
    {
        public:
            virtual ~JsonRpcTransport() = default;
            virtual std::expected<std::optional<std::string>, std::string> readFrame() = 0;
            virtual std::expected<void, std::string> writeFrame(std::string_view JsonUtf8) = 0;
    };

    class OffsetCoordinateMapper final
    {
        public:
            static std::optional<std::uint32_t> lspPositionToByteOffset(std::string_view Utf8Text, std::uint32_t Line, std::uint32_t Character, PositionEncoding Encoding);
            static std::optional<std::pair<std::uint32_t, std::uint32_t>> byteOffsetToLspPosition(std::string_view Utf8Text, std::uint32_t ByteOffset, PositionEncoding Encoding);
    };

    class LspServer final
    {
        public:
            LspServer(std::unique_ptr<JsonRpcTransport> Transport, ide::AnalysisHost& Host, ide::VirtualFileSystem& Vfs, const LspServerOptions& Options);
            ~LspServer();

            int run();

        private:
            void handleIncomingFrame(std::string_view JsonUtf8);
            void handleRequest(std::string_view RequestId, std::string_view Method, std::string_view ParamsJson);
            void handleNotification(std::string_view Method, std::string_view ParamsJson);
            void publishDiagnosticsFor(std::string_view CanonicalPath, const ide::AnalysisSnapshot& Snap);

            std::unique_ptr<JsonRpcTransport> Transport;
            ide::AnalysisHost& Host;
            ide::VirtualFileSystem& Vfs;
            LspServerOptions Options;
            std::unordered_map<std::string, std::string> SignaturePreviews; // 虚拟 URI 到 UTF-8 文本
            PositionEncoding NegotiatedEncoding = PositionEncoding::Utf16;
            bool ShutdownRequested = false;
    };
} // namespace ink::lsp
```
