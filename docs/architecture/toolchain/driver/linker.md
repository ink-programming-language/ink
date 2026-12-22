# `ink-link` 程序级核验、启动桩合成与原生链接驱动

- **源码路径**：`src/include/ink/toolchain/driver/program_linker.h`、`src/lib/toolchain/driver/`、`src/tools/ink-link/`

---

### arch-driver-linker

**程序级链接编排（`ProgramLinker`）与原生链接器调用（`NativeLinkerInvoker`）** `[PARTIAL]`

Ink 程序不能绕过 `.inkmeta` 直接把各包 `.o`/`.obj` 喂给系统 `ld`/`link.exe`。`ink-link` 将 下述程序核验与链接流程 封装为独立工具与复用库，既供 `inkc` 与 [`ink`](../workspace/scheduler.md#arch-workspace-scheduler) 调用，也供 CMake、Bazel、Ninja 等外部构建系统无缝集成。

首版对 [`basic-runtime-loading`](../../../semantic/01-basic-concepts.md#basic-runtime-loading) 的初始闭包提供两种互斥的交付方式。`exe` 静态链接闭包所需的 Ink 代码，或由原生宿主使用一个将闭包与运行时封装在一起的独立 `dylib`。导出边界见 [`ffi-library-boundary`](../../../semantic/09-layout-and-ffi.md#ffi-library-boundary)。受控追加安排在二期，走[进程级装载器](../../sema/emission.md#arch-sema-loaded-state)。

## 命令行语法与参数表

> 公共选项（`-h`/`--help`、`-V`/`--version`、`-v`/`--verbose`、`@<FILE>`、`--error-format`、`--color`）与退出码见 [公共 CLI 契约](../diagnostics.md#arch-toolchain-cli-common)；目标三元组与代码生成选项（`--target`、`--target-cpu`、`--target-feature`、`--abi-env`、`--abi-flag`、`-O`、`-g`、`--debug-info`、`--reloc-model`、`--code-model`、`--sysroot`）沿用 [`arch-driver-target-sysroot`](inkc.md#arch-driver-target-sysroot) 与 [`arch-driver-inkc`](inkc.md#arch-driver-inkc)。

```text
ink-link [OPTIONS] --meta <PKG>=<PATH.inkmeta>... [-o <OUTPUT>]
```

| 参数 | 说明 |
| --- | --- |
| `--meta <PKG>=<PATH.inkmeta>` | 参与最终程序的包清单（可重复，须包含完整传递依赖闭包；缺少输入报 [`INK-D0002`](../diagnostics.md#驱动与链接诊断码表-ink-d)） |
| `--kind <exe\|dylib\|staticlib>` | 链接产物种类（默认 `exe`）。`staticlib` 仅打包目标文件为 `.a`/`.lib`，不合成可执行启动桩 |
| `-o <PATH>` | 最终产物输出路径（`--verify-only` 时可省略） |
| `--runtime-lib <PATH>` | 显式指定 `ink::runtime` 静态库（省略时由 `SysrootLocator` 定位） |
| `--linker <lld\|system\|PATH>` | 选择内建 `lld`（需根 CMake 启用 `INK_ENABLE_LLD`）、宿主默认原生链接器（MSVC `link.exe` / GNU `ld` / Apple `ld64` / `cc`）或显式可执行路径；缺失报 [`INK-D0009`](../diagnostics.md#驱动与链接诊断码表-ink-d) |
| `--object <FILE>` | 附加外部原生目标文件（如 C/C++/汇编 `.o`/`.obj`） |
| `-L <DIR>` / `-l <KIND=>NAME` | 附加原生库搜索路径与原生库 |
| `--link-arg <ARG>` / `-Wl,<ARG>` | 透传到底层原生链接器的原始参数 |
| `--strip` / `--gc-sections` / `--no-gc-sections` | 控制符号剥离与未引用段回收（启动桩已标记 `llvm.used`，不受 `--gc-sections` 误删） |
| `--verify-only` | 只执行[只读核验](#严格链接执行时序)，与 `--keep-init-stub`、`--emit-startup-plan` 互斥 |
| `--keep-init-stub <PATH>` | 将合成的启动桩 `.o`/`.obj` 保留至指定路径供审计 |
| `--emit-startup-plan <PATH>` | 以可读文本或 JSON 导出三阶段 `ProgramStartupPlan`（用于排查 `#[init]` 优先级与动态全局初始化序） |

## 严格链接执行时序

`ProgramLinker::linkProgram` 在单个 [`inkmeta::PackageStoreRegistry`](../../inkmeta/schema.md#arch-inkmeta-reuse) 的生命周期内按下列顺序执行，确保从核验到原生链接器落盘期间全部参与包的[发布代读租约](../../inkmeta/schema.md#arch-inkmeta-publication)持续有效：

1. **挂载并固定发布代**：内嵌调用优先使用[包编译结果](../../codegen/driver.md#arch-codegen-outputs)已固定的完整注册表，直接核对参与包与代集合，禁止再按可切换路径打开。独立调用按 `--meta` 清单逐个调用 `Registry.loadAndRegisterPackage(PkgName, Path)` 并调用 `Registry.wireAndVerifyAllDependencies()`。以上及后续读取中，将任何 `MetaError` 映射为 [`INK-M0001`](../../inkmeta/format.md#arch-inkmeta-diagnostics)–[`INK-M0003`](../../inkmeta/format.md#arch-inkmeta-diagnostics) 停止链接。
2. **程序级核验**：调用 [`inkmeta::ProgramLinkVerifier::verify(Registry, Target)`](../../inkmeta/schema.md#arch-inkmeta-link)，含[配套机器码兼容性](../../inkmeta/schema.md#arch-inkmeta-machine-compat)。`ProgramLinkConflict` 原样经 [`INK-G0005`](../../codegen/driver.md#arch-codegen-diagnostics) 报告（并可用 [`SymbolDemangler`](../inspect/demangle.md#arch-inspect-demangle) 在附加笔记中呈现可读符号名）。
3. **只读启动核验**。仅 `exe` 与 `dylib` 从固定存储调用 [`readStartupManifest()`](../../inkmeta/schema.md#arch-inkmeta-module-init)，将全体输入交给 [`InitHookScheduler::scheduleProgramStartup`](../../sema/emission.md#arch-sema-init-order)，保留同一份 `ProgramStartupPlan`。`staticlib` 无启动计划。
4. **统一返回点**。三种 `Kind` 在此检查 `VerifyOnly`，通过即返回。此路径允许省略 `-o`，不查找原生链接器或运行时库，不创建临时输出，不生成计划文件、启动桩或归档。与只读模式冲突的写出请求以及向 `staticlib` 请求启动产物，均在参数阶段报 [`INK-D0001`](../diagnostics.md#驱动与链接诊断码表-ink-d)。
5. **生成文件**。通过返回点后，`exe` 先执行 [`basic-program-entry`](../../../semantic/01-basic-concepts.md#basic-program-entry) 的 `[OPEN]` 钩子。此后才按产物种类创建调用器。`staticlib` 将下述归档成员交给 `createStaticArchive`。其他种类按需写出 `--emit-startup-plan`，再用同一计划、[已解析目标](inkc.md#arch-driver-target-sysroot)和代码生成选项调用 [`emitProgramInitStub`](../../codegen/driver.md#arch-codegen-driver)，写到临时目录或 `--keep-init-stub` 指定的位置，收取启动桩返回的 `RequiredCompilerSupport`。若有新增需求，调用 [`ProgramLinkVerifier::verify(Registry, Target, RequiredCompilerSupport)`](../../inkmeta/schema.md#arch-inkmeta-link)，在原注册表上连同全部启动桩需求补做[同名契约核验](../../codegen/driver.md#arch-codegen-link-symbols)。
6. **原生链接**。仅 `exe` 与 `dylib` 按[目标辅助库](../../codegen/emit.md#目标辅助库)合并各配套产物的 `RequiredCompilerSupport` 与启动桩需求，从[目标 Sysroot](inkc.md#arch-driver-target-sysroot)定位提供库，将核实过的路径写入 `NativeLinkCommand::CompilerSupportLibraries`。缺少必需库或入口时报 [`INK-D0005`](../diagnostics.md#驱动与链接诊断码表-ink-d)。调用 `invokeLink` 时依次提交顶层启动桩目标文件、全部包配套输入、`--object`、`ink::runtime` 静态库、原生库、编译器辅助库及平台 CRT。默认分配器的归档规则见[桥接发射](../../codegen/emit.md#核心降低规则)。非零退出时将截获的 stderr 附入 [`INK-D0010`](../diagnostics.md#驱动与链接诊断码表-ink-d)，启用反修饰时附注 Ink 符号名。

## 配套目标和静态归档

从固定代的 [`companionArtifacts()`](../../inkmeta/schema.md#arch-inkmeta-reuse) 取得已核验的路径、种类和摘要，按规范包名及包内记录顺序收集，同一包同一代的同一条记录只消费一次。将清单相对路径按该清单的目录解析为已核验的绝对路径，连同包名、构建代和记录序号装入 `LinkArtifact`。

- 最终链接时，`ObjectFile` 作为普通顶层目标。`StaticLibrary` 按目标链接器逐库强制纳入全部成员，GNU 兼容链接器用局部 `--whole-archive` 并恢复之前的状态，COFF 用 `/WHOLEARCHIVE:<path>`，Mach-O 用 `-force_load <path>`。不得扩大到运行时库和用户原生库。无法保证该语义时报告链接失败。
- 生成静态库时，保留独立目标，将配套归档按成员顺序展开成目标文件，校验目标格式，排除原归档索引并重建索引。成员身份包括所属包、产物和成员序号，同名成员不得相互覆盖。连同 `--object` 交给归档器，不嵌套归档，不加入启动桩或运行时库。

验收用仅由启动桩引用的归档成员，分别检查 GNU ld、LLD 和再归档结果。三种输出均以 `--verify-only` 省略 `-o` 测试，断言所有输出及调用器计数为零。

## 核心类与核心接口

```cpp
namespace ink::driver
{
    enum class LinkOutputKind : std::uint8_t
    {
        Executable,
        DynamicLibrary,
        StaticLibrary,
    };

    struct LinkPackageInput
    {
            std::string PackageName;
            std::string InkMetaPath;
    };

    struct ProgramLinkRequest
    {
            LinkOutputKind Kind = LinkOutputKind::Executable;
            ResolvedTargetSpec Target; // 独立 CLI 解析一次，内嵌调用传入本轮结果
            inkmeta::PackageStoreRegistry* PinnedPackages = nullptr; // 借用至 linkProgram 返回
            codegen::DebugInfoLevel DebugInfo = codegen::DebugInfoLevel::None;
            codegen::CodeGenOptLevel OptLevel = codegen::CodeGenOptLevel::Default;
            codegen::RelocModelKind RelocModel = codegen::RelocModelKind::Default;
            codegen::CodeModelKind CodeModel = codegen::CodeModelKind::Small;
            std::string ExplicitSysroot;
            std::optional<std::string> ExplicitRuntimeLibPath;
            std::vector<LinkPackageInput> ParticipatingPackages;
            inkmeta::PackageResourceRootMap ResourceRoots;
            std::vector<std::string> ExtraObjectFiles;
            std::vector<std::string> NativeSearchDirs;
            std::vector<std::string> NativeLibraries;
            std::vector<std::string> ExtraLinkerArgs;
            std::string LinkerChoice = "lld";
            std::string OutputPath;
            std::optional<std::string> KeepInitStubPath;
            std::optional<std::string> EmitStartupPlanPath;
            bool VerifyOnly = false;
            bool StripSymbols = false;
            bool GcSections = true;
    };

    struct LinkArtifact
    {
            std::string PackageName;
            std::array<std::uint8_t, 16> BuildUuid{};
            std::uint32_t RecordIndex = 0;
            inkmeta::CompanionArtifactDesc Artifact;
    };

    struct NativeLinkCommand
    {
            target::TargetContext Target = target::TargetContext::native();
            LinkOutputKind Kind = LinkOutputKind::Executable;
            std::vector<LinkArtifact> PackageArtifacts;
            std::string InitStubObjectFile; // 仅 Executable / DynamicLibrary 非空，须作为顶层输入传给链接器
            std::vector<std::string> ExtraObjectFiles;
            std::string RuntimeStaticLibPath;
            std::vector<std::string> CompilerSupportLibraries;
            std::vector<std::string> NativeSearchDirs;
            std::vector<std::string> NativeLibraries;
            std::vector<std::string> ExtraLinkerArgs;
            std::string OutputPath;
            bool StripSymbols = false;
            bool GcSections = true;
    };

    class NativeLinkerInvoker
    {
        public:
            virtual ~NativeLinkerInvoker() = default;
            virtual std::expected<void, core::Diagnostic> invokeLink(const NativeLinkCommand& Command) = 0;
            virtual std::expected<void, core::Diagnostic> createStaticArchive(const target::TargetContext& Target, std::span<const LinkArtifact> PackageArtifacts, std::span<const std::string> ExtraObjects, std::string_view OutputArchivePath) = 0;
    };

    // 内建实现：EmbeddedLldInvoker（调用编入的 lld::elf / lld::coff / lld::macho）与 SubprocessLinkerInvoker（调用系统链接器并捕获 stderr）。
    class DefaultLinkerInvokerFactory final
    {
        public:
            static std::expected<std::unique_ptr<NativeLinkerInvoker>, core::Diagnostic> create(std::string_view LinkerChoice, const target::TargetContext& Target);
    };

    class ProgramLinker final
    {
        public:
            explicit ProgramLinker(core::DiagnosticEngine& Diagnostics);

            static std::expected<ProgramLinkRequest, core::Diagnostic> parseArguments(std::span<const std::string_view> Args);
            std::expected<void, core::Diagnostic> linkProgram(const ProgramLinkRequest& Request);

        private:
            core::DiagnosticEngine& Diagnostics;
    };
} // namespace ink::driver
```
