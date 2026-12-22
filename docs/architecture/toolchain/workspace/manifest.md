# `ink.toml` 工程清单、`ink.lock` 锁文件与包源解析

- **源码路径**：`src/include/ink/toolchain/workspace/`（`manifest.h`、`lockfile.h`、`source_discovery.h`）、`src/lib/toolchain/workspace/`

---

### arch-workspace-manifest

**`ink.toml` 清单模式与 `ManifestLoader`** `[DONE]`

本节是 `ink.toml` 结构与字段语义的**唯一事实来源（SSOT）**。清单编码必须为严格 UTF-8（无 BOM），语法或必填字段错误报 [`INK-W0002`](../diagnostics.md#工程与工作区诊断码表-ink-w)。

## 清单节与字段定义

| 节 | 关键字段 | 约束与编译器映射 |
| --- | --- | --- |
| `[package]` | `name`、`version`、`ink-version`、`kind`（`lib`\|`bin`\|`staticlib`\|`dylib`）、`src-root`（默认 `"src"`）、[`integration-tests`](#arch-workspace-test-roots)、`no-core`（默认 `false`） | `name` 须为合法 NFC 标识符段且不得为保留包名 `std`（冲突报 [`INK-W0006`](../diagnostics.md#工程与工作区诊断码表-ink-w)）；`version` 为 `Major.Minor.Patch` |
| `[workspace]` | `members`、`exclude`、`default-members`、`dependencies`（共享依赖表） | 工作区根可为虚拟工作区（无 `[package]`）或含根包的工作区；所有成员共享同一 `ink.lock` 与 `target/` 缓存根 |
| `[dependencies]` / `[dev-dependencies]` | `<pkg> = { version = "...", path = "...", git = "...", rev = "...", meta = "...", resource-root = "...", features = [...], default-features = true }` | 支持源码包与**无源码发行包**（提供预编译 `.inkmeta` + 配套归档及可选 `resource-root`，对应 [`arch-inkmeta-reuse`](../../inkmeta/schema.md#arch-inkmeta-reuse)）。特性字段交给[工作区特性求值](#arch-workspace-features)。跨包依赖图必须无环（[`INK-W0004`](../diagnostics.md#工程与工作区诊断码表-ink-w)） |
| `[features]` | `<feat> = ["other_feat", "dep_pkg/feat"]`、`default = [...]` | 声明本包合法特性名及传递激活关系，见[工作区特性求值](#arch-workspace-features) |
| `[config]` | `<dotted.key> = <bool \| int \| string>` | 声明本包 Layer 1 `config.<path>` 默认值；CLI `--config` 可覆写 |
| `[comptime]` | `allow-abs-io`、`allow-outside-io`、`max-steps`、`max-call-depth`、`max-heap-bytes`、`max-heap-slots`、`max-template-depth` | 映射至 [`SemaSessionOptions`](../../sema/session.md#arch-sema-session) 与 [`SemaConfigLimits`](../../sema/session.md#arch-sema-config)；安全开关默认关闭且不允许被上游依赖隐式放宽 |
| `[profile.<name>]` | `build-mode`（`debug`\|`release`）、`opt-level`（`0`–`3`）、`debug-info`（`none`\|`line-tables`\|`full`）、`reloc-model`、`code-model`、`strip` | 内置 `debug` 与 `release` 两套默认档案，可自定义扩展档案；未知档案名报 [`INK-W0007`](../diagnostics.md#工程与工作区诊断码表-ink-w) |
| `[native]` | `search-dirs`、`libs`、`link-args` | 在最终 [`ProgramLinker`](../driver/linker.md#arch-driver-linker) 阶段按包依赖拓扑序透传原生库 |

## 工作区成员选择

`ManifestLoader` 将成员目录规范化为相对于工作区根的唯一路径。有根包时纳入根目录，先展开 `members` 并应用 `exclude`，再校验 `default-members` 是有效成员子集。按确定顺序保存完整列表与默认列表。未指定默认列表时使用全部有效成员，显式空列表保留为空。无效条目报 [`INK-W0002`](../diagnostics.md#工程与工作区诊断码表-ink-w)。

`WorkspaceResolver` 先选构建根，再补传递依赖。`--workspace` 选全部有效成员，显式 `-p` 只选指定的有效成员，两者互斥。都未给定时选默认列表。被排除的目录不能通过默认列表或 `-p` 重新成为成员。验证 `members = ["A", "B", "C"]`、`exclude = ["C"]`、`default-members = ["A"]` 的虚拟工作区，分别得到默认 A、指定 B、全部 A 和 B。

### arch-workspace-features

**工作区特性求值** `[DONE]`

[`WorkspaceResolver`](scheduler.md#arch-workspace-scheduler) 按[成员选择](#工作区成员选择)确定请求根。在同一构建闭包内，每个包只有一份 `PackageNode::FeatureInputs`。各包使用自己的 `[features]` 名称空间。`default` 保存默认激活列表，不额外产生同名开关。

1. **收集请求**。按[工作区选项](scheduler.md#arch-workspace-cli)收集选中根的 `--features`，`--all-features` 请求该根的全部声明项。根主动请求默认列表，除非指定 `--no-default-features`。本次图中每条依赖边的 `features` 请求目标包的对应项，`default-features` 指示该边是否请求目标包的默认列表。保留请求来自哪个选项、包和依赖路径。未知命令行特性报 [`INK-W0007`](../diagnostics.md#工程与工作区诊断码表-ink-w)，清单中的无效引用报 [`INK-W0002`](../diagnostics.md#工程与工作区诊断码表-ink-w)。
2. **区分缺省与显式选择**。`DependencyDecl::DefaultFeatures` 保留未填写、`true` 和 `false` 三种输入。对源码包，每条缺省边都请求默认列表。对无源码包，只有收到具名请求（含经该边传递激活的名称）或显式指定 `default-features` 的边才要求重新选择，具名请求所在边缺省时请求默认列表。其余边不追加请求。全部边都未提出选择时，[沿用已选发行包的配置](../../inkmeta/schema.md#arch-inkmeta-feature-variant)。重新选择时使用该节提供的发行清单声明、默认列表和激活关系，按下述步骤求值后交回该节核验。
3. **合并并展开**。同一包取所有正向请求的并集。`--no-default-features` 和 `default-features = false` 分别只撤去本次根请求或本边的默认列表请求，不能撤去其他来源的请求。以包和名称为键，每个新激活项只展开一次。同包引用加入当前包，`dep_pkg/feat` 加入对应依赖，直到没有新增项。依赖边的处理顺序不影响结果。
4. **冻结输入**。对源码包和要求重新选择的无源码包，为全部已声明的特性名写入布尔值，已激活为 `true`，其余为 `false`。未声明的键保持缺失，读取时按 [`ct-preprocess-cond`](../../../semantic/08-comptime-and-metaprog.md#ct-preprocess-cond) 处理。若调用方用 `BuildPlanOptions::RequiredDisabledFeatures` 要求选中根的某项保持关闭，仅在合并后核对该约束。若无法满足，报 [`INK-W0002`](../diagnostics.md#工程与工作区诊断码表-ink-w) 并列出要求和激活来源，不改写依赖。互斥取值建议用 `[config]` 表达。
5. **交付**。构建、检查、测试和 IDE 处理源码时，将本包的冻结表交给 `PreprocessorStandardOptions::Features`。按名称排序后的完整布尔表进入[包指纹](scheduler.md#构建指纹与代际缓存布局)，[预处理摘要](../../frontend/preprocessor.md#arch-frontend-preprocessor)取实际注入值。源码包按此配置构建或[复验](../../inkmeta/schema.md#arch-inkmeta-reuse)。独立 [`inkc --feature`](../driver/inkc.md#arch-driver-inkc) 沿用显式注入。

**回归检查**。源码包 A 声明 `trace = []`、`log = ["trace"]`、`default = ["log"]`。B 和 C 都依赖 A，B 关闭该边的默认列表，C 未填写任何特性选项。只构建 B 时 A 的两项均为假，同时构建 B、C 时 A 的两项均为真，交换两条边的顺序结果不变。再让 B 的特性显式激活 `A/log`，单独构建 B 时即使不请求 A 的默认列表也会激活 `trace`。

将 A 换成无源码包，恢复 B 仅指定 `default-features = false`、C 未填写。单独构建 C 沿用已选变体，同时构建 B、C 要求两项均为假。C 改为显式 `default-features = true` 或只请求 `trace` 时，两项均为真。交换 B 和 C 的配置应得到对称结果。

另取源码含 `#if (feature.trace)` 的独立工作区根包，依次测试声明但关闭、声明并启用、清单未声明，核对裁剪结果、缺键诊断和缓存失效。

### arch-workspace-test-roots

**集成测试发现** `[DONE]`

`[package]` 中的 `integration-tests` 决定当前源码包的文件归属。`WorkspaceResolver` 通过 `ManifestLoader::discoverPackageSources` 确定普通源码。只有 `BuildPlanOptions::DiscoverIntegrationTests` 为真时，才对本次选中的被测包调用 `discoverIntegrationSources`。目录路径从清单所在的 `RootDir` 解析，与[语言包根](../driver/inkc.md#arch-driver-package-roots)分别定位。

| 清单输入 | 普通源码 | 请求集成测试发现时 |
| --- | --- | --- |
| 省略 | 保留完整源码树 | 自动查找 `tests/`。无候选文件时返回空集。实际候选与本包普通源码为同一路径时报 [`INK-W0008`](../diagnostics.md#工程与工作区诊断码表-ink-w)，列出两根和冲突文件 |
| 显式目录路径 | 每次发现都从普通源码中排除指定子树 | 只从该目录收集，交给独立的下游测试包 |
| `false` | 保留完整源码树 | 不自动发现，返回空集 |

按规范化后的目录段判断子树，避免把 `tests_extra` 当成 `tests` 的子目录。排除指定子树不能掩盖其他路径指向同一文件的情况。普通集与测试集按[确定性源码发现](#确定性源码发现packagesourcediscovery)生成，再一起执行[物理身份核验](#arch-workspace-source-identity)。`WorkspaceResolver` 将普通文件写入 `PackageNode::SourceFiles`，将测试根与文件写入 `IntegrationRootDir` 和 `IntegrationSourceFiles`。未请求或已关闭发现时测试根为空、列表为空。各工具直接消费同一份工程图，分别按各自包根解析模块与资源。

**回归检查**。包 `pkg` 的清单目录含 `tests/api.ink`。分别用默认源码根和 `src-root = "lib"`，两种布局应发现相同的集成测试。改为 `src-root = "."` 时，省略选项的普通构建仍有 `pkg.tests.api`，请求集成测试才报重叠。显式写 `integration-tests = "tests"` 后普通构建和仅单元测试都不含该模块，集成测试可独立编译。改用 `"qa"` 后只排除 `qa/`，改用 `false` 后恢复普通模块且无自动集成测试。另用硬链接把显式测试子树内的文件引到普通源码路径，在同一次发现中验证物理冲突。

## 确定性源码发现（`PackageSourceDiscovery`）

依据 [`basic-module-path`](../../../semantic/01-basic-concepts.md#basic-module-path) 与 [`basic-init-order`](../../../semantic/01-basic-concepts.md#basic-init-order)，源文件枚举结果严禁依赖宿主文件系统遍历顺序：

1. 在[文件归属](#arch-workspace-test-roots)指定的各根内按对应范围递归扫描 `.ink` 文件，拒绝穿越包根的符号链接环（报 [`INK-W0008`](../diagnostics.md#工程与工作区诊断码表-ink-w)）。
2. 将每个相对路径按 UTF-8 字节序排序，在[图级核验](#arch-workspace-source-identity)后把各包完整路径列表交给 [`PackageBuildOptions::SourceFilePaths`](../../codegen/driver.md#arch-codegen-driver)，包内路径检查由 [Sema Phase 0](../../sema/driver.md#各阶段输入与输出)执行。

### arch-workspace-source-identity

**跨包物理身份核验**

`WorkspaceResolver` 在拆分并行任务、复用缓存或交付 IDE 工程图前，将所选闭包内各源码包和本次发现的独立测试包的文件按包名和包内相对路径排序。按 [`registerSourceModule` 的物理键](../../sema/session.md#arch-sema-session)建图级索引，以打开文件的卷及文件标识（或设备与 inode）归并硬链接、符号链接和重叠根，保留各自的规范模块路径。跨包冲突沿用 [`INK-S0104`](../../sema/diagnostics.md#模块导入与查询环-ink-s0100)，关联两个来源。输入被替换时重新发现并核验，不能让旧键证明新文件的身份。

核验只覆盖能取得实际源码文件的节点。无源码包只参与[元数据依赖复验](../../inkmeta/schema.md#arch-inkmeta-reuse)，文件名和内容摘要不能还原物理身份。用 P 的 `src/sub/mod.ink` 同时作为 Q 的根模块、目录链接及硬链接验证冲突。复制成独立文件后即使内容相同也不触发别名诊断。

---

### arch-workspace-lockfile

**`ink.lock` 确定性锁文件与包源解析** `[DONE]`

`ink.lock` 固定整棵工作区依赖闭包的精确版本、来源地址、源码/发行包内容 `SHA-256` 校验值与依赖边：

- **默认模式**：若 `ink.toml` 未变动且 `ink.lock` 完整有效，直接复用锁文件；有新增/变更依赖时解析最新满足约束的版本并原子覆写 `ink.lock`。
- **`--locked` / `--frozen` 模式**：禁止修改 `ink.lock`（`--frozen` 同时等价开启 `--offline`）；若锁文件缺失、版本约束不满足或内容哈希不匹配，立即报 [`INK-W0003`](../diagnostics.md#工程与工作区诊断码表-ink-w)。
- **离线与 Vendor 模式**：`--offline` 禁止任何网络访问，仅使用本地缓存或 `ink pkg vendor` 产出的本地依赖目录；缺失依赖报 [`INK-W0005`](../diagnostics.md#工程与工作区诊断码表-ink-w)。

## 核心类与核心接口

```cpp
namespace ink::workspace
{
    enum class PackageOriginKind : std::uint8_t
    {
        LocalPath,
        GitRepository,
        RegistryPackage,
        PrebuiltMetadata,
    };

    struct DependencyDecl
    {
            std::string Name;
            std::string VersionReq;
            PackageOriginKind Origin = PackageOriginKind::RegistryPackage;
            std::optional<std::string> LocalPath;
            std::optional<std::string> GitUrl;
            std::optional<std::string> GitRev;
            std::optional<std::string> PrebuiltInkMetaPath;
            std::optional<std::string> ExplicitResourceRoot;
            std::vector<std::string> Features;
            std::optional<bool> DefaultFeatures;
    };

    struct ProfileSpec
    {
            std::string Name;
            frontend::preprocessor::BuildMode BuildModeValue = frontend::preprocessor::BuildMode::Debug;
            codegen::CodeGenOptLevel OptLevel = codegen::CodeGenOptLevel::None;
            codegen::DebugInfoLevel DebugInfo = codegen::DebugInfoLevel::Full;
            codegen::RelocModelKind RelocModel = codegen::RelocModelKind::Default;
            codegen::CodeModelKind CodeModel = codegen::CodeModelKind::Small;
            bool StripSymbols = false;
    };

    struct DisabledIntegrationTests
    {
    };

    struct PackageManifestSpec
    {
            std::string Name;
            core::Version Version = core::Version(0, 1, 0);
            std::optional<core::Version> RequiredInkVersion;
            driver::CrateType Kind = driver::CrateType::Library;
            std::string RootDir;
            std::string SourceRootRelPath = "src";
            std::variant<std::monostate, std::string, DisabledIntegrationTests> IntegrationTests;
            bool NoCore = false;
            bool AllowComptimeAbsIo = false;
            bool AllowComptimeOutsideIo = false;
            driver::ConfigLimitOverrides LimitOverrides;
            std::unordered_map<std::string, std::vector<std::string>> Features;
            std::unordered_map<std::string, frontend::preprocessor::PreprocessorConfigValue> ConfigDefaults;
            std::vector<DependencyDecl> Dependencies;
            std::vector<DependencyDecl> DevDependencies;
            std::vector<std::string> NativeSearchDirs;
            std::vector<std::string> NativeLibraries;
            std::vector<std::string> NativeLinkArgs;
    };

    struct WorkspaceManifestSpec
    {
            std::string WorkspaceRootDir;
            std::optional<PackageManifestSpec> RootPackage;
            std::vector<std::string> MemberRelativeDirs;
            std::vector<std::string> DefaultMemberRelativeDirs;
            std::unordered_map<std::string, ProfileSpec> Profiles;
    };

    struct LockedPackageEntry
    {
            std::string Name;
            core::Version Version = core::Version(0, 1, 0);
            PackageOriginKind Origin = PackageOriginKind::LocalPath;
            std::string SourceLocator;
            std::array<std::uint8_t, 32> ContentSha256{};
            std::vector<std::string> DirectDependencyNames;
    };

    struct LockfileDocument
    {
            std::uint32_t FormatVersion = 1;
            std::vector<LockedPackageEntry> Packages; // 按 (Name, Version) 字典序排列
    };

    class ManifestLoader final
    {
        public:
            static std::expected<std::string, core::Diagnostic> discoverWorkspaceRoot(std::string_view StartDir);
            static std::expected<WorkspaceManifestSpec, core::Diagnostic> loadWorkspaceManifest(std::string_view ManifestPath);
            static std::expected<PackageManifestSpec, core::Diagnostic> loadPackageManifest(std::string_view ManifestPath);
            static std::expected<std::vector<std::string>, core::Diagnostic> discoverPackageSources(const PackageManifestSpec& Package);
            static std::expected<std::vector<std::string>, core::Diagnostic> discoverIntegrationSources(const PackageManifestSpec& Package);
    };

    class LockfileManager final
    {
        public:
            static std::expected<LockfileDocument, core::Diagnostic> readFile(std::string_view LockfilePath);
            static std::expected<void, core::Diagnostic> writeAtomic(std::string_view LockfilePath, const LockfileDocument& Document);
    };
} // namespace ink::workspace
```
