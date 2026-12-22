# 工作区构建图、代际缓存调度与 `ink` 命令参数

- **源码路径**：`src/include/ink/toolchain/workspace/`（`workspace_graph.h`、`artifact_cache.h`、`build_scheduler.h`）、`src/lib/toolchain/workspace/`、`src/tools/ink/`

---

### arch-workspace-scheduler

**跨包 DAG 调度（`ParallelBuildScheduler`）与代际缓存管理（`ArtifactCacheStore`）** `[DONE]`

调度器使用已通过[跨包物理身份核验](manifest.md#arch-workspace-source-identity)的工程图。源码节点直接取[已划分的文件集合](manifest.md#arch-workspace-test-roots)和[冻结的特性输入](manifest.md#arch-workspace-features)。选定[无源码发行变体](../../inkmeta/schema.md#arch-inkmeta-feature-variant)时，`WorkspaceResolver` 将清单的 `buildUuid()` 和 `effectiveFeatures()` 分别写入 `PackageNode::PrebuiltBuildUuid` 和 `FeatureInputs`。每次挂载都与节点记录核对，发生换代时重新解析，不能只凭路径复用。对每个消费节点遍历其依赖闭包，按该节点的 `DirectDepIndices` 填入 [`DependencyInput::IsDirect`](../../inkmeta/schema.md#arch-inkmeta-dependency-edges)，重建时沿用同一张图。

## 构建指纹与代际缓存布局

`ArtifactCacheStore` 在 `<target-dir>/<target_triple>/<profile>/` 下按包指纹隔离各包产物，与 [`.inkmeta` 代际发布协议](../../inkmeta/schema.md#arch-inkmeta-publication)无缝衔接：

1. **包构建指纹（`PackageFingerprint`）**：对规范包名、版本号、[生效目标](../../sema/session.md#arch-sema-target)、[构建输入](../../inkmeta/schema.md#arch-inkmeta-reuse)中的预算、权限、有序告警策略、后端配置、[调用 ABI 版本](../../inkmeta/schema.md#arch-inkmeta-call-abi)、[工作区特性输入](manifest.md#arch-workspace-features)、`config.*` 键值、工具链版本及由 `DirectDepIndices` 取得的直接依赖包名和对应指纹按确定性顺序计算 `SHA-256`，指纹只用于选择候选目录，不代替复验。将档案中的调试等级传给 `PackageBuildOptions.DebugInfo`。
2. **源码回退**。每个就绪包的 [`DependencySourceFallback`](../../codegen/driver.md#arch-codegen-dependency-fallback) 绑定至[调度器重建入口](#arch-workspace-rebuild)。
3. **无并发竞争与旧代回收**：
   - 并行工作项分别持有 `SourceManager`、`FrontendContext` 和缓冲式 `DiagnosticConsumer`，遵守[请求隔离](../../sema/session.md#arch-sema-config)和[名称池同步](../../frontend/README.md#arch-frontend-name-pool)。主线程按拓扑序交付最终有效轮次的诊断。
   - `ArtifactCacheStore::gcUnreferencedGenerations()` 和 `clean` 只能按[代际发布协议的回收步骤](../../inkmeta/schema.md#arch-inkmeta-publication)删除文件。以读者固定旧代后延迟打开对象、期间并发发布和清理为验收场景。I/O 失败报 [`INK-W0009`](../diagnostics.md#工程与工作区诊断码表-ink-w)。

### arch-workspace-rebuild

**合并并发重建**

1. 调度器为本次构建维护共享任务表，键为依赖包的规范身份、有效配置指纹与[失败代标识](../../codegen/driver.md#arch-codegen-dependency-fallback)。同键只有一个执行者，其他请求共享完成结果，包括失败。不得持表锁进行 I/O 或等待。执行者可在当前工作线程直接重建，避免全部工作线程被等待者占满。无源码包交还原错误。
2. 对源码包关闭同包增量并重建。返回清单路径的同时，调度器持有[固定代结果](../../codegen/driver.md#arch-codegen-outputs)。每次挂载都核对实际构建代，路径相同不表示代相同。若外部发布又换代，须重新核验整张图。
3. 每次尝试绑定 [`AcquirePublicationPermit`](../../codegen/driver.md#arch-codegen-outputs)。在选定代集合的同步保护下核对尝试身份和实际挂载的全部依赖代，缓存命中也检查候选本身。过期则拒绝许可。有效许可阻止相关选定代被替换，不能持共享任务表锁等待许可。许可只协调调度器内的选择，不替代[跨进程发布锁及读租约](../../inkmeta/schema.md#arch-inkmeta-publication)。
4. 更新选定代时，沿反向依赖使仍引用旧代的运行中和已完成消费者失效。收取结果时再次检查尝试身份与代集合，最终链接前固定一致的闭包，撤销过时结果与缓冲诊断，按拓扑序重验或重算，直至所有参与者使用同一组代。重试终止条件沿用[包级回退](../../codegen/driver.md#arch-codegen-dependency-fallback)。

同时令 A、B 懒读同一损坏的 D，另有 C 已消费旧 D，验证一次重建、C 被重验以及重建失败时无重复执行。

### arch-workspace-check

**只检查的跨包交接**

`CheckOnly` 在无构建缓存的工作区也能执行。源码节点走 [Sema 封口](../../sema/driver.md#arch-sema-driver)，把当轮只读语义闭包交给下游，不调用代码生成、发布或原生链接。无源码依赖仍按[依赖挂载规则](../../inkmeta/schema.md#arch-inkmeta-reuse)核验并固定。

调度器持有每个成功节点的 `CheckedPackage`，其中包含拥有源码、语法树、语义存储及已固定依赖的只读快照。下游按模块创建绑定到**消费会话**的 [`ModuleInterface`](../../sema/session.md#arch-sema-session) 适配器，经 `attachMetadataModule` 挂载，包含[中间目录](../../sema/resolve.md#arch-sema-module-graph)。内存适配器的 `isLoadedFromMetadata()` 返回 `false`。按完整声明键和类型键将身份映射到消费会话，同一原包的多条导入路径共用映射。适配器读取封口数据，模板实例化、解码缓存和查询写入各消费会话，禁止跨包直接复用局部 ID 或并发修改上游会话。快照保持到最后一个消费者释放，失败节点不交付，下游不得退回其历史成功代。

封口失败按[仅语义路径](../driver/inkc.md#arch-driver-emit-plan)交付诊断。检查结果不填写代码、清单或最终链接路径，不得传入程序链接器。验收从空目录检查 A → B，再修改 A 的导出模板体重查，核对 B 观察到新结果且无新发布代。

## 核心类与核心接口

```cpp
namespace ink::workspace
{
    struct PackageNode
    {
            std::uint32_t NodeIndex = 0;
            PackageManifestSpec Manifest;
            std::vector<std::string> SourceFiles;
            std::optional<std::string> IntegrationRootDir;
            std::vector<std::string> IntegrationSourceFiles;
            std::optional<std::array<std::uint8_t, 16>> PrebuiltBuildUuid;
            std::vector<std::uint32_t> DirectDepIndices;
            std::unordered_map<std::string, bool> FeatureInputs;
            std::string FingerprintHex;
    };

    struct WorkspaceGraph
    {
            WorkspaceManifestSpec RootSpec;
            LockfileDocument Lockfile;
            std::vector<PackageNode> Nodes;
            std::vector<std::uint32_t> TopologicalOrder; // 被依赖包在前，消费包在后；环报 INK-W0004
            std::unordered_map<std::string, std::uint32_t> NameToNode;
    };

    struct BuildPlanOptions
    {
            std::string ProfileName = "debug";
            std::string TargetDir;
            driver::TargetSpecRequest TargetSpec;
            std::string ExplicitSysroot;
            std::vector<std::string> SelectedPackages; // 选择规则见 manifest.md 的工作区成员选择
            bool AllWorkspaceMembers = false;
            std::vector<std::string> ExtraFeatures;
            std::vector<std::string> RequiredDisabledFeatures;
            bool AllFeatures = false;
            bool NoDefaultFeatures = false;
            std::unordered_map<std::string, frontend::preprocessor::PreprocessorConfigValue> ConfigOverrides;
            std::uint32_t ParallelJobs = 0; // 0 表示按宿主逻辑核心数
            bool CheckOnly = false;
            bool DiscoverIntegrationTests = false;
            bool Locked = false;
            bool Frozen = false;
            bool Offline = false;
            bool KeepGoing = false;
            bool Timings = false;
            std::string LinkerChoice = "lld";
    };

    struct PackageBuildOutcome
    {
            std::uint32_t NodeIndex = 0;
            bool Succeeded = false;
            bool ReusedFromCache = false;
            std::shared_ptr<const struct CheckedPackage> Checked; // 仅检查模式
            std::shared_ptr<const codegen::PackageBuildResult> Build; // 普通构建持有租约
            std::string OutputInkMetaPath;
            std::string OutputCodeArtifactPath;
            std::optional<std::string> FinalLinkedArtifactPath;
    };

    class WorkspaceResolver final
    {
        public:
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
            ParallelBuildScheduler(const WorkspaceGraph& Graph, ArtifactCacheStore& Cache, core::DiagnosticEngine& Diagnostics);

            std::expected<std::vector<PackageBuildOutcome>, core::Diagnostic> execute(const BuildPlanOptions& Options);

        private:
            std::expected<std::string, core::Diagnostic> rebuildDependencyFromSource(const codegen::FailedDependency& Failure, const BuildPlanOptions& Options, const driver::ResolvedTargetSpec& Target);

            const WorkspaceGraph& Graph;
            ArtifactCacheStore& Cache;
            core::DiagnosticEngine& Diagnostics;
    };
} // namespace ink::workspace
```

---

### arch-workspace-cli

**`ink` 内置子命令与共享工作区选择参数** `[DONE]`

本节是 `ink` 共享工作区选择选项（`-p`、`--workspace`、`--profile`、`--release`、`--features`、`--all-features`、`--no-default-features`、`--target-dir`、`-j`、`--locked`、`--frozen`、`--offline`、`--manifest-path`）的**唯一事实来源（SSOT）**；下游子命令（`ink test`、`ink lint`、`ink doc`、`ink fmt`）直接复用本节工作区选项，不重复定义。公共帮助/版本/输出选项见 [公共 CLI 契约](../diagnostics.md#arch-toolchain-cli-common)，目标与预处理选项复用 [`arch-driver-inkc`](../driver/inkc.md#arch-driver-inkc)。

成员选择见[工作区成员选择](manifest.md#工作区成员选择)。`--features <F1,F2>`、`--all-features` 和 `--no-default-features` 分别写入 `ExtraFeatures`、`AllFeatures` 和 `NoDefaultFeatures`，由[工作区特性求值](manifest.md#arch-workspace-features)解释。`--profile` 始终指定构建档案，`--release` 选择 `release` 构建档案。

| 命令 | 专属参数 | 行为 |
| --- | --- | --- |
| `ink new <DIR>` / `ink init [DIR]` | `--lib`（默认）\| `--bin`、`--name <PKG>`、`--no-core`、`--vcs <git\|none>` | 生成 `ink.toml` 与 `src/mod.ink` 骨架（`init` 作用于已有目录） |
| `ink build [OPTIONS]` | 共享工作区选项 + 目标/配置选项 + `--keep-going`、`--timings`、`--linker <...>` | 按 DAG 并发构建选中包；`lib` 仅发布包，`staticlib`、`dylib`、`bin` 按种类调用 [`ProgramLinker`](../driver/linker.md#arch-driver-linker) 归档或链接，透传 `LinkerChoice`。`Timings` 控制构建计时 |
| `ink check [OPTIONS]` | 同 `ink build`（忽略链接器选项） | 执行[只检查的跨包交接](#arch-workspace-check) |
| `ink run [OPTIONS] [-- <APP_ARGS...>]` | `--bin <PKG>`、`--profile <NAME>`、`--release` + 共享构建选项 | 构建可执行目标后派生子进程执行并透传退出码（依赖 [`basic-program-entry`](../../../semantic/01-basic-concepts.md#basic-program-entry) `[OPEN]`） |
| `ink pkg add <SPEC>` | `--dev`、`--path <DIR>`、`--git <URL>`、`--rev <REV>`、`--meta <PATH>`、`--features <F1,F2>`、`--no-default-features`、`--dry-run` | 校验并写入 `ink.toml` 的依赖项，同步更新 `ink.lock` |
| `ink pkg remove <PKG>` | `--dev`、`--dry-run` | 从清单移除依赖并裁剪 `ink.lock` 孤立项 |
| `ink pkg update [PKG...]` | `--aggressive`、`--dry-run` | 在约束范围内刷新锁文件版本 |
| `ink pkg tree` | `--duplicates`、`--invert <PKG>`、`--depth <N>`、`--format <text\|json>` | 打印解析后的包依赖 DAG 与重复/特性汇总 |
| `ink pkg vendor [DIR]` | `--locked`、`--no-delete` | 将全部外部依赖复制到本地离线目录并生成配置片段 |
| `ink pkg publish` | `--registry <NAME>`、`--allow-dirty`、`--dry-run`、`--prebuilt-target <TRIPLE>` | 校验清单与构建通过后打包发布源码包或无源码 `.inkmeta` 发行包。可选[特性变体](../../inkmeta/schema.md#arch-inkmeta-feature-variant)的发行包一并交付求值所需的清单信息 |
| `ink clean` | `-p <PKG>`、`--target <TRIPLE>`、`--doc`、`--gc-only` | 按[缓存清理规则](#arch-workspace-scheduler)清理，`--gc-only` 仅回收过时代 |
