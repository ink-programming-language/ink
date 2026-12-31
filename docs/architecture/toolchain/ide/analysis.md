# `ink::ide` 增量语义分析引擎与元编程内省查询

- **源码路径**：`src/include/ink/toolchain/ide/`（`vfs.h`、`ide_types.h`、`analysis_host.h`、`analysis_snapshot.h`）、`src/lib/toolchain/ide/`

---

### arch-ide-analysis

**虚拟文件系统、增量失效、不可变快照与 Ink 专属 IDE 查询** `[DONE]`

## 增量失效与包边界策略

`AnalysisHost` 按[快照发布协议](#arch-ide-snapshot-inputs)构建新的内存快照，保留旧快照正在使用的语义数据和依赖代。IDE 不覆写 `ink build` 的磁盘缓存。

工作区配置、依赖边、测试发现请求或文件集合变化时，先用 [`WorkspaceResolver`](../workspace/scheduler.md#arch-workspace-scheduler) 更新工程图，再将图与同一次解析使用的 `BuildPlanOptions` 传给 `configureWorkspace`。以每个节点的[特性表](../workspace/manifest.md#arch-workspace-features)和[源码归属](../workspace/manifest.md#arch-workspace-test-roots)确定预处理环境与分析单元。按[工作区的产物用途](../workspace/scheduler.md#arch-workspace-scheduler)设置 `IsExecutableRoot`，切换根包或产物用途后复验[入口选择](../../sema/emission.md#程序入口的选择)。覆盖层只更新对应文件的输入。

将解析请求的有效目标、[已选 Sysroot](../driver/inkc.md#arch-driver-target-sysroot)、预处理配置与特性随图固定到快照，包括[独立文件配置](lsp.md#命令行语法与参数表)。工作区中有源码的上游节点按[检查库](../workspace/scheduler.md#arch-workspace-check)交接，保留每个被引用的 `CheckedPackage`。单文件分析以同一配置建立独立会话，沿用[单文件映射](../driver/inkc.md#arch-driver-package-roots)。

按[开发依赖的适用范围](../workspace/manifest.md#arch-workspace-dev-dependencies)选择分析上下文。`configureWorkspace` 未传 `TestTarget` 时使用普通图。传入时按 `TestTarget->Scope` 选取[对应测试图](../workspace/scheduler.md#arch-workspace-test-graphs)，未匹配时报告配置失效并重新解析工程。单测分析按[节点配置](../workspace/scheduler.md#arch-workspace-test-graphs)建立单测版本的语义会话。集成和文档测试按[独立测试包](../quality/testing.md#独立测试包)分别分析，UI 按 [`UiGroups`](../quality/testing.md#arch-quality-ui-discovery) 分开分析。IDE 直接读取工作区模型，不调用测试执行器。将选中的图、包版本和用例归属纳入[快照输入](#arch-ide-snapshot-inputs)，同一源码在普通图与单测图中的查询结果不能仅凭文件路径共用。

验收时切换依赖边的默认特性请求，修改 `unit-tests`、`integration-tests` 和 `ui-tests`，与相同选项的工作区解析结果逐项比对。让两组 UI 文件各自导入同名辅助模块，核对导航目标不串组。再从测试图切回普通图，检查测试专用依赖不出现在普通源码的补全与解析结果中。

1. **确定重算起点**。重新处理受编辑、预处理环境或文件集合变更影响的源文件。模块路径或裁剪后的导入（包括 `#if` 中的导入）变化时，从[Phase 0](../../sema/driver.md#各阶段输入与输出)重建受影响的导入图和 SCC，按新顺序继续分析。其余变化从最早受影响的阶段重算。
2. **追踪读取者**。在撤销旧查询前保留受影响的消费方，包内由 [`QueryEngine::invalidateSubgraph`](../../sema/query.md#arch-sema-query) 处理。用内存快照中的[查询依赖](../../sema/query.md#arch-sema-query-dependencies)和[语义输入复验](../../inkmeta/schema.md#arch-inkmeta-reuse)比较重算前后的结果。沿 `WorkspaceGraph` 按依赖在前的顺序向消费包传播，直到所有受影响的读取、探测和结果均已稳定。证据不足时扩大到整包重算，并继续检查下游，不能跳过依赖不明的消费包。
3. **仅重算函数体的条件**。只有证明不影响导入、声明、展开、模板实例、编译期求值、布局及其他查询结果时，才只重做受影响函数的 Phase 3 降低与流分析。签名不变不能证明求值体或模板体未变。
4. **已发布依赖**。通过 [`PackageStoreRegistry`](../../inkmeta/schema.md#arch-inkmeta-reuse) 只读挂载选定的 `.inkmeta`，保留 `GenerationLease`。无源码时仍可读取签名、补全和布局信息，并在[具备求值体](../../inkmeta/schema.md#arch-inkmeta-bodies)时执行跨包 `comptime` 求值。
5. **IDE 沙箱约束**。`configureWorkspace` 与 `configureStandalone` 把 `AllowComptimeIoInIde` 作为[本地授权](lsp.md#命令行语法与参数表)，将[逐包合成结果](../workspace/manifest.md#arch-workspace-comptime-access)冻结到此次快照。切换工程图或改变授权时先使旧配置失效，再允许查询和资源复验。更紧凑的交互式步数上限随请求按[预算校验](../../sema/session.md#arch-sema-config)处理，不能在分析开始后改写共享配置。

回归时让 B 用 A 的公开可求值函数结果作为数组长度，C 再查询 B 的布局。只将 A 的返回值从 1 改为 2，核对 B 和 C 的结果与从头分析一致。另测模板体编辑和 `#if` 切换导入，确认旧实例与旧导入边不再参与查询。

#### arch-ide-io-checks

**编译期文件访问回归** `[DONE]`

在包内源码中按[沙箱读取规则](../../sema/comptime.md#arch-sema-file-reads)分别读取包外的相对路径和包内文件的绝对路径，使每例只需要一项额外许可。只在清单中开启相应请求时，`ink check` 和 IDE 均不能读取。增加[逐包批准](../workspace/scheduler.md#arch-workspace-cli)后，前者读到预期字节，后者仍须启用 [`--allow-ide-comptime-io`](lsp.md#命令行语法与参数表)。分别撤销清单请求、单包批准和本地授权，在[新快照](#arch-ide-snapshot-inputs)复验拒绝读取，检查未复用旧查询值。

### arch-ide-snapshot-inputs

**快照输入与发布** `[DONE]`

`VirtualFileSystem::capture` 按规范路径固定实际分析的 UTF-8 字节、文件修订和可选覆盖层版本。写入、关闭、重开覆盖层或磁盘文件替换都会更新修订，即使新旧文档版本号相同。读取跨越变更时重取，磁盘变更也经文件监视或重新核对内容纳入修订。快照按文件持有这些不可变输入，`document` 只返回快照内的记录，缺源码时走[签名预览](#无源码签名预览)。

**外部资源修订**

`SnapshotData` 单独持有 `ResourceObservation` 序列。按消费会话从 [`SandboxFileReader::recordedDeps`](../../sema/comptime.md#arch-sema-file-reads) 收取每次实际读取的 `ExternalFileDepEntry`，将模块编号限定到随快照固定的会话。每项另保存资源修订。按[原读取模式](../../inkmeta/schema.md#arch-inkmeta-dep-mapping)复验，不经 `DocumentSnapshot::Utf8Text` 解码二进制资源。未成功读取也是观察结果，对未出现的路径同样跟踪创建与替换。

发布和交付前复核这些观察，解析基准、资源根、路径指向或观察结果改变时，推进修订并按[读取者依赖](../../sema/query.md#arch-sema-query-dependencies)重算消费模块。对同一资源分别做文本和原始字节读取，依次提供缺失、空文件、单字节 `FF` 和有效 UTF-8，核对只改变资源也能更新结果。

源码视图用已接受的编辑器覆盖层，外部资源始终取[沙箱实际读取](../../sema/comptime.md#arch-sema-file-reads)的文件，不用未保存文本替换磁盘字节。同一文件兼作源码和资源时，分别保存文件与资源修订。已获准读取的资源与未保存覆盖层存在差异时，设置 `ResourceObservation::OverlayDiffers`，向消费方返回差异路径供[预览](lsp.md#协议能力与自定义扩展表)标注。只比较已允许观察的结果，不能为计算标记额外绕过沙箱。

用磁盘内容为 `// old`、编辑器中改为 `// new` 的 `a.ink` 同时测试源码解析和 `readFileBytes`。保存前分别取得 `// new` 与 `// old`，预览标明资源使用磁盘版本。保存后按资源依赖复验，只有确认落盘内容一致后才清除差异标记。再关闭覆盖层并外部修改文件，核对两类读取者都得到更新。

将[扩展规则名清单](../quality/lint.md#arch-quality-lint)纳入快照配置。清单变化时重建语义上下文，按[告警输入](../../inkmeta/schema.md#arch-inkmeta-warnings)复验后再发布诊断。

`AnalysisHost` 在工作区配置或文件变更时推进分析代。重算和需要写入查询缓存的交互请求按[语义查询取消协议](../../sema/query.md#arch-sema-query-cancellation)隔离。取消时向调用方返回 `QueryCancelStatus::Cancelled`。发布前在同一个同步边界核对取消状态、分析代和输入修订，只提交仍有效的完整结果。回归在递归求值中取消，立即以新输入请求同一查询，结果和诊断应与独立新会话一致。

`AnalysisHost::isCurrent` 在交付时核对快照的分析代及所有输入修订，覆盖已收到编辑但新分析尚未完成的窗口。检查和投递须与输入变更串行化。

## Ink 专属 IDE 查询能力

| 查询 | 底层数据来源 | Ink 特色信息 |
| --- | --- | --- |
| **非活跃预处理区间** | `Preprocessor` 可选非活跃区间表（[`arch-toolchain-prereqs`](../README.md#arch-toolchain-prereqs)） | 精确标出当前目标/特性下被 `#if`/`#elif`/`#else` 裁剪的字节范围，供编辑器灰显 |
| **语义高亮 Token** | `TokenizedBuffer` + `NameResolver` + `SemDeclHeader` | 区分 `const`/`var`、`&T`/`&const T`、`comptime` 绑定、`IsComptimeOnly` 类型、`@decorator`、`#[attribute]`、`quote` 模板及插值 `$()`/`$#()` |
| **悬停信息（Hover）** | `TypeTable` + `LayoutTable` + `ConstValPool` + `FfiValidator` | 展示完整签名、规范类型、**字节尺寸/对齐/字段偏移**（对 `#[packed]`/`#[repr("C")]` 尤其直观）、FFI 安全资格、`comptime const` 求值结果及[共享提取器](../quality/docgen.md#arch-quality-docgen)返回的文档正文。仅修改注释也要按当前快照刷新正文和附着关系 |
| **智能补全（Completion）** | `NameResolver` + `ExtendRegistry` + `ModuleGraph` | 合并词法作用域、可见 `extend` 扩展方法、显式接口方法及 `from` 子模块候选；标注 `IsComptimeOnly` 与可见性 |
| **签名帮助** | [调用候选与绑定](../../sema/check.md#arch-sema-overload) | 返回[签名、活动形参与选中重载](#签名帮助) |
| **元编程展开预览** | `DeclOrigin::ExpansionChain`、`ExpandedContainer` 和 `QuoteSpliceEngine` | 对挂载了 `@decorator`、`comptime if`、`comptime for` 或 `$(...)` 的声明与语句返回[带来源的展开文本](#展开文本的来源) |
| **跳转定义 / 查找引用 / 重命名** | `SemDeclHeader::Origin`、`HygieneTable` 和 [`SourceFileLineTable`](../../inkmeta/schema.md#arch-inkmeta-fragments) | 无源码声明位置附带[签名预览](#无源码签名预览)。重命名按[编辑验证](#编辑验证与代码动作)复查所有受影响的绑定 |

悬停在[异步调用和等待表达式](../../sema/check.md#arch-sema-async)时显示定型结果及引用地点。对[产出和异步循环](../../sema/check.md#arch-sema-generators)显示元素类型，将隐式取项的诊断定位到循环头。从[协程声明记录](../../inkmeta/schema.md#arch-inkmeta-async)恢复声明修饰，不根据返回类型猜测。切换修饰时使声明及其调用资格依赖失效，即使对外类型保持不变。

## 无源码签名预览

`FileLocation` 的 `CanonicalPath` 和 `Span` 始终指向原文件。快照没有内容匹配的源码时设置 `IsFromMetadataWithoutSource`，按[元数据声明身份](../../inkmeta/schema.md#arch-inkmeta-identity)从已固定的包版本生成只读 `SignaturePreview`。用包发布代及具体声明或实例的身份区分 `DocumentKey`。渲染签名时同步记录声明名在 `Utf8Text` 内的字节区间 `NameSpan`。同一键只对应一份文本。预览不进入源码覆盖层。

定义查询和引用列表中的声明位置直接附带预览。诊断主位置及关联位置由 `diagnosticLocation` 在原查询所属快照内解析。仅对能对应到声明的位置附带该声明的预览，不能定位到声明的原始字节区间仍留作溯源。不得把预览中的声明名当成源码中的引用点。

## 签名帮助

`AnalysisSnapshot::signatureHelp` 定位光标所在的调用及当前实参位置，用 [`CallBindingObserver`](../../sema/check.md#arch-sema-overload) 观察该次决议。在 `onCandidate` 中把签名视图渲染为 `Label` 和逐项的 `ParameterLabels`，复制 `Bindings`，记录候选序号到 `Signatures` 下标的映射。隐式接收者和补入的默认值不占源码实参位置。只有回调期间借用语义对象，快照结果独立持有展示数据。

每个候选的 `ActiveParameter` 由当前实参的绑定或待填位置的 `NextParameter` 确定。缺少信息或无法唯一确定时留空。在 `onSelection` 中把选中序号转换成 `ActiveSignature`，未收到选择通知时留空。下标均从零起，无可展示的调用时返回 `std::nullopt`。例如对 `f(a: i32, b: i32)` 调用 `f(b = 1, a = 2)`，光标在第二个值时活动形参为 0。另测未完成调用与重载歧义，确认不会把首个候选误标为选中项。

## 展开文本的来源

`expandMetaAt` 在渲染 `ExpandedInkSource` 时为每段产物记录生成文本内的 UTF-8 半开区间和最内层帧下标。`Frames` 按父帧在前排列。从[声明来源](../../sema/session.md#arch-sema-session)和[函数体起源](../../hir/nodes.md#arch-hir-origin)恢复每层展开种类、产物序号与可定位的使用点和定义点，沿实例宿主链继续向外。将[卫生上下文](../../sema/resolve.md#arch-sema-quote-hygiene)投影为来源模块和调用点标记，不泄露会话内 ID。条件选择的显示来源可取展开树，不向类型身份补写展开点。无源码位置沿用[签名预览](#无源码签名预览)，缺少位置时保留缺项，不能用外层调用位置冒充定义位置。

回归用跨包装饰器生成包含两轮拼接的循环，核对各段能定位至正确的拼接、轮次和装饰器定义，且外层链一致。再移去上游源码复验。

## 编辑验证与代码动作

`WorkspaceEdit` 按规范路径同时保存[编辑](../diagnostics.md#arch-toolchain-cli-common)和目标的原始 `DocumentSnapshot`。所有目标均须能定位到可写源码，同一文件的区间不得重叠。整批编辑来自同一[快照](#arch-ide-snapshot-inputs)，不在查询时写盘。

- **重命名**。按[名称查找](../../sema/resolve.md#arch-sema-name-resolve)及[卫生边界](../../sema/resolve.md#arch-sema-quote-hygiene)收集必要位置。对快照副本一次应用全部改动，重算受影响作用域及图内下游引用，按编辑前后的声明来源、宿主和映射后的区间建立声明对应关系。核对目标的旧引用仍指向新的对应声明，其他引用的绑定及[重载选择](../../sema/check.md#arch-sema-overload)保持不变。出现遮蔽、歧义、缺少必要位置或无法证明对应关系时不交付编辑。验证外层 `x` 改名为内层已有的 `y` 后即使仍能通过类型检查，也不会把原引用改指内层。
- **快速修复**。`codeActions` 按查询路径、修订与请求范围读取本快照的诊断。诊断实例由快照、路径和该次有序诊断列表下标标识，同码的两处诊断不能混用。将当前实例关联的 [`FixSuggestion`](../quality/lint.md#自动修复安全不变量fixitengine) 转为编辑，保留整组建议，不将需人工核对的建议提升为可自动应用。
- **导入补全**。从本快照的模块图和可见候选取得目标，按[导入解析](../../sema/resolve.md#arch-sema-module-graph)复验候选和插入位置。检查返回的动作分别导入其展示的声明，不复用上个分析代的建议。用同名跨包声明、连续编辑和依赖换代验证。

## 核心类与核心接口

`AnalysisHost` 的析构函数在公共头中声明，在实现文件定义完 `AnalysisHost::HostState` 后写 `AnalysisHost::~AnalysisHost() = default;`，使头文件使用方不需要 `HostState` 的完整定义。

```cpp
namespace ink::toolchain::ide
{
    using core::CancellationToken;

    struct ResourceObservation
    {
            sema::ExternalFileDepEntry Dependency;
            bool OverlayDiffers = false;
            std::uint64_t Revision = 0;
    };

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

    struct ExpansionFrame
    {
            std::string Kind;
            std::optional<std::uint32_t> Parent;
            std::optional<std::uint32_t> OutputOrdinal;
            std::optional<FileLocation> UseSite;
            std::optional<FileLocation> DefinitionSite;
            std::string HygieneModule;
            bool IsCallSite = false;
    };

    struct ExpansionMapping
    {
            core::SourceRange GeneratedSpan;
            std::uint32_t FrameIndex = 0;
    };

    struct MetaExpansionView
    {
            std::string ExpandedInkSource;
            std::vector<std::string> AppliedDecorators;
            FileLocation Origin;
            std::vector<ExpansionFrame> Frames;
            std::vector<ExpansionMapping> Mappings;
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
            std::unordered_map<std::string, DocumentSnapshot> OriginalDocuments;
    };

    struct CodeAction
    {
            std::string Title;
            std::optional<std::uint32_t> DiagnosticIndex;
            bool MachineApplicable = false;
            WorkspaceEdit Edit;
    };

    class VirtualFileSystem final
    {
        public:
            std::expected<DocumentSnapshot, std::error_code> capture(std::string_view CanonicalPath) const;
            std::optional<std::uint64_t> currentFileRevision(std::string_view CanonicalPath) const;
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
            std::vector<std::string> differingResourcePaths(std::string_view ConsumerPath) const;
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
            std::expected<std::vector<CodeAction>, QueryCancelStatus> codeActions(std::string_view CanonicalPath, core::SourceRange Range, CancellationToken Cancel) const;
            std::expected<std::optional<MetaExpansionView>, QueryCancelStatus> expandMetaAt(const FilePosition& Pos, CancellationToken Cancel) const;
            std::expected<std::optional<LayoutInspectionView>, QueryCancelStatus> inspectLayoutAt(const FilePosition& Pos, CancellationToken Cancel) const;
            std::expected<std::optional<std::string>, QueryCancelStatus> viewHirAt(const FilePosition& Pos, CancellationToken Cancel) const;
            std::expected<std::vector<core::TextEdit>, QueryCancelStatus> formatFile(std::string_view CanonicalPath, std::optional<core::SourceRange> Range, CancellationToken Cancel) const;

        private:
            friend class AnalysisHost;
            struct SnapshotData;
            std::shared_ptr<const SnapshotData> Data;
    };

    struct TestAnalysisTarget
    {
            workspace::TestGraphKind Kind = workspace::TestGraphKind::Unit;
            std::string OwnerPackageName;
            std::string CaseName; // 集成、文档或 UI 用例的规范标识，整包分析时留空
    };

    class AnalysisHost final
    {
        public:
            explicit AnalysisHost(VirtualFileSystem& Vfs);
            ~AnalysisHost();

            void configureWorkspace(workspace::WorkspaceGraph Graph, workspace::BuildPlanOptions EnvOptions, bool AllowComptimeIoInIde, std::optional<TestAnalysisTarget> TestTarget = std::nullopt);
            void configureStandalone(std::string CanonicalPath, workspace::BuildPlanOptions EnvOptions, bool AllowComptimeIoInIde);
            void applyFileChanges(std::span<const std::string> ChangedCanonicalPaths);
            void cancelInFlightQueries() noexcept;
            AnalysisSnapshot snapshot() const;
            bool isCurrent(const AnalysisSnapshot& Snapshot) const;

        private:
            VirtualFileSystem& Vfs;
            struct HostState;
            std::unique_ptr<HostState> State;
    };
} // namespace ink::toolchain::ide
```
