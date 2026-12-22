# `inkc` 单包编译器驱动与目标解析

- **源码路径**：`src/include/ink/toolchain/driver/`（`target_spec.h`、`sysroot_locator.h`、`compiler_driver.h`、`ui_verifier.h`）、`src/lib/toolchain/driver/`、`src/tools/inkc/`

---

### arch-driver-target-sysroot

**目标三元组规范化（`TargetSpecResolver`）与 Sysroot 定位（`SysrootLocator`）** `[DONE]`

本节是所有工具链成员解析 `--target`、`--target-cpu`、`--target-feature`、`--abi-env`、`--abi-flag` 与 `--sysroot` 的**唯一事实来源（SSOT）**。

1. **目标解析顺序**：
   - 未指定 `--target` 时使用宿主 [`target::TargetContext::native()`](../../sema/session.md#arch-sema-target)；指定时通过无后端的目标解析库使用 LLVM `Triple` 解析架构、OS 与 ABI 环境段，并构造具备完整 `backend()`、`abiEnvironment()`、`abiFlags()` 的 `TargetContext`。
   - 显式 `--abi-env` 或 `--abi-flag` 与三元组内嵌环境冲突，或请求不受支持的架构/OS 组合时，直接报告 [`INK-D0004`](../diagnostics.md#驱动与链接诊断码表-ink-d)（不静默覆盖）。
   - 按目标三元组选择 CPU 默认值，显式 `--target-cpu` 覆盖默认 CPU。用同一目标描述表取得 CPU 默认特性和依赖关系。按命令行出现顺序展开全部 `--target-feature` 的逗号列表，规范化别名，同名特性最后一次显式 `+feat` 或 `-feat` 生效。先确定显式结果，再求依赖闭包。显式关闭某项时，同时撤销依赖它且仅由默认值启用的特性。不得以隐式依赖覆盖显式禁用，无法满足的组合、未知名称或不支持的 CPU 报 [`INK-D0004`](../diagnostics.md#驱动与链接诊断码表-ink-d)。
   - [`TargetContext`](../../sema/session.md#arch-sema-target) 是唯一解析结果载体。目标机参数按规范名称排序，完整表达相对 CPU 默认集的启用与禁用。预处理使用最终启用集，包含默认启用及推导出的依赖。例如默认启用 `aes` 时，`+avx2,-avx2,-aes` 不得使两个裸名进入启用集。包、调试输出、启动桩和复用键共用该目标，不能分别解析请求。
2. **Sysroot 解析顺序**：
   - `RootDir` 依次选择显式 `--sysroot <DIR>`、环境变量 `INK_SYSROOT`、相对可执行文件安装前缀的 `<prefix>/lib/ink/sysroot`。三者均指目标目录的上一级。规范化后仅在构造 `TargetDir = RootDir / CanonicalTriple` 时追加一次三元组。
   - 在 `TargetDir` 下查找 `meta/std.*.inkmeta` 与 `lib/libink_runtime.a` 或 `lib/ink_runtime.lib`。各自举模式所需预编译包严格按 [Sema 启动模式表](../../sema/driver.md#arch-sema-bootstrap-timing)选取。独立链接已有完整 `--meta` 闭包时传 `Mode = std::nullopt`，不再要求自举包。链接可执行文件或动态库且未显式提供运行时库时才置 `RequireRuntimeLib`。缺少必需文件报 [`INK-D0005`](../diagnostics.md#驱动与链接诊断码表-ink-d)。

```cpp
namespace ink::driver
{
    struct TargetSpecRequest
    {
            std::optional<std::string> Triple;
            std::optional<std::string> Cpu;
            std::vector<std::string> Features;
            std::optional<std::string> AbiEnvironment;
            std::vector<std::string> AbiFlags;
    };

    struct ResolvedTargetSpec
    {
            target::TargetContext Target = target::TargetContext::native();
            std::string CanonicalTriple;
    };

    struct ResolvedSysroot
    {
            std::string RootDir;
            std::string TargetDir;
            std::optional<std::string> BuiltinInkMetaPath;
            std::optional<std::string> CoreInkMetaPath;
            std::optional<std::string> RuntimeStaticLibPath;
            std::vector<std::pair<std::string, std::string>> StdPackages; // (PackageName, InkMetaPath)
    };

    class TargetSpecResolver final
    {
        public:
            static std::expected<ResolvedTargetSpec, core::Diagnostic> resolve(const TargetSpecRequest& Request);
    };

    class SysrootLocator final
    {
        public:
            static std::expected<ResolvedSysroot, core::Diagnostic> locate(std::string_view ExplicitSysroot, const ResolvedTargetSpec& Target, std::optional<sema::BootstrapMode> Mode, bool RequireRuntimeLib);
    };
} // namespace ink::driver
```

---

### arch-driver-package-roots

**包根与物理来源**

[模块路径](../../../semantic/01-basic-concepts.md#basic-module-path)以 `PackageBuildOptions.PackageRootDir` 为语言包根，也是本包[文件沙箱](../../sema/comptime.md#arch-sema-file-reads)的默认根。

- 工程包将 [`PackageManifestSpec`](../workspace/manifest.md#arch-workspace-manifest) 的 `RootDir` 设为清单所在目录。规范化 `RootDir / SourceRootRelPath` 得到包根，源码发现、模块解析和依赖资源根默认映射都使用该值。工程目录本身不因此获得读取授权。工程模式直接使用[工作区确定的源码集合](../workspace/manifest.md#arch-workspace-test-roots)，不在包根下二次发现文件。
- 显式 `--package-root` 时按普通文件映射，须同时指定包名。多文件输入必须走此路径。
- 仅有一个输入且未指定包根时，包根取文件所在目录。未指定包名时用去扩展名的 NFC 文件名，非法或保留名（如 `mod.ink`、普通包的 `std.ink`）须显式指定合法 `--package-name`。在本次输入视图中把 `SessionOptions.SingleFileRootSource` 指向真实文件，仅以 `mod.ink` 映射它。例如 `p.ink` 对应根模块 `p`。不得额外发现同目录文件、替换磁盘文件或为同一物理文件登记第二个模块。诊断、文件访问与依赖跟踪保留物理路径，复验区分虚拟映射和普通模式。

### arch-driver-inkc

**`inkc` 命令行参数、多阶段发射与 `CompilerDriver`** `[PARTIAL]`

> 公共选项（`-h`/`--help`、`-V`/`--version`、`-v`/`--verbose`、`@<FILE>`、`--error-format`、`--color`）与退出码见 [公共 CLI 契约](../diagnostics.md#arch-toolchain-cli-common)。

## 命令行语法与参数表

```text
inkc [OPTIONS] <INPUT_FILES...>
```

单文件与工程输入统一按[包根与物理来源](#arch-driver-package-roots)组装。

| 分类 | 参数 | 映射与行为说明 |
| --- | --- | --- |
| **包身份与产物种类** | `--package-name <NAME>` | 映射至 [`PackageBuildOptions::PackageName`](../../codegen/driver.md#arch-codegen-driver) |
| | `--package-version <SEMVER>` | 映射至 `PackageBuildOptions::PackageSemVer`（默认 `0.1.0`） |
| | `--package-root <DIR>` | 映射至 `PackageBuildOptions::PackageRootDir`，见[包根映射](#arch-driver-package-roots) |
| | `--crate-type <obj\|lib\|staticlib\|dylib\|bin>` | 默认 `lib`，默认产物与显式请求的关系见[阶段计划](#arch-driver-emit-plan) |
| **依赖与自举** | `--extern <PKG>=<PATH.inkmeta>` / `--extern-transitive <PKG>=<PATH.inkmeta>` | 分别登记直接依赖和仅传递依赖。均可重复，写入 `PackageBuildOptions::Dependencies`，按[依赖边](../../inkmeta/schema.md#arch-inkmeta-dependency-edges)合并。`-L` 只提供查找位置 |
| | `--resource-root <PKG>=<DIR>` | 映射至 `PackageResourceRootMap`（跨包模板 `readFile` 基准，见 [`arch-inkmeta-reuse`](../../inkmeta/schema.md#arch-inkmeta-reuse)） |
| | `-L <KIND=>DIR` | 附加搜索路径（`KIND` 为 `meta`、`native` 或省略表示 `all`） |
| | `-l <KIND=>NAME` | 透传原生链接库（`KIND` 为 `static`、`dylib`、`framework` 或省略） |
| | `--sysroot <DIR>` | 覆盖默认 Sysroot 路径，见 [`arch-driver-target-sysroot`](#arch-driver-target-sysroot) |
| | `--no-core` | 设置 `BootstrapMode::NoCore`（仅挂载 `std.builtin`） |
| | `--bootstrap-mode <builtin\|core\|std-concurrency>` | 自举构建标准库专用（与 `--no-core` 互斥，映射 [`BootstrapMode`](../../sema/session.md#arch-sema-session)） |
| **目标与代码生成** | `--target <TRIPLE>`、`--target-cpu <CPU>`、`--target-feature <SPEC>`、`--abi-env <ENV>`、`--abi-flag <FLAG>` | 交由 [`TargetSpecResolver`](#arch-driver-target-sysroot) 统一解析 |
| | `-O <0\|1\|2\|3>` | 映射至 [`CodeGenOptLevel`](../../codegen/driver.md#arch-codegen-driver)（`None`/`Less`/`Default`/`Aggressive`） |
| | `--reloc-model <default\|static\|pic\|dynamic-no-pic>` | 映射至 `RelocModelKind` |
| | `--code-model <tiny\|small\|kernel\|medium\|large>` | 映射至 `CodeModelKind` |
| | `-g` / `--debug-info <none\|line-tables\|full>` | 映射到 `PackageOptions.DebugInfo`，`-g` 取 `Full`，控制 [`DebugInfoEmitter`](../ecosystem/debug.md#arch-ecosystem-debug) 调试信息发射等级 |
| **Layer 1 预处理** | `--build-mode <debug\|release>` | 注入 `build.mode`（[`BuildMode`](../../frontend/preprocessor.md#arch-frontend-preprocessor)，默认 `debug`） |
| | `--ink-version <MAJOR.MINOR.PATCH>` | 显式注入 `ink.version`（缺省读取 `ConfigManager` 的 `InkVersion`） |
| | `--feature <NAME[=true\|false]>` | 注入 `feature.<name>` 布尔开关（省略值等价 `true`，可重复） |
| | `--config <PATH=TYPE:VAL>` | 注入 `config.<path>`（支持显式 `bool:`/`int:`/`str:` 前缀或字面量推断；解析失败报 [`INK-D0008`](../diagnostics.md#驱动与链接诊断码表-ink-d)） |
| **编译期沙箱与上限** | `--allow-comptime-abs-io`、`--allow-comptime-outside-io` | 映射至 [`SemaSessionOptions`](../../sema/session.md#arch-sema-session) 对应布尔开关（默认均为 `false`） |
| | `--comptime-max-steps <N>`、`--comptime-max-call-depth <N>`、`--comptime-max-heap-bytes <N>`、`--comptime-max-heap-slots <N>`、`--template-max-depth <N>`、`--preproc-max-depth <N>`、`--parser-max-depth <N>` | 写入 `ConfigLimitOverrides`，按[请求级配置](../../sema/session.md#arch-sema-config)冻结后交付 |
| **输出与阶段控制** | `-o <PATH>` / `--out-dir <DIR>` | 主输出路径或目录（二者同时给出时 `-o` 覆盖主产物路径） |
| | `--output-inkmeta <PATH>` | 显式 `.inkmeta` 落盘路径（默认 `<out-dir>/<pkg>.inkmeta`） |
| | `--emit <KIND[,KIND...]>` | 可多选：`tokens`、`preproc`、`ast`、`expanded-ast`、`hir`、`llvm-ir`、`llvm-bc`、`asm`、`obj`、`inkmeta`、`dep-info`、`link` |
| | `--no-incremental` | 置 `PackageOptions.EnableIncremental = false`，强制从源码执行请求所需阶段 |
| **Lint 与诊断校验** | `-A <LINT>` / `-W <LINT>` / `-D <LINT>` | 依次追加至 `PackageOptions.SessionOptions.LintOverrides`，见[全局告警策略](../../sema/diagnostics.md#arch-sema-lint-policy) |
| | `--verify-diagnostics` | 执行 [`UiDiagnosticVerifier` 诊断验证协议](../quality/testing.md#arch-quality-verify) |
| **链接与性能** | `--linker <lld\|system\|PATH>`、`--link-arg <ARG>` | 仅在 `--crate-type=bin\|dylib` 或 `--emit=link` 时透传给 [`ProgramLinker`](linker.md#arch-driver-linker) |
| | `--time-passes` | 统计各阶段（词法/预处理/语法/Sema Phase 0–5/CodeGen/InkMeta/Link）微秒耗时，遵守[输出通道](../diagnostics.md#arch-toolchain-cli-common) |

> [!NOTE]
`--crate-type=dylib` 的[交付范围](linker.md#arch-driver-linker)与[外部接口](../../../semantic/09-layout-and-ffi.md#ffi-library-boundary)分别由链接驱动和语言规范定义。

> **可执行入口 `[OPEN]`**　`--crate-type=bin` 依赖 [`basic-program-entry`](../../../semantic/01-basic-concepts.md#basic-program-entry)。在入口规则定稿前，`CompilerDriver` 通过 `EntryPointHook` 留白并在缺失入口时返回 [`INK-D0011`](../diagnostics.md#驱动与链接诊断码表-ink-d)。

### arch-driver-emit-plan

**按产物选择阶段**

未指定 `--emit` 时按 `CrateType` 取得默认集合，`obj` 交付目标文件，`lib` 交付配套目标和清单，`staticlib`、`dylib`、`bin` 发布后链接或归档。显式 `--emit` 时合并所有请求，只交付所选产物。每个阶段取前序阶段的结果，最深阶段决定执行入口，沿途保留每个被请求的输出。仅 [UI 校验](../quality/testing.md#arch-quality-verify)使用其专用规则。

| 产物 | 最早可提取时点与操作 |
| --- | --- |
| `tokens`、`preproc`、`ast` | 分别在分词后、预处理后、解析后按源文件提取。只需这三类时由 `runFrontendEmitOnly` 执行至所需层，AST 使用 [`ASTDumper`](../../../../src/include/ink/frontend/ast/ast_dumper.h) |
| `expanded-ast`、`hir`、`dep-info` | [Sema 封口](../../sema/driver.md#arch-sema-driver)后提取，最深至此时走 `runSemaEmitOnly`。单独请求 `dep-info` 同样执行至此，按所有源码、依赖清单和本轮[外部文件依赖](../../inkmeta/schema.md#arch-inkmeta-container)生成 Makefile 兼容的 `.d` 文件，无需生成 LLVM 模块 |
| `llvm-ir`、`llvm-bc`、`asm` | `runPackageCompile` 填写 [`BackendOutputs`](../../codegen/driver.md#arch-codegen-outputs)，单独请求这些产物不发布包 |
| `obj`、`inkmeta`、`link` | `runPackageCompile` 置 `PublishPackage`，按[发布协议](../../inkmeta/schema.md#arch-inkmeta-publication)形成配套目标与清单。只有 `link` 需要继续调用 [`ProgramLinker`](linker.md#arch-driver-linker)，产物种类取可链接的 `CrateType`，无法确定种类报 [`INK-D0001`](../diagnostics.md#驱动与链接诊断码表-ink-d) |

`runSemaEmitOnly` 和其他只运行到语义阶段的调用方遇到 [`SemaCompileOutput::TargetFailure`](../../sema/driver.md#arch-sema-target-failure) 时，使用 [Core 注册的 `INK-G0001`](../../codegen/driver.md#arch-codegen-diagnostics) 交付目标信息、位置和原因，无需创建后端。

短路径与完整路径复用同一 [`PackageOutputSink`](../../codegen/driver.md#arch-codegen-outputs) 实现。按输入顺序在本次尝试的临时缓冲区收集前端、展开、HIR 和依赖输出。例如 `--emit=hir,obj` 即便已有目标文件也要取得 HIR。仅在当前尝试成功后交付暂存的中间结果，失败或重试不得向 stdout 泄漏前一次尝试的内容。

**路径与交付**

- 主产物取上表最深的已选种类，同一行按表中从右向左取首个已选项。`-o` 指定主产物路径，其他产物按包名和种类在 `--out-dir` 下独立命名。仅有一个文本检查产物且未指定路径或目录时可写 stdout。清单按 `--output-inkmeta` 发布，清单为主产物时 `-o` 直接指定该发布路径，两个显式路径冲突报 `INK-D0001`。拒绝产物之间或交付路径与输入、不可变代际文件之间的路径及物理别名冲突。
- `.d` 的左侧列出其他已选文件产物的交付路径。单独请求 `dep-info` 时以默认目标文件路径为规则目标，不写目标文件。右侧对可表示路径进行 Make 转义。缺失、不可读或无法用路径表示的观察不能写成空路径，也不能要求 Make 先构建不存在的文件。给受影响目标附加唯一的强制重验前置项并为该项写空规则，使下次构建重新执行文件探测。
- `obj` 的用户路径（如 `-o app.o`）与 `OutputCodeArtifactPath` 提供的代际文件命名基准分开处理。新发布与命中均从[固定代](../../codegen/driver.md#arch-codegen-outputs)复制已核验的目标文件到交付目录内的唯一临时文件，关闭后原子替换目标。禁止硬链接回可变输出。失败时保留旧交付文件、清理临时文件并报告 [`INK-D0007`](../diagnostics.md#驱动与链接诊断码表-ink-d)，不得撤销已成功发布的缓存代。
- `DriverExecutionResult` 传回真实复用状态与各项成功交付的文件路径。对 `dep-info`、`tokens,preproc,ast`、`hir,obj`、`llvm-ir,llvm-bc,asm,obj` 分别验证实际输出集，并对首次发射、命中、禁用增量与交付失败核对旧文件内容。

## 核心类与核心接口

```cpp
namespace ink::driver
{
    enum class EmitKind : std::uint16_t
    {
        None = 0,
        Tokens = 1U << 0,
        Preprocessed = 1U << 1,
        Ast = 1U << 2,
        ExpandedAst = 1U << 3,
        Hir = 1U << 4,
        LlvmIr = 1U << 5,
        LlvmBitcode = 1U << 6,
        Assembly = 1U << 7,
        Object = 1U << 8,
        InkMeta = 1U << 9,
        DepInfo = 1U << 10,
        Link = 1U << 11,
    };

    enum class CrateType : std::uint8_t
    {
        Object,
        Library,
        StaticLibrary,
        DynamicLibrary,
        Executable,
    };

    struct ConfigLimitOverrides
    {
            std::optional<std::uint64_t> ComptimeMaxSteps;
            std::optional<std::uint32_t> ComptimeMaxCallDepth;
            std::optional<std::uint64_t> ComptimeMaxHeapBytes;
            std::optional<std::uint64_t> ComptimeMaxHeapSlots;
            std::optional<std::uint32_t> TemplateMaxInstantiationDepth;
            std::optional<std::uint32_t> PreprocessorMaxNestingDepth;
            std::optional<std::uint32_t> ParserMaxRecursionDepth;
    };

    struct DriverCompileRequest
    {
            CrateType OutputKind = CrateType::Library;
            std::uint16_t EmitMask = 0; // 未显式给出时从 OutputKind 派生
            core::DiagnosticOutputStyle ErrorStyle = core::DiagnosticOutputStyle::Human;
            core::ColorPolicy Color = core::ColorPolicy::Auto;
            bool VerifyDiagnostics = false;
            bool TimePasses = false;
            std::string ExplicitSysroot;
            TargetSpecRequest TargetSpec;
            ConfigLimitOverrides LimitOverrides;
            codegen::PackageBuildOptions PackageOptions;
            std::vector<std::string> MetaSearchDirs;
            std::vector<std::string> NativeSearchDirs;
            std::vector<std::string> NativeLibraries;
            std::vector<std::string> ExtraLinkerArgs;
            std::string LinkerChoice = "lld";
            std::string OutputDir;
            std::string PrimaryOutputPath;
    };

    struct PassTimingRecord
    {
            std::string PhaseName;
            std::uint64_t DurationMicros = 0;
    };

    struct DriverExecutionResult
    {
            int ExitCode = 0;
            bool ReusedIncrementalCache = false;
            std::vector<std::string> EmittedArtifacts;
            std::vector<PassTimingRecord> Timings;
    };

    class ResponseFileExpander final
    {
        public:
            static constexpr std::uint32_t MaxNestingDepth = 16;
            static std::expected<std::vector<std::string>, core::Diagnostic> expand(std::span<const std::string_view> RawArgs);
    };

    class CompilerDriver final
    {
        public:
            CompilerDriver(core::SourceManager& Sources, core::DiagnosticEngine& Diagnostics);

            static std::expected<DriverCompileRequest, core::Diagnostic> parseArguments(std::span<const std::string_view> Args);
            DriverExecutionResult compile(const DriverCompileRequest& Request);

        private:
            bool runFrontendEmitOnly(const DriverCompileRequest& Request, const ResolvedTargetSpec& Target, DriverExecutionResult& Result);
            bool runSemaEmitOnly(const DriverCompileRequest& Request, const ResolvedTargetSpec& Target, const ResolvedSysroot& Sysroot, DriverExecutionResult& Result);
            bool runPackageCompile(const DriverCompileRequest& Request, const ResolvedTargetSpec& Target, const ResolvedSysroot& Sysroot, DriverExecutionResult& Result);
            bool emitDepInfoFile(const DriverCompileRequest& Request, std::string_view DepFilePath, std::span<const std::string> Targets, std::span<const std::string> Inputs, bool ForceRecheck) const;

            core::SourceManager& Sources;
            core::DiagnosticEngine& Diagnostics;
    };
} // namespace ink::driver
```
