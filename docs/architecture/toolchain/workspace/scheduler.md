# 工作区构建图、代际缓存调度与 `ink` 命令参数

- **源码路径**：`src/include/ink/toolchain/workspace/`（`workspace_graph.h`、`artifact_cache.h`、`build_scheduler.h`）、`src/lib/toolchain/workspace/`、`src/tools/ink/`

---

### arch-workspace-scheduler

**跨包 DAG 调度（`ParallelBuildScheduler`）与代际缓存管理（`ArtifactCacheStore`）** `[DONE]`

调度器使用已通过[跨包物理身份核验](manifest.md#arch-workspace-source-identity)的工程图。源码节点直接取[已划分的文件集合](manifest.md#arch-workspace-test-roots)和[冻结的特性输入](manifest.md#arch-workspace-features)。选定[无源码发行变体](manifest.md#arch-workspace-variant-discovery)时，`WorkspaceResolver` 将清单路径、`buildUuid()` 和 `effectiveFeatures()` 分别写入 `PackageNode::PrebuiltInkMetaPath`、`PrebuiltBuildUuid` 和 `FeatureInputs`。每次挂载都与节点记录核对，发生换代时重新按锁定范围解析，不能只凭路径复用。

对每个消费节点遍历其依赖闭包，从该节点的 `DirectDepIndices` 取得[本图](#arch-workspace-test-graphs)直接边，包含[显式标准库依赖](manifest.md#arch-workspace-std-dependencies)。与[自举输入](../driver/inkc.md#arch-driver-bootstrap-identity)合并时按[包依赖边](../../inkmeta/schema.md#arch-inkmeta-dependency-edges)填写 `DependencyInput::IsDirect`。重建沿用同一张图。

调度器按本次产物用途选择 [`CrateType`](../driver/inkc.md#arch-driver-inkc)，普通可执行根取清单的 `bin`，仅供依赖消费的版本按库处理。[只检查](#arch-workspace-check)沿用相同的入口选择配置。一个源码包同时是可执行根和其他根的依赖时，沿用同一节点的特性求解结果，用两份节点副本分别计算[构建指纹](#构建指纹与代际缓存布局)。按 `(NodeIndex, IsExecutableRoot)` 区分任务与交付结果，依赖边只收取库版本。

### arch-workspace-test-graphs

**测试图的构造与交付** `[DONE]`

`WorkspaceResolver::resolve` 返回普通 `WorkspaceGraph`，按选中根及下表的请求将 `TestGraphSpec` 写入 `TestGraphs`。每项通过 `OwnerPackageName` 和 `TestGraphKind` 定位。`Graph` 持有[对应范围](manifest.md#arch-workspace-dev-dependencies)独立求解的闭包，不再递归构造测试图。所有节点下标相对于所属图，不能从普通图复制局部下标。各图的锁定结果合并到[同一锁文件](manifest.md#arch-workspace-lockfile)。

| `BuildPlanOptions` | `TestGraphKind` | 所用输入 |
| --- | --- | --- |
| `BuildUnitTests` | `Unit` | 子图内同名的单测版本节点 |
| `DiscoverIntegrationTests` | `Integration` | 普通图被测节点的集成文件集，按[独立测试包](../quality/testing.md#独立测试包)逐根组装 |
| `BuildDocTests` | `DocTest` | [文档片段](../quality/testing.md#文档测试与进程验收) |
| `DiscoverUiTests` | `CompileFailUi` | 普通图被测节点的 [UI 分组](../quality/testing.md#arch-quality-ui-discovery) |

构造 `Unit` 子图时，仅对被测包节点置 `PackageNode::IsUnitTestBuild`，从自身节点取直接依赖。将此位传给[源码发现](manifest.md#arch-workspace-test-roots)，再传给编译、只检查和 IDE 各自的 [`SemaSessionOptions::IsUnitTestBuild`](../../sema/session.md#arch-sema-session)，同一节点各阶段取值一致。单测版本按库编译，[测试桩](../quality/testing.md#arch-quality-unit)单独请求可执行目标。

其余类别的独立下游请求通过 `TestGraphSpec::DirectDepIndices` 定位子图中已求解的直接依赖。对各 `Graph` 分别调用调度器。生成独立请求时使用对应图的特性表、已固定的依赖闭包与结果，按该请求的直接边填写 `IsDirect`，同包的多个 UI 用例只共用配置和依赖，不合并用例源码。[测试器](../quality/testing.md#arch-quality-testing)和 [IDE](../ide/analysis.md#arch-ide-analysis)均按此交接。

`WorkspaceResolver` 将每个包的 `Manifest.ComptimeFileRequest` 与[构建侧已批准的 `WorkspaceGraph::BuildFileAccess`](manifest.md#arch-workspace-comptime-access)交给请求装配。为独立测试下游单独记录执行身份。无本包清单请求时按未请求处理，不能继承被测包或其他依赖的许可。对每个包按[语义预算](../../sema/session.md#arch-sema-config)合并 `BuildPlanOptions::LimitOverrides` 与清单输入，命令行、环境值错误和清单值错误分别依[配置来源](../diagnostics.md#arch-toolchain-diagnostics)报告。用显式深度 `16`、字节和槽预算 `0`、被覆盖与生效的非法环境值分别核对装配、复验与实际执行。

对走 [`CompilerDriver` 仅检查路径](../driver/inkc.md#arch-driver-emit-plan)的 UI 请求，将实际选中闭包的包名和 `buildUuid()` 填入 `ExpectedDependencyBuilds`，并持有对应的[固定代结果](../../codegen/driver.md#arch-codegen-outputs)。按路径在各自会话[挂载依赖](../../codegen/driver.md#arch-codegen-dependency-fallback)时，按该表核对全部实际构建代，包括自举包，验证通过后才能供本例使用。若发生换代，丢弃本批结果和缓冲诊断，沿用[图重验](#arch-workspace-rebuild)后重新交接，不能将代差异计为用例的预期错误。

### arch-workspace-native-inputs

**原生输入与最终链接失效** `[DONE]`

按[清单字段](manifest.md#清单节与字段定义)将本包 `NativeProviders` 传入 `PackageBuildOptions::NativeProviders`，交给[目标提供方式核验](../../codegen/emit.md#arch-codegen-coff-dll)。依赖包沿用本身的记录，消费包的配置不改写已有机器码。按[构建键](../../inkmeta/schema.md#arch-inkmeta-native-imports)复验受影响的代码。

将 `BuildPlanOptions::NativeToolchainPath` 传入 `ProgramLinkRequest::NativeToolchainPath`。按 `WorkspaceGraph::TopologicalOrder` 将本次链接闭包内的 `NativeSearchDirs`、`NativeLibraries`、`NativeLinkArgs` 分别追加到链接请求的 `NativeSearchDirs`、`NativeLibraries`、`ExtraLinkerArgs`，保留包内书写顺序和重复项。[链接驱动](../driver/linker.md#严格链接执行时序)合并固定代清单中的静态库与 DLL 导入库，按[静态库回引](../driver/linker.md#arch-driver-native-rescan)选择处理方式。按 `EffectiveProfile` 和[调试交付规则](../ecosystem/debug.md#arch-ecosystem-debug-delivery)填写后端参数与 `StripSymbols`。链接成功后从 `ProgramLinkResult::EmittedArtifacts` 记录实际交付。

最终链接复验包括实际包代、[原生工具链输入](../ecosystem/debug.md#arch-ecosystem-native-inputs)、原生库、实际重扫计划与参数、调试产物与剥离选项。仅链接输入变化时重做链接，不据此废弃仍有效的语义结果。验收先替换同目标的原生链接输入，再单独改变影响调用的提供方式，核对链接和包代码各自的复用结果。

## 构建指纹与代际缓存布局

`ArtifactCacheStore` 在 `<target-dir>/<target_triple>/<profile>/` 下按包指纹隔离各包产物，与 [`.inkmeta` 代际发布协议](../../inkmeta/schema.md#arch-inkmeta-publication)无缝衔接：

1. **包构建指纹（`PackageFingerprint`）**：对规范包名、版本号、`IsExecutableRoot`、`IsUnitTestBuild`、[生效档案](manifest.md#arch-workspace-profile-defaults)的构建模式、[生效目标](../../sema/session.md#arch-sema-target)、[构建输入](../../inkmeta/schema.md#arch-inkmeta-reuse)中的预算、权限、有序告警策略、[扩展规则名](../../inkmeta/schema.md#arch-inkmeta-warnings)、后端配置（含[实际重定位模型](../../codegen/driver.md#arch-codegen-reloc-model)和[规范化原生提供方式](../../inkmeta/schema.md#arch-inkmeta-native-imports)）、[调用 ABI 版本](../../inkmeta/schema.md#arch-inkmeta-call-abi)、[工作区特性输入](manifest.md#arch-workspace-features)、[规范化的配置键值](../../frontend/preprocessor.md#arch-frontend-preproc-keys)、[当前语义版本](../../inkmeta/schema.md#arch-inkmeta-reuse)、工具链版本及由 `DirectDepIndices` 取得的直接依赖包名和对应指纹按确定性顺序计算 `SHA-256`，指纹只用于选择候选目录，不代替复验。`WorkspaceGraph::EffectiveProfile` 统一提供本次预处理和代码生成配置，调试等级写入 `PackageBuildOptions.DebugInfo`。
2. **源码回退**。每个就绪包的 [`DependencySourceFallback`](../../codegen/driver.md#arch-codegen-dependency-fallback) 绑定至[调度器重建入口](#arch-workspace-rebuild)。
3. **无并发竞争与旧代回收**：
   - 并行工作项分别持有 `SourceManager`、`FrontendContext` 和缓冲式 `DiagnosticConsumer`，遵守[请求隔离](../../sema/session.md#arch-sema-config)和[名称池同步](../../frontend/README.md#arch-frontend-name-pool)。成功和失败的尝试都将来源管理器与诊断交给 `AttemptDiagnostics`。撤销尝试时整批丢弃。
   - `ArtifactCacheStore::gcUnreferencedGenerations()` 和 `clean` 只能按[代际发布协议的回收步骤](../../inkmeta/schema.md#arch-inkmeta-publication)删除文件。以读者固定旧代后延迟打开对象、期间并发发布和清理为验收场景。I/O 失败报 [`INK-W0009`](../diagnostics.md#工程与工作区诊断码表-ink-w)。

**跨工作项的诊断交付**

主线程按拓扑序交付最终有效轮次的诊断。`deliver` 在释放批次前按来源管理器和原 `SourceId` 逐项查找缓冲区，向调用者提供的 `DeliverySources` 登记该次读取的原始文件名与字节，为本批复用新编号。[无正文行号表与跨文件关联项](../../sema/diagnostics.md#arch-sema-diagnostics)沿用 Core 的登记和回退规则。重映射主位置和每项有效的关联来源，保留无来源标记、原字节范围、参数与[有效级别](../diagnostics.md#arch-core-diagnostic-severity)。不得按路径重读文件或合并同路径的不同内容。

调用方使 `DiagnosticEngine` 和[格式化器](../diagnostics.md#arch-toolchain-cli-common)共用 `DeliverySources`，直到整批输出完成。用两个包内的同名文件和跨文件说明，在线程退出后替换磁盘内容，核对人类可读输出及 SARIF 的原始定位。再让其中一个包换代，检查新旧诊断没有混合。

### arch-workspace-rebuild

**合并并发重建** `[DONE]`

1. 调度器为本次构建维护共享任务表，键为依赖包的规范身份、有效配置指纹与[失败代标识](../../codegen/driver.md#arch-codegen-dependency-fallback)。同键只有一个执行者，其他请求共享完成结果，包括失败。不得持表锁进行 I/O 或等待。执行者可在当前工作线程直接重建，避免全部工作线程被等待者占满。无源码包交还原错误。
2. 对源码包关闭同包增量并重建。返回清单路径的同时，调度器持有[固定代结果](../../codegen/driver.md#arch-codegen-outputs)。每次挂载都核对实际构建代，路径相同不表示代相同。若外部发布又换代，须重新核验整张图。
3. 每次尝试绑定 [`AcquirePublicationPermit`](../../codegen/driver.md#arch-codegen-outputs)。在选定代集合的同步保护下核对尝试身份和实际挂载的全部依赖代，缓存命中也检查候选本身。过期则拒绝许可。有效许可阻止相关选定代被替换，不能持共享任务表锁等待许可。许可只协调调度器内的选择，不替代[跨进程发布锁及读租约](../../inkmeta/schema.md#arch-inkmeta-publication)。
4. 更新选定代时，沿反向依赖使仍引用旧代的运行中和已完成消费者失效。收取结果时再次检查尝试身份与代集合，最终链接前固定一致的闭包，撤销过时结果与缓冲诊断，按拓扑序重验或重算，直至所有参与者使用同一组代。重试终止条件沿用[包级回退](../../codegen/driver.md#arch-codegen-dependency-fallback)。

同时令 A、B 懒读同一损坏的 D，另有 C 已消费旧 D，验证一次重建、C 被重验以及重建失败时无重复执行。

另让消费者 E 在旧 D 仍有效时完成编译，并在请求[发布许可](../../codegen/driver.md#arch-codegen-outputs)前暂停。待调度器选定 D 的新代后恢复 E，检查旧尝试返回 `NeedsReschedule`，重排后最终结果只引用新代。将 E 换成已找到缓存候选的请求再测，确认旧候选及其告警未交付。

### arch-workspace-cancellation

**工作区请求取消** `[DONE]`

`BuildPlanOptions::Cancel` 持有本次构建或检查的 [Core 令牌](../../sema/query.md#arch-sema-query-cancellation)。调度器将同一信号传入 `PackageBuildOptions::Cancel`、仅检查的 `SemaSessionOptions::Cancel`、依赖重建的 `BuildPlanOptions::Cancel` 和[最终链接](../driver/linker.md#严格链接执行时序)的 `ProgramLinkRequest::Cancel`。`ParallelBuildScheduler::execute` 通过 `BuildExecutionResult::Cancelled` 单独交付已取消状态。调用方按[批次退出规则](../diagnostics.md#arch-toolchain-cli-common)合并该状态和 `deliver` 实际交付的结果。

1. 在派发任务、接受结果、重试或重排、开始链接及最终交付前检查信号。观察到取消后停止派发，不再将过时结果加入队列。收取包结果时先检查请求令牌和 `PackageBuildResult::Cancelled`，再解释 `NeedsReschedule`。取消优先于[换代重排](#arch-workspace-rebuild)，`--keep-going` 不使取消失效。
2. 在审批[发布许可](../../codegen/driver.md#arch-codegen-outputs)的同一同步边界检查取消，包括直接命中整包缓存的路径。取消先发生时不授予许可，丢弃未发布产物和本轮缓冲诊断。收到空许可时先检查取消，未取消才按尝试过期处理。已取得许可的原子操作允许收尾，已切换的缓存代不回滚。即使缓存已命中，也不向已取消请求交付成功结果。
3. 链接已经开始时可终止独立的链接进程或等待本次调用完成清理。收到 `ProgramLinkResult::Status == LinkStatus::Cancelled` 后按取消处理。释放在途任务及其租约，丢弃未提交的临时输出，保留已提交产物。

分别在仅检查的递归求值中、缓存命中交付前、许可取得前后和原生链接开始后触发取消，核对完成状态、发布清单、临时文件及诊断。再让依赖换代与取消同时发生，确认没有重排。使用新令牌重发同一请求，结果与干净构建一致。[IDE 快照交付](../ide/analysis.md#arch-ide-snapshot-inputs)另验。

### arch-workspace-check

**只检查的跨包交接** `[DONE]`

`CheckOnly` 在无构建缓存的工作区也能执行。源码节点走 [Sema 封口](../../sema/driver.md#arch-sema-driver)，把当轮只读语义闭包交给下游，不调用代码生成、发布或原生链接。无源码依赖仍按[依赖挂载规则](../../inkmeta/schema.md#arch-inkmeta-reuse)核验并固定。

[检查库](../README.md#工具链模块依赖-dag严格无环)按源码节点提供封口与挂载入口。外层调度器和 IDE 各自传入本轮文件视图、配置、取消令牌及已选依赖。模型头只提供图，`CheckedPackage` 与消费侧适配器的公开头不引入 `PackageBuildOutcome` 或后端头文件。

每个成功节点交付的 `CheckedPackage` 持有源码、语法树、语义存储及已固定依赖的只读快照。下游按模块创建绑定到**消费会话**的 [`ModuleInterface`](../../sema/session.md#arch-sema-session) 适配器，经 `attachMetadataModule` 挂载，包含[中间目录](../../sema/resolve.md#arch-sema-module-graph)。内存适配器的 `isLoadedFromMetadata()` 返回 `false`。适配器读取封口数据，按[快照来源](#arch-workspace-check-identity)重建身份。模板实例化、解码缓存和查询仅写入各消费会话。快照保持到最后一个消费者释放，失败节点不交付，下游不得退回其历史成功代。

封口失败按[仅语义路径](../driver/inkc.md#arch-driver-emit-plan)交付诊断。检查结果不填写代码、清单或最终链接路径，不得传入程序链接器。验收从空目录检查 A → B，再修改 A 的导出模板体重查，核对 B 观察到新结果且无新发布代。

#### arch-workspace-check-identity

**内存快照的身份与转发**

声明与类型按[完整声明键](../../inkmeta/schema.md#arch-inkmeta-identity)和[类型键](../../sema/types.md#arch-sema-type-key)映射。对有独立身份的表项，每个消费会话的全部适配器共用一张双向表，记录原始来源与本会话相应种类的 ID。首次读取时分配或登记，其他导入路径复用。封口时将反向表连同依赖快照冻结到 `CheckedPackage`，转发时沿用原始来源，只有本包新建的表项才归本快照。

- 内存来源由原快照身份、表项种类和原表内编号组成。每次重查产生独立快照身份，原编号只用于在该快照中定位。消费端不得直接使用上游局部 ID，也不为快照生成构建 UUID。
- 对已发布依赖，冻结反向表前用 [`PackageStoreRegistry::visitSessionOrigins`](../../inkmeta/schema.md#核心类字段与接口) 补入原始来源。下游通过自己的注册表从固定的原代恢复，与直接挂载该依赖共用解码结果。来源缺失时返回 [`ModuleLoadError`](../../sema/driver.md#arch-sema-load-failure)，禁止按值猜测或另建副本。

适配器在返回签名、模板、求值体或常量之前，递归处理其中的内存来源引用。

1. 重新登记[语法根](../../sema/generics.md#arch-sema-syntax-root)与 `QuoteTemplate`。按[卫生标记表](../../sema/resolve.md#arch-sema-quote-hygiene)将原模块根映射到消费侧的 `rootHygieneForModule`，其余 `ScopeMark` 与 `ExpansionMark` 分开映射。保留标记顺序与 `IsCallSite`，单独映射非空 `LastExpansionMark`。
2. 遇到嵌套替换时，经原会话的 `findFragmentByOwner` 归并回放别名。按[片段登记流程](../../sema/session.md#arch-sema-fragment-owners)先预留目标再填槽，用消费侧主所有者替换占位符的所有者，核对原槽下标和动态名称标志。
3. 在消费侧 [`ConstValPool`](../../sema/comptime.md#arch-sema-comptime) 分别以 `internReadonlySlot` 和 `allocateAttrRecordSlot` 恢复独立只读槽与[属性挂载槽](../../sema/expand.md#arch-sema-attr-pipeline)。重映射视图所指的槽以及记录隐藏的声明、宿主和实例，按[阶段视图](../../sema/reflect.md#arch-sema-stage-views)重建骨架并调用 `registerStageView` 后再驻留常量。

验收让 C 同时读取 A 和经 B 转发的 A，复用[跨包验收](../../inkmeta/schema.md#arch-inkmeta-checks)的重复属性、嵌套替换、只读序列以及[阶段视图的回归用例](../../sema/reflect.md#arch-sema-stage-views)。先走全内存路径，再将 A 换成固定的已发布依赖。两种配置都交换直接导入和转发的加载顺序，在独立消费会话中核对身份关系。

## 核心类与核心接口

```cpp
namespace ink::workspace
{
    struct UiSourceGroup
    {
            std::string PackageName;
            std::string RootDir;
            std::vector<std::string> SourceFiles;
    };

    struct PackageNode
    {
            std::uint32_t NodeIndex = 0;
            PackageManifestSpec Manifest;
            std::vector<std::string> SourceFiles;
            std::optional<std::string> IntegrationRootDir;
            std::vector<std::string> IntegrationSourceFiles;
            std::optional<std::string> UiRootDir;
            std::vector<std::string> UiSourceFiles;
            std::vector<UiSourceGroup> UiGroups;
            bool IsUnitTestBuild = false;
            std::optional<std::string> PrebuiltInkMetaPath;
            std::optional<std::array<std::uint8_t, 16>> PrebuiltBuildUuid;
            std::vector<std::uint32_t> DirectDepIndices;
            std::unordered_map<std::string, bool> FeatureInputs;
            std::string FingerprintHex;
    };

    struct TestGraphSpec
    {
            std::string OwnerPackageName;
            TestGraphKind Kind = TestGraphKind::Unit;
            std::shared_ptr<const struct WorkspaceGraph> Graph;
            std::vector<std::uint32_t> DirectDepIndices;
    };

    struct WorkspaceGraph
    {
            WorkspaceManifestSpec RootSpec;
            LockfileDocument Lockfile;
            std::vector<PackageNode> Nodes;
            std::vector<std::uint32_t> TopologicalOrder; // 被依赖包在前，消费包在后；环报 INK-W0004
            std::unordered_map<std::string, std::uint32_t> NameToNode;
            std::vector<TestGraphSpec> TestGraphs;
            ProfileSpec EffectiveProfile;
            std::unordered_map<std::string, sema::PackageFilePermission> BuildFileAccess;
    };

    struct BuildPlanOptions
    {
            std::string ProfileName = "debug";
            ProfileOverrides ProfileOptions;
            core::CancellationToken Cancel;
            std::string TargetDir;
            driver::TargetSpecRequest TargetSpec;
            std::string ExplicitSysroot;
            std::optional<std::string> NativeToolchainPath;
            std::vector<std::string> SelectedPackages; // 选择规则见 manifest.md 的工作区成员选择
            bool AllWorkspaceMembers = false;
            std::vector<std::string> ExtraFeatures;
            std::vector<std::string> RequiredDisabledFeatures;
            bool AllFeatures = false;
            bool NoDefaultFeatures = false;
            std::unordered_map<std::string, frontend::preprocessor::PreprocessorConfigValue> ConfigOverrides;
            driver::ConfigLimitOverrides LimitOverrides;
            std::unordered_map<std::string, sema::PackageFilePermission> FileAccessGrants;
            std::uint32_t ParallelJobs = 0; // 0 表示按宿主逻辑核心数
            bool CheckOnly = false;
            bool BuildUnitTests = false;
            bool DiscoverIntegrationTests = false;
            bool BuildDocTests = false;
            bool DiscoverUiTests = false;
            bool Locked = false;
            bool Frozen = false;
            bool Offline = false;
            bool KeepGoing = false;
            bool Timings = false;
            std::string LinkerChoice = "lld";
    };

    struct AttemptDiagnostics
    {
            std::shared_ptr<const core::SourceManager> Sources;
            std::vector<core::Diagnostic> Entries;
    };

    struct PackageBuildOutcome
    {
            std::uint32_t NodeIndex = 0;
            bool IsExecutableRoot = false;
            bool Succeeded = false;
            bool ReusedFromCache = false;
            std::shared_ptr<const struct CheckedPackage> Checked; // 仅检查模式
            std::shared_ptr<const codegen::PackageBuildResult> Build; // 普通构建持有租约
            std::string OutputInkMetaPath;
            std::string OutputCodeArtifactPath;
            std::optional<std::string> FinalLinkedArtifactPath;
            std::vector<std::string> LinkedArtifacts;
    };

    struct BuildExecutionResult
    {
            bool Cancelled = false;
            std::vector<PackageBuildOutcome> Outcomes;
    };

    class WorkspaceResolver final
    {
        public:
            static std::span<const core::Version> supportedLanguageVersions() noexcept;
            static std::expected<WorkspaceGraph, core::Diagnostic> resolve(std::string_view StartDir, const BuildPlanOptions& Options);
    };

    class ArtifactCacheStore final
    {
        public:
            explicit ArtifactCacheStore(std::string CacheRootDir);

            std::string packageInkMetaPath(const PackageNode& Node, std::string_view CanonicalTriple, std::string_view Profile) const;
            std::string packageObjectPath(const PackageNode& Node, std::string_view CanonicalTriple, std::string_view Profile) const;
            std::string finalArtifactPath(const PackageNode& Node, std::string_view CanonicalTriple, std::string_view Profile) const;
            std::expected<void, core::Diagnostic> clean(std::optional<std::string_view> OnlyPackage, std::optional<std::string_view> OnlyTriple);
            std::expected<std::size_t, core::Diagnostic> gcUnreferencedGenerations();

        private:
            std::string CacheRootDir;
    };

    class ParallelBuildScheduler final
    {
        public:
            ParallelBuildScheduler(const WorkspaceGraph& Graph, ArtifactCacheStore& Cache, core::SourceManager& DeliverySources, core::DiagnosticEngine& Diagnostics);

            std::expected<BuildExecutionResult, core::Diagnostic> execute(const BuildPlanOptions& Options);

        private:
            std::expected<std::string, core::Diagnostic> rebuildDependencyFromSource(const codegen::FailedDependency& Failure, const BuildPlanOptions& Options, const driver::ResolvedTargetSpec& Target);
            void deliver(const AttemptDiagnostics& Batch);

            const WorkspaceGraph& Graph;
            ArtifactCacheStore& Cache;
            core::SourceManager& DeliverySources;
            core::DiagnosticEngine& Diagnostics;
    };
} // namespace ink::workspace
```

---

### arch-workspace-cli

**`ink` 内置子命令与共享工作区选择参数** `[DONE]`

本节是 `ink` 共享工作区选择选项（`-p`、`--workspace`、`--profile`、`--release`、`--features`、`--all-features`、`--no-default-features`、`--target-dir`、`-j`、`--locked`、`--frozen`、`--offline`、`--manifest-path`）的**唯一事实来源（SSOT）**；下游子命令（`ink test`、`ink lint`、`ink doc`、`ink fmt`）直接复用本节工作区选项，不重复定义。公共帮助/版本/输出选项见 [公共 CLI 契约](../diagnostics.md#arch-toolchain-cli-common)，目标与预处理选项复用 [`arch-driver-inkc`](../driver/inkc.md#arch-driver-inkc)。

成员选择见[工作区成员选择](manifest.md#工作区成员选择)。`--features <F1,F2>`、`--all-features` 和 `--no-default-features` 分别写入 `ExtraFeatures`、`AllFeatures` 和 `NoDefaultFeatures`，由[工作区特性求值](manifest.md#arch-workspace-features)解释。缺省选 `debug`。`--profile <NAME>` 指定构建档案，`--release` 选择 `release`。同时指定不同档案按[参数冲突](../diagnostics.md#驱动与链接诊断码表-ink-d)处理。`ProfileOptions` 只记录本次显式提供的字段，按[档案覆盖顺序](manifest.md#arch-workspace-profile-defaults)计算结果。

构建、检查和消费这些请求的工具支持可重复的 `--grant-comptime-abs-io <PKG>` 与 `--grant-comptime-outside-io <PKG>`。每次只为指定规范包名开启 `FileAccessGrants` 中对应的一项，不接受通配授权。两项分别传入[读取授权合成](manifest.md#arch-workspace-comptime-access)。工程模式不把[独立驱动](../driver/inkc.md#arch-driver-inkc)的无包名开关扩散到闭包。

| 命令 | 专属参数 | 行为 |
| --- | --- | --- |
| `ink new <DIR>` / `ink init [DIR]` | `--lib`（默认）\| `--bin`、`--name <PKG>`、`--no-core`、`--vcs <git\|none>` | 生成 `ink.toml` 与 `src/mod.ink` 骨架（`init` 作用于已有目录） |
| `ink build [OPTIONS]` | 共享工作区选项 + [目标、配置及代码生成选项](../driver/inkc.md#arch-driver-inkc)（含 `--native-toolchain <PATH>`） + `--keep-going`、`--timings`、`--linker <...>`、`--message-format <none\|json>` | 按 DAG 并发构建选中包。`lib` 仅发布包，`staticlib`、`dylib`、`bin` 按种类调用 [`ProgramLinker`](../driver/linker.md#arch-driver-linker) 归档或链接，透传 `LinkerChoice`。内建 LLD 的[并发边界](../driver/linker.md#内建-lld-的并发边界)由调用器控制。`Timings` 控制构建计时，`--message-format=json` 在 stdout 输出机器可读的 `build_summary` 产物清单 |
| `ink check [OPTIONS]` | 同 `ink build`（忽略链接器选项） | 执行[只检查的跨包交接](#arch-workspace-check) |
| `ink run [OPTIONS] [-- <APP_ARGS...>]` | `--bin <PKG>`、`--profile <NAME>`、`--release` + 共享构建选项 | 构建所选可执行目标后，将[分隔符后的实参](../diagnostics.md#响应文件与参数透传)原样传给子进程。透传宿主取得的[程序退出码](../../../semantic/01-basic-concepts.md#basic-program-entry) |
| `ink pkg add <SPEC>` | `--dev`、`--path <DIR>`、`--git <URL>`、`--rev <REV>`、`--meta <PATH>`、`--features <F1,F2>`、`--no-default-features`、`--dry-run` | 校验依赖项，写入 `ink.toml` 并同步更新[共享锁](manifest.md#arch-workspace-lockfile)。`--dev` 仅调整[开发依赖](manifest.md#arch-workspace-dev-dependencies) |
| `ink pkg remove <PKG>` | `--dev`、`--dry-run` | 从清单移除依赖并裁剪 `ink.lock` 孤立项 |
| `ink pkg update [PKG...]` | `--aggressive`、`--dry-run` | 按[版本约束](manifest.md#arch-workspace-version-req)重新求解请求更新的包并刷新锁文件 |
| `ink pkg tree` | `--duplicates`、`--invert <PKG>`、`--depth <N>`、`--format <text\|json>` | 打印解析后的包依赖 DAG 与重复/特性汇总 |
| `ink pkg vendor [DIR]` | `--locked`、`--no-delete` | 将全部外部依赖复制到本地离线目录并生成配置片段 |
| `ink pkg publish` | `--registry <NAME>`、`--allow-dirty`、`--dry-run`、`--prebuilt-target <TRIPLE>` 与共享工作区选项 | 校验清单与构建通过后打包[发布](#arch-workspace-remote-registry)源码包或[无源码发行包](#arch-workspace-prebuilt)。可选[特性变体](../../inkmeta/schema.md#arch-inkmeta-feature-variant)的发行包一并交付求值所需的清单信息 |
| `ink clean` | `-p <PKG>`、`--target <TRIPLE>`、`--doc`、`--gc-only` | 按[缓存清理规则](#arch-workspace-scheduler)清理，`--gc-only` 仅回收过时代 |

### arch-workspace-prebuilt

**无源码发行物的组装** `[DONE]`

`ink pkg publish` 为预编译目标按依赖顺序组装发行闭包。已有[仓库登记](#arch-workspace-remote-registry)的依赖先核对源码身份、版本和[选定变体](manifest.md#arch-workspace-variant-discovery)，按登记摘要取得并固定真实归档与构建代。构建下游时使用该归档，不为同一依赖重新生成等价但代号不同的包。

仅对待构建的源码包，在独立暂存目录中给包驱动提供[单包归档回调](../../codegen/driver.md#arch-codegen-package-archive)。回调捕获目标和归档器，调用 [`NativeLinkerInvoker::createStaticArchive`](../driver/linker.md#核心类与核心接口)，`PackageArtifacts` 传空，`ExtraObjects` 只传回调收到的目标路径。每包使用同目录的清单与配套文件，按[固定代结果](../../codegen/driver.md#arch-codegen-outputs)取文件并保持清单相对路径。若 A 重新发布，依赖 A 旧代的 B 须对新代重新核验，不能只替换 B 所引用的文件。

本地打包回归让 B 依赖 A，将打包组件交付的两份发行物移到新目录，移走源码，让 C 消费 B 并链接完整闭包。检查 B 的归档不含 A 的成员，A 的强定义只输入一次、启动记录只出现一次。对照[最终静态归档](../driver/linker.md#配套目标和静态归档)核对成员归属。另用 `--dry-run` 检查命令行预演，不依赖预演结束后保留临时产物。

### arch-workspace-remote-registry

**远程仓库发布与获取协议** `[DONE]`

[`ink pkg publish --registry`](#arch-workspace-cli) 和 [`WorkspaceResolver::resolve`](#arch-workspace-scheduler) 从用户或工程配置取得仓库名对应的 HTTP(S) 服务。凭据不写入工程清单、发行清单或锁文件。索引与清单使用 JSON，归档按内容摘要传输。

> [!NOTE]
> 当前 `HttpRegistryTransport` 在 Windows 宿主上通过 WinHTTP 同时支持 `http://` 与 `https://`；POSIX 宿主当前仅支持 `http://`，`https://` 需接入 TLS 传输库前会显式报错返回。远程仓库远程源码归档拉取与解包尚未启用。

| 路径 | 读取与发布职责 |
| --- | --- |
| `/v1/packages/{name}/index.json` | 列出该规范包名可用的版本，供[版本求解](manifest.md#arch-workspace-version-req)使用 |
| `/v1/packages/{name}/{version}/manifest.json` | 读取版本清单，登记该版本的源码或追加预编译变体 |
| `/v1/artifacts/{sha256}` | 暂存或取得与摘要相符的不可变归档 |

版本清单提供源码身份、[最低语言版本](manifest.md#最低语言版本)、依赖声明、可获取的归档摘要和[发行变体选择](manifest.md#arch-workspace-variant-discovery)所需的输入。预编译项包含目标与 ABI、有效特性、默认变体标识、构建代、依赖包版本和所需构建代。保留特性声明以及[有效特性求值](../../inkmeta/schema.md#arch-inkmeta-feature-variant)所需的关系。无源码消费时能据此取得完整依赖闭包，不要求下载源码。

1. **本地准备**。按选项构建源码包或[预编译发行物](#arch-workspace-prebuilt)，计算摘要。`--dry-run` 只做本地预演，不上传或提交。离线限制沿用[锁文件与离线模式](manifest.md#arch-workspace-lockfile)。
2. **原子登记**。先暂存并核验归档，再将版本清单及其索引更新一起发布。在同一提交边界按[固定闭包](manifest.md#arch-workspace-variant-discovery)核对每项依赖的版本、变体和所需代均可由登记结果取得。分批发布时先登记上游，缺少所需代时不得发布下游。相同包名和版本只对应同一源码。可为同一来源追加不同目标、ABI 或有效特性组合的变体。对同一源码条目或同一变体键，重复提交相同内容按成功处理，不同内容拒绝覆盖。重试同次提交时复用首次暂存的清单及归档。核验失败时保持原登记可读，不暴露缺失归档的新条目。
3. **获取**。`WorkspaceResolver` 从[依赖声明](manifest.md#依赖声明与求解输入)和[已锁记录](manifest.md#arch-workspace-lockfile)确定所需的源码或预编译闭包。需要[联合求解](manifest.md#arch-workspace-version-req)时读包名索引与候选版本清单。选中产物后按摘要读取归档，核对下载内容的 `SHA-256` 后交给本地缓存。预编译依赖按清单的版本与构建代取得，按[加载与依赖复验](../../inkmeta/schema.md#加载与依赖复验)核对整图。不能用同名包的另一个构建代替换上游。

例如，在隔离仓库用 `PUT` 暂存归档，`POST` 向版本清单登记源码和同版追加的两个特性变体，`GET` 读取两级索引和归档。重复同一提交，再尝试覆盖已登记的变体和提交摘要不符的归档。核对前者幂等、后两者失败且原条目不变。从空缓存分别按版本依赖获取源码、按[索引依赖](manifest.md#arch-workspace-variant-discovery)首次选择预编译变体，再清空缓存从锁定项获取完整闭包，核对无源码链接、变体不匹配和离线复用。对照预演前后的远程索引、清单和归档，确认均未变化。

再分两次命令发布 A 和依赖它的 B，清空本地暂存后再准备 B。核对 B 记录仓库中的 A 代，移走 A 的源码后新客户仍能获取全图。另将 B 的所需代换成未登记代，确认登记失败且索引不变。
