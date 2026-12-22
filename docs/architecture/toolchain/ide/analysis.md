# `ink::ide` 增量语义分析引擎与元编程内省查询

- **源码路径**：`src/include/ink/toolchain/ide/`（`vfs.h`、`analysis_host.h`、`analysis_snapshot.h`、`ide_queries.h`）、`src/lib/toolchain/ide/`

---

### arch-ide-analysis

**虚拟文件系统、增量失效、不可变快照与 Ink 专属 IDE 查询** `[PARTIAL]`

## 增量失效与包边界策略

`AnalysisHost` 按[快照发布协议](#arch-ide-snapshot-inputs)构建新的内存快照，保留旧快照正在使用的语义数据和依赖代。IDE 不覆写 `ink build` 的磁盘缓存。

工作区配置、依赖边、测试发现请求或文件集合变化时，先用 [`WorkspaceResolver`](../workspace/scheduler.md#arch-workspace-scheduler) 更新工程图，再将图与同一次解析使用的 `BuildPlanOptions` 传给 `configureWorkspace`。以每个节点的[特性表](../workspace/manifest.md#arch-workspace-features)和[源码归属](../workspace/manifest.md#arch-workspace-test-roots)确定预处理环境与分析单元。覆盖层只更新对应文件的输入。验收时切换依赖边的默认特性请求，并修改 `integration-tests`，核对 IDE 与相同选项下的工作区检查结果。

1. **确定重算起点**。重新处理受编辑、预处理环境或文件集合变更影响的源文件。模块路径或裁剪后的导入（包括 `#if` 中的导入）变化时，从[Phase 0](../../sema/driver.md#各阶段输入与输出)重建受影响的导入图和 SCC，按新顺序继续分析。其余变化从最早受影响的阶段重算。
2. **追踪读取者**。在撤销旧查询前保留受影响的消费方，包内由 [`QueryEngine::invalidateSubgraph`](../../sema/query.md#arch-sema-query) 处理。用内存快照中的[查询依赖](../../sema/query.md#arch-sema-query-dependencies)和[语义输入复验](../../inkmeta/schema.md#arch-inkmeta-reuse)比较重算前后的结果。沿 `WorkspaceGraph` 按依赖在前的顺序向消费包传播，直到所有受影响的读取、探测和结果均已稳定。证据不足时扩大到整包重算，并继续检查下游，不能跳过依赖不明的消费包。
3. **仅重算函数体的条件**。只有证明不影响导入、声明、展开、模板实例、编译期求值、布局及其他查询结果时，才只重做受影响函数的 Phase 3 降低与流分析。签名不变不能证明求值体或模板体未变。
4. **第三方依赖包**：直接经 [`PackageStoreRegistry`](../../inkmeta/schema.md#arch-inkmeta-reuse) 只读挂载已构建的 `.inkmeta`（持有 `GenerationLease`），无源码时仍可读取签名、补全和布局信息，并在[具备求值体](../../inkmeta/schema.md#arch-inkmeta-bodies)时执行跨包 `comptime` 求值。
5. **IDE 沙箱约束**：默认禁用包外与绝对路径编译期 I/O（即使 `ink.toml` 配置了放宽开关，除非用户显式在 IDE 配置中授权），并为 `ComptimeEvaluator` 配置更紧凑的交互式步数上限，防止用户编写死循环 `comptime` 卡死编辑器。

回归时让 B 用 A 的公开可求值函数结果作为数组长度，C 再查询 B 的布局。只将 A 的返回值从 1 改为 2，核对 B 和 C 的结果与从头分析一致。另测模板体编辑和 `#if` 切换导入，确认旧实例与旧导入边不再参与查询。

### arch-ide-snapshot-inputs

**快照输入与发布**

`VirtualFileSystem::capture` 按规范路径固定实际分析的 UTF-8 字节、文件修订和可选覆盖层版本。写入、关闭、重开覆盖层或磁盘文件替换都会更新修订，即使新旧文档版本号相同。读取跨越变更时重取，磁盘变更也经文件监视或重新核对内容纳入修订。快照按文件持有这些不可变输入，`document` 只返回快照内的记录，缺源码时走[签名预览](#无源码签名预览)。

`AnalysisHost` 在工作区配置或文件变更时推进分析代。重算和需要写入查询缓存的交互请求按[语义查询取消协议](../../sema/query.md#arch-sema-query-cancellation)隔离。取消时向调用方返回 `QueryCancelStatus::Cancelled`。发布前在同一个同步边界核对取消状态、分析代和输入修订，只提交仍有效的完整结果。回归在递归求值中取消，立即以新输入请求同一查询，结果和诊断应与独立新会话一致。

`AnalysisHost::isCurrent` 在交付时核对快照的分析代及所有输入修订，覆盖已收到编辑但新分析尚未完成的窗口。检查和投递须与输入变更串行化。

## Ink 专属 IDE 查询能力

| 查询 | 底层数据来源 | Ink 特色信息 |
| --- | --- | --- |
| **非活跃预处理区间** | `Preprocessor` 可选非活跃区间表（[`arch-toolchain-prereqs`](../README.md#arch-toolchain-prereqs)） | 精确标出当前目标/特性下被 `#if`/`#elif`/`#else` 裁剪的字节范围，供编辑器灰显 |
| **语义高亮 Token** | `TokenizedBuffer` + `NameResolver` + `SemDeclHeader` | 区分 `const`/`var`、`&T`/`&const T`、`comptime` 绑定、`IsComptimeOnly` 类型、`@decorator`、`#[attribute]`、`quote` 模板及插值 `$()`/`$#()` |
| **悬停信息（Hover）** | `TypeTable` + `LayoutTable` + `ConstValPool` + `FfiValidator` | 展示完整签名、规范类型、**字节尺寸/对齐/字段偏移**（对 `#[packed]`/`#[repr("C")]` 尤其直观）、FFI 安全资格、`comptime const` 求值结果及 `[OPEN]` 文档注释 |
| **智能补全（Completion）** | `NameResolver` + `ExtendRegistry` + `ModuleGraph` | 合并词法作用域、可见 `extend` 扩展方法、显式接口方法及 `from` 子模块候选；标注 `IsComptimeOnly` 与可见性 |
| **签名帮助** | [调用候选与绑定](../../sema/check.md#arch-sema-overload) | 返回[签名、活动形参与选中重载](#签名帮助) |
| **元编程展开预览** | `DeclOrigin::ExpansionChain` + `ExpandedContainer` + `QuoteSpliceEngine` | 对任意挂载了 `@decorator`、`comptime if`/`for` 或 `$(...)` 的声明/语句还原展开后的可读 Ink 源码片段，并附带卫生来源与展开链位置 |
| **跳转定义 / 查找引用 / 重命名** | `SemDeclHeader::Origin` + `HygieneTable` + [`SourceFileLineTable`](../../inkmeta/schema.md#arch-inkmeta-fragments) | 无源码声明位置附带[签名预览](#无源码签名预览)。重命名遵守卫生和可见性边界，只有全部必要编辑都能定位到可写源码时才返回无重叠的 [`core::TextEdit`](../diagnostics.md#arch-toolchain-cli-common) |

## 无源码签名预览

`FileLocation` 的 `CanonicalPath` 和 `Span` 始终指向原文件。快照没有内容匹配的源码时设置 `IsFromMetadataWithoutSource`，按[元数据声明身份](../../inkmeta/schema.md#arch-inkmeta-identity)从已固定的包版本生成只读 `SignaturePreview`。用包发布代及具体声明或实例的身份区分 `DocumentKey`。渲染签名时同步记录声明名在 `Utf8Text` 内的字节区间 `NameSpan`。同一键只对应一份文本。预览不进入源码覆盖层。

定义查询和引用列表中的声明位置直接附带预览。诊断主位置及关联位置由 `diagnosticLocation` 在原查询所属快照内解析。仅对能对应到声明的位置附带该声明的预览，不能定位到声明的原始字节区间仍留作溯源。不得把预览中的声明名当成源码中的引用点。

## 签名帮助

`AnalysisSnapshot::signatureHelp` 定位光标所在的调用及当前实参位置，用 [`CallBindingObserver`](../../sema/check.md#arch-sema-overload) 观察该次决议。在 `onCandidate` 中把签名视图渲染为 `Label` 和逐项的 `ParameterLabels`，复制 `Bindings`，记录候选序号到 `Signatures` 下标的映射。隐式接收者和补入的默认值不占源码实参位置。只有回调期间借用语义对象，快照结果独立持有展示数据。

每个候选的 `ActiveParameter` 由当前实参的绑定或待填位置的 `NextParameter` 确定。缺少信息或无法唯一确定时留空。在 `onSelection` 中把选中序号转换成 `ActiveSignature`，未收到选择通知时留空。下标均从零起，无可展示的调用时返回 `std::nullopt`。例如对 `f(a: i32, b: i32)` 调用 `f(b = 1, a = 2)`，光标在第二个值时活动形参为 0。另测未完成调用与重载歧义，确认不会把首个候选误标为选中项。

## 核心类与核心接口

`AnalysisHost` 的析构函数在公共头中声明，在实现文件定义完 `AnalysisHost::HostState` 后写 `AnalysisHost::~AnalysisHost() = default;`，使头文件使用方不需要 `HostState` 的完整定义。

```cpp
namespace ink::ide
{
    using core::CancellationToken;

    struct DocumentSnapshot
    {
            std::shared_ptr<const std::string> Utf8Text;
            std::uint64_t FileRevision = 0;
            std::optional<std::int64_t> DocumentVersion;
    };

    struct FilePosition
    {
            std::string CanonicalPath;
            std::uint32_t ByteOffset = 0;
    };

    struct SignaturePreview
    {
            std::string DocumentKey;
            std::string Utf8Text;
            core::SourceRange NameSpan;
    };

    struct FileLocation
    {
            std::string CanonicalPath;
            core::SourceRange Span;
            bool IsFromMetadataWithoutSource = false;
            std::optional<SignaturePreview> Preview;
    };

    struct HoverResult
    {
            std::string SignatureText;
            std::optional<std::string> DocumentationMarkdown;
            std::optional<std::uint64_t> TypeByteSize;
            std::optional<std::uint64_t> TypeByteAlign;
            std::optional<std::uint64_t> FieldByteOffset;
            std::optional<bool> IsFfiSafe;
            std::optional<std::string> ComptimeValuePreview;
            core::SourceRange HighlightSpan;
    };

    struct CompletionCandidate
    {
            enum class Kind : std::uint8_t
            {
                Module,
                Type,
                Interface,
                EnumVariant,
                Function,
                Method,
                Field,
                Variable,
                Attribute,
                Decorator,
                Keyword,
            };

            Kind ItemKind = Kind::Variable;
            std::string Label;
            std::string Detail;
            std::string InsertText;
            bool IsFromExtend = false;
            bool IsComptimeOnly = false;
            bool IsDeprecated = false;
    };

    struct SignatureCandidate
    {
            std::string Label;
            std::vector<std::string> ParameterLabels;
            std::vector<sema::CallArgumentBinding> Bindings;
            std::optional<std::uint32_t> ActiveParameter;
    };

    struct SignatureHelpResult
    {
            std::vector<SignatureCandidate> Signatures;
            std::optional<std::uint32_t> ActiveSignature;
    };

    struct InlayHintItem
    {
            enum class Kind : std::uint8_t
            {
                InferredType,
                ParameterName,
                ImplicitMove,
                ComptimeEvaluated,
            };

            Kind HintKind = Kind::InferredType;
            std::uint32_t ByteOffset = 0;
            std::string Label;
    };

    struct SemanticTokenSpan
    {
            core::SourceRange Span;
            std::uint16_t TokenType = 0;
            std::uint16_t TokenModifiers = 0;
    };

    struct MetaExpansionView
    {
            std::string ExpandedInkSource;
            std::vector<std::string> AppliedDecorators;
            FileLocation Origin;
    };

    struct LayoutInspectionView
    {
            std::string TypeName;
            std::uint64_t ByteSize = 0;
            std::uint64_t ByteAlign = 0;
            std::uint64_t RequiredAlign = 0;
            bool IsPacked = false;
            bool IsReprC = false;
            bool IsFfiSafe = false;
            struct FieldView
            {
                    std::string Name;
                    std::string TypeName;
                    std::uint64_t ByteOffset = 0;
                    std::uint64_t ByteSize = 0;
                    std::uint64_t EffectiveAlign = 0;
            };
            std::vector<FieldView> Fields;
    };

    struct WorkspaceEdit
    {
            std::unordered_map<std::string, std::vector<core::TextEdit>> FileEdits;
    };

    class VirtualFileSystem final
    {
        public:
            std::expected<DocumentSnapshot, std::error_code> capture(std::string_view CanonicalPath) const;
            void setOverlay(std::string CanonicalPath, std::int64_t DocumentVersion, std::string Utf8Text);
            void removeOverlay(std::string_view CanonicalPath);
            std::expected<std::string, std::error_code> readFile(std::string_view CanonicalPath) const;
            bool hasOverlay(std::string_view CanonicalPath) const noexcept;
            std::uint64_t globalRevision() const noexcept;
    };

    enum class QueryCancelStatus : std::uint8_t
    {
        Cancelled,
    };

    class AnalysisSnapshot final
    {
        public:
            std::optional<DocumentSnapshot> document(std::string_view CanonicalPath) const;
            std::expected<std::vector<core::Diagnostic>, QueryCancelStatus> diagnostics(std::string_view CanonicalPath, CancellationToken Cancel) const;
            std::optional<FileLocation> diagnosticLocation(std::string_view QueryPath, core::SourceId Source, core::SourceRange Span) const;
            std::expected<std::vector<core::SourceRange>, QueryCancelStatus> inactivePreprocessorRanges(std::string_view CanonicalPath, CancellationToken Cancel) const;
            std::expected<std::vector<SemanticTokenSpan>, QueryCancelStatus> semanticTokens(std::string_view CanonicalPath, CancellationToken Cancel) const;
            std::expected<std::vector<InlayHintItem>, QueryCancelStatus> inlayHints(std::string_view CanonicalPath, core::SourceRange Range, CancellationToken Cancel) const;
            std::expected<std::optional<HoverResult>, QueryCancelStatus> hover(const FilePosition& Pos, CancellationToken Cancel) const;
            std::expected<std::vector<FileLocation>, QueryCancelStatus> gotoDefinition(const FilePosition& Pos, CancellationToken Cancel) const;
            std::expected<std::vector<FileLocation>, QueryCancelStatus> findReferences(const FilePosition& Pos, bool IncludeDeclaration, CancellationToken Cancel) const;
            std::expected<std::vector<CompletionCandidate>, QueryCancelStatus> completions(const FilePosition& Pos, CancellationToken Cancel) const;
            std::expected<std::optional<SignatureHelpResult>, QueryCancelStatus> signatureHelp(const FilePosition& Pos, CancellationToken Cancel) const;
            std::expected<std::optional<WorkspaceEdit>, QueryCancelStatus> prepareAndComputeRename(const FilePosition& Pos, std::string_view NewName, CancellationToken Cancel) const;
            std::expected<std::optional<MetaExpansionView>, QueryCancelStatus> expandMetaAt(const FilePosition& Pos, CancellationToken Cancel) const;
            std::expected<std::optional<LayoutInspectionView>, QueryCancelStatus> inspectLayoutAt(const FilePosition& Pos, CancellationToken Cancel) const;
            std::expected<std::optional<std::string>, QueryCancelStatus> viewHirAt(const FilePosition& Pos, CancellationToken Cancel) const;
            std::expected<std::vector<core::TextEdit>, QueryCancelStatus> formatFile(std::string_view CanonicalPath, std::optional<core::SourceRange> Range, CancellationToken Cancel) const;

        private:
            friend class AnalysisHost;
            struct SnapshotData;
            std::shared_ptr<const SnapshotData> Data;
    };

    class AnalysisHost final
    {
        public:
            explicit AnalysisHost(VirtualFileSystem& Vfs);
            ~AnalysisHost();

            void configureWorkspace(workspace::WorkspaceGraph Graph, workspace::BuildPlanOptions EnvOptions, bool AllowComptimeIoInIde);
            void applyFileChanges(std::span<const std::string> ChangedCanonicalPaths);
            void cancelInFlightQueries() noexcept;
            AnalysisSnapshot snapshot() const;
            bool isCurrent(const AnalysisSnapshot& Snapshot) const;

        private:
            VirtualFileSystem& Vfs;
            struct HostState;
            std::unique_ptr<HostState> State;
    };
} // namespace ink::ide
```
