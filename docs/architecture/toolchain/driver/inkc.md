# `inkc` 单包编译器驱动与目标解析

- **源码路径**：`src/include/ink/toolchain/driver/`（`driver_options.h`、`arguments.h`、`compiler_driver.h`、`ui_verifier.h`）、`src/lib/toolchain/driver/`、`src/tools/inkc/`、`src/tools/ink-std-build/`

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
   - `ResolvedSysroot::StdPackages` 在安装目录从[目标发行清单](../ecosystem/debug.md#arch-ecosystem-sysroot-delivery)取得包名到路径的查找表。在[自举暂存目录](#arch-driver-std-builder)按上述路径查找已发布包，可从空目录起步。两者只按[标准库构建输入](#arch-driver-bootstrap-identity)挂载依赖，缺少尚未参与本次构建的包不报错。[平台 SDK 与 CRT](../ecosystem/debug.md#arch-ecosystem-native-inputs)单独解析。
   - 读取受管理的安装时按[目标文件集的固定与切换](../ecosystem/debug.md#arch-ecosystem-sysroot-delivery)取得 `ResolvedSysroot::Lease`。同一构建请求的工作项、重试与内嵌链接共享该次选择。自举暂存路径仍可直接使用。

```cpp
namespace ink::toolchain::driver
{
    // Stage 1 已落地的无 Sema/HIR 依赖选项与目标/Sysroot 契约（见 driver_options.h）：
    struct TargetSpecInput
    {
            std::string Triple;
            std::string AbiEnvironment;
            std::vector<std::string> AbiFlags;
            std::string Cpu;
            std::vector<std::string> MachineFeatures;
            bool IsAot = true;
    };

    struct ResolvedTargetSpec
    {
            std::string NormalizedTriple;
            target::TargetContext Target = target::TargetContext::native();
            std::string ObjectFileExtension;
            std::string ExecutableExtension;
            std::string StaticLibExtension;
            std::string DynamicLibExtension;
    };

    struct SysrootLocateOptions
    {
            std::optional<std::filesystem::path> ExplicitSysroot;
            std::optional<std::string> EnvInkSysroot;
            std::optional<std::filesystem::path> ExecutablePath;
            std::string NormalizedTriple;
            bool RequireTargetLibDir = false;
    };

    struct ResolvedSysroot
    {
            std::filesystem::path RootDir;
            std::filesystem::path TargetLibDir;
            bool Exists = false;
            // Stage 2+ 受管安装补充：Lease、BuiltinInkMetaPath、CoreInkMetaPath、RuntimeStaticLibPath、StdPackages。
    };

    class TargetSpecResolver final
    {
        public:
            static std::expected<ResolvedTargetSpec, core::Diagnostic> resolve(const TargetSpecInput& Input);
            static std::string hostDefaultTriple();
    };

    class SysrootLocator final
    {
        public:
            static std::expected<ResolvedSysroot, core::Diagnostic> locate(const SysrootLocateOptions& Options);
    };
} // namespace ink::toolchain::driver
```

---

### arch-driver-package-roots

**包根与物理来源** `[DONE]`

[模块路径](../../../semantic/01-basic-concepts.md#basic-module-path)以 `PackageBuildOptions.PackageRootDir` 为语言包根，也是本包[文件沙箱](../../sema/comptime.md#arch-sema-file-reads)的默认根。

- 工程包将 [`PackageManifestSpec`](../workspace/manifest.md#arch-workspace-manifest) 的 `RootDir` 设为清单所在目录。规范化 `RootDir / SourceRootRelPath` 得到包根，源码发现、模块解析和依赖资源根默认映射都使用该值。工程目录本身不因此获得读取授权。工程模式直接使用[工作区确定的源码集合](../workspace/manifest.md#arch-workspace-test-roots)，不在包根下二次发现文件。保留[工作区](../workspace/scheduler.md#arch-workspace-test-graphs)传入的 `PackageOptions.SessionOptions.IsUnitTestBuild`。独立 `inkc` 使用普通版本。
- 显式 `--package-root` 时按普通文件映射，须同时确定包名，可由[专用自举模式](#arch-driver-bootstrap-identity)提供。多文件输入必须走此路径。
- 仅有一个输入且未指定包根时，包根取文件所在目录。显式参数和自举模式都未提供包名时用去扩展名的 NFC 文件名，非法或保留名（如 `mod.ink`、普通包的 `std.ink`）须显式指定合法 `--package-name`。在本次输入视图中把 `SessionOptions.SingleFileRootSource` 指向真实文件，仅以 `mod.ink` 映射它。例如 `p.ink` 对应根模块 `p`。不得额外发现同目录文件、替换磁盘文件或为同一物理文件登记第二个模块。诊断、文件访问与依赖跟踪保留物理路径，复验区分虚拟映射和普通模式。

### arch-driver-bootstrap-inputs

**标准库自举输入与跨会话验收** `[DONE]`

下表按[标准库身份](#arch-driver-bootstrap-identity)确定包名。先按[自举时序](../../sema/driver.md#arch-sema-bootstrap-timing)在独立语义会话中传入模块，再用正式驱动逐包构建，比较包名、模块树和直接依赖。

用例要求 [`src/std/builtin.ink`](../../../../src/std/builtin.ink) 和核心包源码先补齐[语言项](../../sema/session.md#arch-sema-core-items)。将核心包测试源码分为 `core/mod.ink` 和 `core/util.ink` 两个文件，另备消费端 `app.ink`。从空的 `<R>` 开始，按[目标解析](#arch-driver-target-sysroot)取得 `<T>` 的 `TargetDir`，记为 `<D>`。建好输出目录，每行用新进程执行 `inkc --target <T> --sysroot <R> --crate-type lib`，先追加输出参数，再追加构建输入。各项含义见[参数表](#arch-driver-inkc)。

| 构建输入 | 预期源码模块 | 输出参数 |
| --- | --- | --- |
| `--bootstrap-mode builtin src/std/builtin.ink` | `std.builtin` | `--out-dir <D>/meta --output-inkmeta <D>/meta/std.builtin.inkmeta` |
| `--bootstrap-mode core --package-name std.core --package-root core core/mod.ink core/util.ink` | `std.core`、`std.core.util` | `--out-dir <D>/meta --output-inkmeta <D>/meta/std.core.inkmeta` |
| `--package-name app app.ink` | `app` | `--out-dir out/app` |

- 按行核对[包清单与模块头](../../inkmeta/schema.md#arch-inkmeta-container)的包名、模式和规范模块路径。对照[自举时序](../../sema/driver.md#arch-sema-bootstrap-timing)核验依赖闭包及上游实际发布的构建代。再给消费端显式指定 `--extern std.builtin=<D>/meta/std.builtin.inkmeta`，按[包依赖边](../../inkmeta/schema.md#arch-inkmeta-dependency-edges)检查 `std.builtin` 只出现一次且为直接依赖。 将显式输入换成同名不同构建代的清单，应在挂载时拒绝。给 `builtin` 模式显式指定 `--package-name std.core`，应在参数检查时拒绝。
- 消费端分别用 `Range[i32]` 和 `std.core.Range[i32]` 指同一类型。比较内存会话和新进程的 [`basic-prelude-builtin`](../../../semantic/01-basic-concepts.md#basic-prelude-builtin) 名称绑定、[声明键与实例身份](../../inkmeta/schema.md#arch-inkmeta-identity)。另将消费端换成该条款中的切片用例，不传 `--extern`，在核心包已安装和未安装时分别加 `--no-core`，核对切片方法与遍历的结果。
- 在独立副本中移走基础模块清单，`--no-core` 应在 [Sysroot 定位](#arch-driver-target-sysroot)时报 `INK-D0005`。恢复后换入另一包的完整有效发布物，保持[依赖输入](../../codegen/driver.md#arch-codegen-dependency-fallback)的预期包名不变且不提供源码回退，检查[注册阶段](../../inkmeta/schema.md#arch-inkmeta-reuse)的 `INK-M0003`。

#### arch-driver-bootstrap-identity

**标准库规范包名、模块前缀与依赖输入** `[DONE]`

工具链保留 `std` 和 `std.*`。每个标准库包的规范全名直接作为根模块前缀。`std` 只作共享命名空间，不能作为多个包共用的注册键。单文件根和目录根仍按[物理来源](#arch-driver-package-roots)映射。内存检查、包注册、元数据、类型键、符号修饰、反射与 IDE 均使用这组身份。普通包继续遵守[包名限制](../workspace/manifest.md#清单节与字段定义)。包内路径仍按 [`basic-module-path`](../../../semantic/01-basic-concepts.md#basic-module-path) 解析。

`builtin` 和 `core` 模式分别确定 `std.builtin` 和 `std.core`。可省略 `--package-name`，显式值不符在读取源码前报 [`INK-D0001`](../diagnostics.md#驱动与链接诊断码表-ink-d)。其他[上层包](../../../std/README.md#上层标准库)由[发行构建器](#arch-driver-std-builder)按构建输入清单设置 `DriverCompileRequest::StdPackageName`，均使用普通语义模式 `BootstrapMode::Normal`。驱动核对显式名称和保留身份一致后，将确定的包名写入 [`PackageBuildOptions::PackageName`](../../codegen/driver.md#arch-codegen-driver)。拒绝仅凭 `--package-name` 占用保留名的普通请求。

发行构建器用这份已核验的身份将 `std.atomic`（原子内建原语与内存序）、`std.concurrency`（互斥锁与守卫语言项）、`std.collections`（[缓冲区内部取出操作](../../../semantic/03-memory-and-ownership.md#mem-buffer-take)）、`std.task` 与 `std.iter` 的私有权限交给语义层，沿用普通模式。不得由模块路径拼写、导入别名或额外的公开自举选项授予该身份。

在装配会话前，驱动把[自举时序表](../../sema/driver.md#arch-sema-bootstrap-timing)中当前模式须预先加载的包作为直接构建输入。消费包直接依赖的上层包按[工程声明](../workspace/manifest.md#arch-workspace-std-dependencies)、独立 `inkc` 的 `--extern` 或[发行构建输入清单](#arch-driver-std-builder)选取。发行构建器据此补齐闭包并标明仅传递依赖。对每个消费包分别按[依赖边](../../inkmeta/schema.md#arch-inkmeta-dependency-edges)合并同代的显式和自动输入。同名不同代按[注册失败](../../inkmeta/schema.md#arch-inkmeta-reuse)处理。模块可见性仍由[导入与 Prelude](../../../semantic/01-basic-concepts.md#basic-prelude-builtin)决定。

#### arch-driver-std-builder

**标准库发行构建入口**

[`ink-std-build`](../README.md#目录库模块与可执行文件映射) 是在宿主上运行的内部构建工具。它读取随标准库源码维护的构建输入清单，每项给出规范包名、[包根映射方式](#arch-driver-package-roots)（单文件根或显式目录根）、源码文件列表和直接依赖。按[标准库索引](../../../std/README.md)核对发行范围。构建输入不含待生成的包代或产物摘要。

完整自举从独立的空[目标暂存目录](#arch-driver-target-sysroot)开始。也可从已有基础两包的暂存目录接续构建，按[同包增量与代码产物复验](../../inkmeta/schema.md#arch-inkmeta-reuse)决定复用或重建。

两条路径都按依赖拓扑序为每包新建 `DriverCompileRequest`，按[保留身份与依赖输入](#arch-driver-bootstrap-identity)选择模式并传入已发布的依赖闭包。以 `CrateType::Library` 调用 [`CompilerDriver::compile`](#核心类与核心接口)，将本包清单和配套文件置于暂存目录的 `meta/`。后续请求只使用本轮复验通过或成功发布的包。打包方根据实际选定的包代及目标库生成[目标发行清单](../ecosystem/debug.md#arch-ecosystem-sysroot-delivery)。

用[独立驱动自举样例](#arch-driver-bootstrap-inputs)对照基础两包的模块树和依赖边。按[上层包验收](../ecosystem/debug.md#arch-ecosystem-std-delivery)核对专用模式与私有操作。使一个上游包构建失败，检查未用旧代继续构建其下游，未生成本轮完整发行清单。

### arch-driver-inkc

**`inkc` 命令行参数、多阶段发射与 `CompilerDriver`** `[DONE]`

> 公共选项（`-h`/`--help`、`-V`/`--version`、`-v`/`--verbose`、`@<FILE>`、`--error-format`、`--color`）与退出码见 [公共 CLI 契约](../diagnostics.md#arch-toolchain-cli-common)。

## 命令行语法与参数表

```text
inkc [OPTIONS] <INPUT_FILES...>
```

单文件与工程输入统一按[包根与物理来源](#arch-driver-package-roots)组装。 工程请求按[原生输入](../workspace/scheduler.md#arch-workspace-native-inputs)填充 `PackageOptions.NativeProviders`，调用方可直接传同一组配置。只传 `-l` 不改变[导入方式](../../codegen/emit.md#arch-codegen-coff-dll)。

| 分类 | 参数 | 映射与行为说明 |
| --- | --- | --- |
| **包身份与产物种类** | `--package-name <NAME>` | 先核对[保留身份](#arch-driver-bootstrap-identity)，映射至 [`PackageBuildOptions::PackageName`](../../codegen/driver.md#arch-codegen-driver) |
| | `--package-version <SEMVER>` | 映射至 `PackageBuildOptions::PackageSemVer`（默认 `0.1.0`） |
| | `--package-root <DIR>` | 映射至 `PackageBuildOptions::PackageRootDir`，见[包根映射](#arch-driver-package-roots) |
| | `--crate-type <obj\|lib\|staticlib\|dylib\|bin>` | 默认 `lib`，默认产物与显式请求的关系见[阶段计划](#arch-driver-emit-plan) |
| **依赖与自举** | `--extern <PKG>=<PATH.inkmeta>` / `--extern-transitive <PKG>=<PATH.inkmeta>` | 分别登记直接依赖和仅传递依赖。均可重复，写入 `PackageBuildOptions::Dependencies`，按[依赖边](../../inkmeta/schema.md#arch-inkmeta-dependency-edges)合并。`-L` 只提供查找位置 |
| | `--resource-root <PKG>=<DIR>` | 映射至 `PackageResourceRootMap`（跨包模板 `readFile` 基准，见 [`arch-inkmeta-reuse`](../../inkmeta/schema.md#arch-inkmeta-reuse)） |
| | `-L <KIND=>DIR` | 附加搜索路径（`KIND` 为 `meta`、`native` 或省略表示 `all`） |
| | `-l <KIND=>NAME` | 透传原生链接库（`KIND` 为 `static`、`dylib`、`framework` 或省略） |
| | `--sysroot <DIR>` | 覆盖默认 Sysroot 路径，见 [`arch-driver-target-sysroot`](#arch-driver-target-sysroot) |
| | `--native-toolchain <PATH>` | 选取[目标原生工具链配置](../ecosystem/debug.md#arch-ecosystem-native-inputs)，由需要的平台步骤消费。编译与链接共用一次解析结果 |
| | `--no-core` | 设置 `BootstrapMode::NoCore`，自动依赖见[自举时序](../../sema/driver.md#arch-sema-bootstrap-timing) |
| | `--bootstrap-mode <builtin\|core>` | 自举构建基础标准库专用（与 `--no-core` 互斥，映射 [`BootstrapMode`](../../sema/session.md#arch-sema-session)），见[身份与依赖输入](#arch-driver-bootstrap-identity) |
| **目标与代码生成** | `--target <TRIPLE>`、`--target-cpu <CPU>`、`--target-feature <SPEC>`、`--abi-env <ENV>`、`--abi-flag <FLAG>` | 交由 [`TargetSpecResolver`](#arch-driver-target-sysroot) 统一解析 |
| | `-O <0\|1\|2\|3>` | 映射至 [`CodeGenOptLevel`](../../codegen/driver.md#arch-codegen-driver)（`None`/`Less`/`Default`/`Aggressive`） |
| | `--reloc-model <default\|static\|pic\|dynamic-no-pic>` | 按[目标和产物用途](../../codegen/driver.md#arch-codegen-reloc-model)解析 `RelocModelKind` |
| | `--code-model <tiny\|small\|kernel\|medium\|large>` | 映射至 `CodeModelKind` |
| | `-g` / `--debug-info <none\|line-tables\|full>` | 映射到 `PackageOptions.DebugInfo`，`-g` 取 `Full`，控制 [`DebugInfoEmitter`](../ecosystem/debug.md#arch-ecosystem-debug) 调试信息发射等级 |
| **Layer 1 预处理** | `--build-mode <debug\|release>` | 注入 `build.mode`（[`BuildMode`](../../frontend/preprocessor.md#arch-frontend-preprocessor)，默认 `debug`） |
| | `--ink-version <MAJOR.MINOR.PATCH>` | 显式注入 `ink.version`（经 [`resolveRequestConfig`](../../../../src/include/ink/core/config/request_config.h) 按显式覆写、`INK_VERSION` 与 [`ConfigManager`](../../../../src/include/ink/core/config/config_manager.h) 的 `InkVersion` 默认值解析），与[清单的最低语言版本](../workspace/manifest.md#最低语言版本)分开传递 |
| | `--feature <NAME[=true\|false]>` | 注入 `feature.<name>` 布尔开关（省略值等价 `true`，可重复）。两类注入选项均按[外部键校验](../../frontend/preprocessor.md#arch-frontend-preproc-keys)收集，命令行内的冲突或非法键报 [`INK-D0008`](../diagnostics.md#驱动与链接诊断码表-ink-d) |
| | `--config <PATH=TYPE:VAL>` | 用[规范键](../../frontend/preprocessor.md#arch-frontend-preproc-keys)覆盖清单中的 `config.<path>` 默认值或注入新值（支持显式 `bool:`/`int:`/`str:` 前缀或字面量推断；解析失败报 [`INK-D0008`](../diagnostics.md#驱动与链接诊断码表-ink-d)） |
| **编译期沙箱与上限** | `--allow-comptime-abs-io`、`--allow-comptime-outside-io` | 独立编译按这两个开关填写本包的 `ComptimeFileRequest` 和逐项批准，未指定时关闭。跨包上限用[逐包选项](../workspace/scheduler.md#arch-workspace-cli)，[权限合成](../workspace/manifest.md#arch-workspace-comptime-access)后填入语义会话 |
| | `--comptime-max-steps <N>`、`--comptime-max-call-depth <N>`、`--comptime-max-heap-bytes <N>`、`--comptime-max-heap-slots <N>`、`--template-max-depth <N>`、`--preproc-max-depth <N>`、`--parser-max-depth <N>` | `ConfigLimitOverrides` 保留语义预算输入原文，由[请求级配置](../../sema/session.md#arch-sema-config)选定来源、校验和冻结。配置失效按[驱动诊断](../diagnostics.md#驱动与链接诊断码表-ink-d)报告，成功装配后的实际超限走对应阶段诊断 |
| **输出与阶段控制** | `-o <PATH>` / `--out-dir <DIR>` | 主输出路径或目录（二者同时给出时 `-o` 覆盖主产物路径） |
| | `--output-inkmeta <PATH>` | 显式 `.inkmeta` 落盘路径（默认 `<out-dir>/<pkg>.inkmeta`） |
| | `--emit <KIND[,KIND...]>` | 可多选：`tokens`、`preproc`、`ast`、`expanded-ast`、`hir`、`llvm-ir`、`llvm-bc`、`asm`、`obj`、`inkmeta`、`dep-info`、`link` |
| | `--no-incremental` | 置 `PackageOptions.EnableIncremental = false`，强制从源码执行请求所需阶段 |
| **Lint 与诊断校验** | `-A <LINT>` / `-W <LINT>` / `-D <LINT>` | 依次追加至 `PackageOptions.SessionOptions.LintOverrides`，见[全局告警策略](../../sema/diagnostics.md#arch-sema-lint-policy) |
| | `--verify-diagnostics` | 执行 [`UiDiagnosticVerifier` 诊断验证协议](../quality/testing.md#arch-quality-verify) |
| **链接与性能** | `--linker <lld\|system\|PATH>`、`--link-arg <ARG>` | 只在发射计划实际执行原生链接时传给 [`ProgramLinker`](linker.md#arch-driver-linker) |
| | `--time-passes` | 统计各阶段（词法/预处理/语法/Sema Phase 0–5/CodeGen/InkMeta/Link）微秒耗时，遵守[输出通道](../diagnostics.md#arch-toolchain-cli-common) |

> [!NOTE]
`--crate-type=dylib` 的[交付范围](linker.md#arch-driver-linker)与[外部接口](../../../semantic/09-layout-and-ffi.md#ffi-library-boundary)分别由链接驱动和语言规范定义。

`CompilerDriver` 在需要语义分析时按[扩展清单](../quality/lint.md#arch-quality-lint)建立只读注册表，`runSemaEmitOnly` 和 `runPackageCompile` 均从 `PackageOptions.Lints` 取同一快照。根据 `OutputKind == CrateType::Executable` 设置 `PackageOptions.SessionOptions.IsExecutableRoot`。[仅语义检查和包编译](#arch-driver-emit-plan)共用[程序入口选择](../../sema/emission.md#程序入口的选择)。可执行目标只请求目标文件或清单时，仍按 `--crate-type=bin` 生成[宿主入口适配器](../../codegen/driver.md#宿主入口适配器)，供[独立链接](linker.md#严格链接执行时序)使用。

### arch-driver-emit-plan

**按产物选择阶段** `[DONE]`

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

- 主产物取上表最深的已选种类，同一行按表中从右向左取首个已选项。`-o` 指定主产物路径，其他产物按包名和种类在 `--out-dir` 下独立命名。仅有一个文本检查产物且未指定路径或目录时可写 stdout。清单按 `--output-inkmeta` 发布，清单为主产物时 `-o` 直接指定该发布路径，两个显式路径冲突报 `INK-D0001`。
- `.d` 的左侧列出其他已选文件产物的交付路径。单独请求 `dep-info` 时以默认目标文件路径为规则目标，不写目标文件。右侧对可表示路径进行 Make 转义。缺失、不可读或无法用路径表示的观察不能写成空路径，也不能要求 Make 先构建不存在的文件。给受影响目标附加唯一的强制重验前置项并为该项写空规则，使下次构建重新执行文件探测。
- `obj` 的用户路径（如 `-o app.o`）与 `OutputCodeArtifactPath` 提供的代际文件命名基准分开处理。新发布与命中均从[固定代](../../codegen/driver.md#arch-codegen-outputs)复制已核验的目标文件到交付目录内的唯一临时文件，关闭后原子替换目标。禁止硬链接回可变输出。失败时保留旧交付文件、清理临时文件并报告 [`INK-D0007`](../diagnostics.md#驱动与链接诊断码表-ink-d)，不得撤销已成功发布的缓存代。
- `DriverExecutionResult` 传回真实复用状态与各项成功交付的文件路径，从 `ProgramLinkResult::EmittedArtifacts` 收取[最终调试产物](../ecosystem/debug.md#arch-ecosystem-debug-delivery)。对 `dep-info`、`tokens,preproc,ast`、`hir,obj`、`llvm-ir,llvm-bc,asm,obj` 分别验证实际输出集，并对首次发射、命中、禁用增量与交付失败核对旧文件内容。
- 将 `PackageOptions.Cancel` 传给短路径、包构建和最终链接。`DriverExecutionResult` 分别保留取消状态和按[公共批次规则](../diagnostics.md#arch-toolchain-cli-common)算出的 `ExitCode`。外层合并各请求的有效结果，不能只保留最后一次调用的状态。

#### 交付路径核验

`CompilerDriver` 和 [`ProgramLinker`](linker.md#严格链接执行时序)共享 `DeliveryPlan`。按请求登记全部实际文件输出与受保护输入。输入覆盖源码、依赖清单、不可变代际文件、归档和原生输入，输出含需要保留的启动文件及[独立调试产物](../ecosystem/debug.md#arch-ecosystem-debug-delivery)。独立链接自行建立计划。内嵌链接继承外层计划，按同一交付项补足实际路径，不重复添加外层已预留的项。外层已发布的清单和配套目标在进入链接时从待交付集合移到受保护输入，避免把正常的阶段交接判为输出冲突。

在对应步骤写出前检查各输出互不冲突，且均不与受保护输入重合。已有文件按[物理身份](../workspace/manifest.md#arch-workspace-source-identity)及规范路径比较。新路径按已解析的父目录和剩余路径分量比较，遵循所在文件系统的名称等价关系。加入新的输入或输出后复验，最终替换前再核对父目录和目标身份。冲突时停止该项交付，保留原文件，不用原子替换绕过别名检查。

验收以 `-o` 指向配套目标的硬链接，用两个不同目录别名分别指定计划及启动桩的同一新路径，再以额外原生输入作为最终输出。检查原内容和固定代不受影响。

## 核心类与核心接口

```cpp
namespace ink::toolchain::driver
{
    enum class CrateType : std::uint8_t
    {
        Bin = 0,
        Lib = 1,
        StaticLib = 2,
        Dylib = 3,
        Obj = 4,
    };

    enum class EmitKind : std::uint8_t
    {
        Tokens = 0,
        Preproc = 1,
        Ast = 2,
        Hir = 3,
        LlvmIr = 4,
        LlvmBc = 5,
        Asm = 6,
        Obj = 7,
        InkMeta = 8,
        Link = 9,
    };

    class ConfigLimitOverrides final
    {
        public:
            std::expected<void, core::Diagnostic> parseAndAddOverride(std::string_view KeyEqualsValue);
            const core::RequestLimitOverrides& rawOverrides() const noexcept;
            std::expected<core::ResolvedRequestConfig, core::Diagnostic> resolve(const core::ConfigEnvironmentSnapshot& Env, std::optional<std::string_view> ExplicitInkVersion = std::nullopt) const;
    };

    struct DriverCompileRequest
    {
            std::vector<std::filesystem::path> InputFiles;
            std::optional<std::filesystem::path> OutputFile;
            std::optional<std::filesystem::path> OutDir;
            std::optional<std::string> PackageName;
            std::optional<std::filesystem::path> PackageRoot;
            CrateType OutputCrateType = CrateType::Obj;
            std::vector<EmitKind> EmitKinds;
            std::vector<std::pair<std::string, bool>> Features;
            bool VerifyDiagnostics = false;
            bool ShowHelp = false;
            bool ShowVersion = false;
            TargetSpecInput TargetInput;
            codegen::CodeGenOptLevel OptLevel = codegen::CodeGenOptLevel::O0;
            std::optional<std::filesystem::path> ExplicitSysroot;
            std::optional<std::string> EnvInkSysroot;
            ConfigLimitOverrides LimitOverrides;
            core::ConfigEnvironmentSnapshot Environment;
            core::CancellationToken Cancel;
            bool CaptureLlvmIr = false;
            std::vector<core::LintOverrideEntry> LintOverrides;
            core::DiagnosticOutputStyle DiagStyle = core::DiagnosticOutputStyle::Human;
            core::ColorPolicy Color = core::ColorPolicy::Auto;
            std::optional<std::filesystem::path> ExecutablePath;
            // Stage 2+ 多包与链接扩展（PackageOptions、ExpectedDependencyBuilds、NativeToolchainPath、StdPackageName、Meta/NativeSearchDirs、LinkerChoice、DeliveryPlan 等）随完整包编译落地。
    };

    struct DriverExecutionResult
    {
            int ExitCode = 0;
            bool Succeeded = false;
            std::vector<std::filesystem::path> EmittedFiles;
            std::string EmittedHirText;
            bool Cancelled = false;
            std::optional<ResolvedSysroot> Sysroot;
            std::string EmittedLlvmIr;
            std::optional<inkmeta::BackendBuildKey> BuildKey;
            std::vector<inkmeta::CompilerSupportRef> RequiredCompilerSupport;
            std::vector<inkmeta::CompilerSupportRef> AssemblyCompilerSupport;
            std::string StdoutText;
    };

    // 属于 driver_options，供公共 CLI 的响应文件入口使用。
    class ResponseFileExpander final
    {
        public:
            using PassthroughBoundaryPredicate = std::function<bool(std::string_view)>;

            static constexpr std::size_t DefaultMaxDepth = 16U;
            static constexpr std::size_t DefaultMaxFileBytes = 4U * 1024U * 1024U;

            static std::expected<std::vector<std::string>, core::Diagnostic> expand(std::span<const std::string_view> RawArgs, std::size_t MaxDepth = DefaultMaxDepth, std::optional<std::filesystem::path> WorkingDir = std::nullopt);
            static std::expected<std::vector<std::string>, core::Diagnostic> expand(std::span<const std::string_view> RawArgs, const PassthroughBoundaryPredicate& IsPassthroughBoundary, std::size_t MaxDepth = DefaultMaxDepth, std::optional<std::filesystem::path> WorkingDir = std::nullopt);
    };

    class CompilerDriver final
    {
        public:
            CompilerDriver(core::SourceManager& Sources, core::DiagnosticEngine& Diagnostics);

            std::expected<DriverCompileRequest, core::Diagnostic> parseArguments(std::span<const std::string_view> RawArgs, std::optional<std::filesystem::path> ExecutablePath = std::nullopt, core::DiagnosticOutputStyle* ParsedStyle = nullptr, core::ColorPolicy* ParsedColor = nullptr) const;
            DriverExecutionResult compile(const DriverCompileRequest& Request);

        private:
            core::SourceManager& Sources;
            core::DiagnosticEngine& Diagnostics;
    };
} // namespace ink::toolchain::driver
```
