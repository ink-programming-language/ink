# `ink::codegen` 目标发射与包级编译驱动

- **源码路径**：`src/include/ink/codegen/backend_emitter.h`、`src/include/ink/codegen/package_compiler.h`、`src/lib/codegen/`

---

### arch-codegen-driver

**目标发射与包级编译驱动（`BackendEmitter` 与 `PackageCompiler`）** `[DONE]`

`PackageCompiler` 协调单个包的构建、发布与整包复用（第 1–5 步）。第 6 步由最终链接驱动执行。 只请求中间产物时按[阶段计划](../toolchain/driver/inkc.md#arch-driver-emit-plan)截断。

1. **建立包环境**。`Options.Target` 是依照[目标接口](../sema/session.md#arch-sema-target)完成规范化的唯一目标输入。调用方按[请求快照](../sema/session.md#arch-sema-config)建立前端上下文。从 `Options.DependencyResourceRoots` 构造 [`inkmeta::PackageStoreRegistry`](../inkmeta/schema.md#arch-inkmeta-reuse)，用 `Options.Limits` 和[已验证注册表](../sema/diagnostics.md#arch-sema-lint-allow)构造 `sema::SemaContext Context(Frontend, Options.Limits, Options.Lints)`。`Options.Lints` 为空时使用双参构造函数加载内置表。将 `Options.PackageName`、`Options.PackageSemVer`、`Options.PackageRootDir`、`Options.DependencyResourceRoots.PackageNameToDirectory` 和 `Options.Cancel` 写入 `SessionOptions` 副本的对应字段，核对副本中的 `ComptimeFileRequest` 与 `PackageFileAccess` 来自同一次[工作区或独立请求装配](../toolchain/workspace/manifest.md#arch-workspace-comptime-access)，其中无源码依赖的声明请求取自已选定且通过[清单准入](../inkmeta/schema.md#arch-inkmeta-reuse)的固定代。再构造 `sema::SemaSession Session(Context, Options.Target, SessionOptions)`。
2. **解析源码与核验依赖**。`parsePackageSources` 将 `Options.Target` 写入 `PreprocOptions` 副本的 `Target` 并[创建预处理环境](../frontend/preprocessor.md#arch-frontend-preprocessor)，以同一预处理环境处理本包源码并调用 `Session.setPreprocEnvDigest(Environment.computeDigest())`，原样传递[可选摘要](../frontend/preprocessor.md#arch-frontend-preprocessor)。需要后端的路径调用 [`BackendEmitter::prepare`](#arch-codegen-reloc-model)（要求根 [`CMakeLists.txt`](README.md#构建系统与前序模块前置接口约定) 已编入对应 LLVM 目标后端），失败时交付一次返回的诊断并停止。成功时以 `Backend` 引用准备好的发射器并保存 `BackendKey = Backend.buildKey()`，在探测缓存前填入[规范化原生配置](../inkmeta/schema.md#arch-inkmeta-native-imports)。`loadDependencyPackages` 接收[驱动装配的依赖](../toolchain/driver/inkc.md#arch-driver-bootstrap-identity)并执行[挂载与回退](#arch-codegen-dependency-fallback)。仅当 `EnableIncremental`、`PublishPackage` 均为真且[输出计划](#arch-codegen-outputs)允许复用时，才探测 `OutputInkMetaPath` 的同包增量候选。若存在候选，先向空的隔离注册表调用 [`inheritPinnedPackages`](../inkmeta/schema.md#arch-inkmeta-link)，继承本次已固定的全部依赖及直接边。再以 `Options.PackageName` 挂载候选，调用 `wireAndVerifyAllDependencies` 校验完整闭包。候选未命中只销毁隔离表。构造 `InkMetaDependencyVerifier` 时，`CurrentDependencies` 使用已挂载的[本次依赖注册表](../inkmeta/schema.md#arch-inkmeta-dependency-edges)，不借用候选表。`verifyTargetAndPreprocCompatibility(Store, true)` 返回 `false` 时走源码路径。仅在[整包语义与产物复验](../inkmeta/schema.md#arch-inkmeta-reuse)通过后才调用 [`restoreSemanticWarnings(Store)`](../inkmeta/schema.md#arch-inkmeta-warnings)。结果缺失则放弃命中，解码错误走[回退](#arch-codegen-dependency-fallback)。命中时用完整隔离表取得[交付许可](#arch-codegen-outputs)，移交该表与读租约，不重开清单路径，依次经 `DiagnosticEngine::report` 交付恢复的告警，跳过第 3–5 步。仅在本轮无错误且所需输出齐备时成功。禁用增量时同时跳过本包查询恢复，保留依赖核验与新代发布。
3. **生成并封口**。构造 [`sema::SemaDriver Driver(Session)`](../sema/driver.md#arch-sema-driver)，调用 `Driver.compilePackage(PackageModules)`。先按[取消协议](../sema/query.md#arch-sema-query-cancellation)处理 `CompileOutput.Cancelled`。未取消时检查 [`CompileOutput.LoadFailure`](../sema/driver.md#arch-sema-load-failure)，存在时将原始错误连同 `ArtifactPath` 交给[回退流程](#arch-codegen-dependency-fallback)，禁止继续封口或按普通编译错误返回。随后检查 [`CompileOutput.TargetFailure`](../sema/driver.md#arch-sema-target-failure)，存在时在 `Source` 与 `Span` 所指位置用目标配置和 `Description` 报 [`INK-G0001`](#arch-codegen-diagnostics)，不触发依赖重建，不发射或发布。用本轮缓冲式 `DiagnosticConsumer` 从[包级诊断出口](../sema/diagnostics.md#arch-sema-diagnostic-output)收集这次调用中已提交的[本包语义告警](../inkmeta/schema.md#arch-inkmeta-warnings)作为 `CommittedWarnings`，按[回退规则](#arch-codegen-dependency-fallback)只向用户交付最终一轮诊断。仅当 `CompileOutput.Succeeded` 且无错误时，发射器与序列化器消费同一个 `SemaCompileOutput` 中的[封口结果](../sema/emission.md#arch-sema-emission)，含延迟分支可能引用的依赖。建壳前完成[本包最终符号核验](#arch-codegen-link-symbols)，并检查 [`CompactSymbols`](../sema/types.md#arch-sema-mangler)，若相邻两项同名且原始载荷不同，报 [`INK-G0005`](#arch-codegen-diagnostics) 并在建壳前停止。两者均借用 `*Driver.services().Mangler`，须在 `Driver` 析构前完成。
4. **发射本代产物**。需要发布时才按[发布协议](../inkmeta/schema.md#arch-inkmeta-publication)调用 `inkmeta::PackagePublication::begin(Options.OutputInkMetaPath, Options.OutputCodeArtifactPath)`。成功结果持有 `Publication`。驱动按[外链核验](#arch-codegen-link-symbols)取得 `std::vector<inkmeta::GeneratedLinkSymbol> GeneratedSymbols`，保存至发布结束。将[建壳前选定的导入绑定](emit.md#arch-codegen-coff-dll)保存为 `NativeImports`，传给两个发射器。以 `GlobalDataEmitter` 与 `FunctionEmitter` 建立 `llvm::Module`，按需生成[宿主入口适配器](#宿主入口适配器)，再由 `Backend` 优化。先完成[后端中间输出](#arch-codegen-outputs)。`PublishPackage` 为假时至此返回，不创建发布代。否则按[配套产物的生成方式](#arch-codegen-package-archive)写出本代文件，取得 `RequiredCompilerSupport`。
5. **发布包**。构造 `inkmeta::InkMetaSerializer Serializer(Session, CompileOutput, *Driver.services().Mangler)`，调用 `Serializer.emitPackageMetadata(Options.PackageName, PackageModules, Publication, ArtifactKind, BackendKey, Options.PreprocOptions.FeatureEntries, CommittedWarnings, GeneratedSymbols, RequiredCompilerSupport, NativeImports, StoreRegistry)`，取成功返回的存储交付[固定代结果](#arch-codegen-outputs)。发布与程序核验对配套产物共用[机器特性契约](../inkmeta/schema.md#arch-inkmeta-machine-compat)。发布 I/O 错误按[元数据诊断](../inkmeta/format.md#arch-inkmeta-diagnostics)交付，其他失败按[回退规则](#arch-codegen-dependency-fallback)处理。
6. **程序核验与 AOT 最终链接**。执行次序、只读检查与归档规则由 [`ProgramLinker`](../toolchain/driver/linker.md#arch-driver-linker) 定义。启动桩发射器消费[初始闭包](../sema/emission.md#arch-sema-loaded-state)已核验的 `ProgramStartupPlan`，不重新打开清单或重新调度。它将计划原子写为独立目标文件，包含单一 **`InternalLinkage`** 入口函数（候选名 `__ink_run_all_init_hooks`，按[本地名规则](#目标文件内的本地名字)分配），避免 ELF DSO 间符号抢占。该入口按 `ProgramStartupPlan::StaticExits` 逐项发出 [`__ink_register_global_dtor`](emit.md#aot-运行时入口) 调用，实参为 `StorageSymbol` 的地址和 `DropSymbol` 对应入口，不执行静态对象的构造。随后按计划顺序调用各启动符号，同时向 LLVM `llvm.global_ctors` 写入引用实际入口的记录（无重名时为 `{ i32 65535, ptr @__ink_run_all_init_hooks, ptr null }`），对应 ELF `.init_array`、Windows MSVC COFF `.CRT$XCU`、MinGW COFF `.ctors`、Mach-O `__DATA,__mod_init_func` / PIE `__DATA_CONST,__mod_init_func`。将入口列入 `llvm.used`（防止链接器 `--gc-sections` / `/OPT:REF` 裁去启动桩）。受控装载的首批与追加批见[装载器输入](../toolchain/driver/linker.md#arch-driver-managed-load)。

```cpp
namespace ink::codegen
{
    // 以下四个枚举位于独立纯头目标 ink::codegen_options（由 codegen_options.def 生成），不引入 LLVM 或发射器。
    enum class DebugInfoLevel : std::uint8_t
    {
        None = 0,
        LineTablesOnly = 1,
        Full = 2,
    };

    enum class CodeGenOptLevel : std::uint8_t
    {
        O0 = 0,
        O1 = 1,
        O2 = 2,
        O3 = 3,
        Os = 4,
        Oz = 5,
    };

    enum class RelocModelKind : std::uint8_t
    {
        Default = 0, // 解析方式见 arch-codegen-reloc-model。
        Static = 1,
        PIC = 2,
        DynamicNoPIC = 3,
        ROPI = 4,
        RWPI = 5,
        ROPI_RWPI = 6,
    };

    enum class CodeModelKind : std::uint8_t
    {
        Default = 0,
        Tiny = 1,
        Small = 2,
        Kernel = 3,
        Medium = 4,
        Large = 5,
    };

    // Stage 1 已落地的后端配置、输出与单包发射入口（见 src/include/ink/codegen/backend_emitter.h）：
    struct BackendOptions
    {
            target::TargetContext Target = target::TargetContext::native();
            std::string NormalizedTriple;
            std::optional<std::string> CompilerVersion;
            std::vector<inkmeta::NativeProviderBinding> NativeProviders;
            CodeGenOptLevel OptLevel = CodeGenOptLevel::O0;
            RelocModelKind RelocModel = RelocModelKind::Default;
            CodeModelKind CodeModel = CodeModelKind::Default;
            DebugInfoLevel DebugInfo = DebugInfoLevel::None;
    };

    struct BackendOutputPaths
    {
            std::filesystem::path ObjectFilePath;
            std::optional<std::filesystem::path> LlvmIrPath;
            std::optional<std::filesystem::path> AsmPath;
            bool CaptureLlvmIr = false;
    };

    struct BackendEmitResult
    {
            bool Succeeded = false;
            inkmeta::BackendBuildKey BuildKey;
            std::string EmittedLlvmIr;
            std::vector<inkmeta::CompilerSupportRef> RequiredCompilerSupport;
            std::vector<inkmeta::CompilerSupportRef> AssemblyCompilerSupport;
    };

    std::expected<BackendEmitResult, core::Diagnostic> emitCheckedPackage(std::string_view PackageName, sema::SemaSession& Session, const sema::SymbolMangler& Mangler, const sema::SemaCompileOutput& Output, const BackendOptions& Options, const BackendOutputPaths& Paths, core::DiagnosticEngine* DiagEngine = nullptr);
    std::expected<BackendEmitResult, core::Diagnostic> emitCheckedPackage(std::string_view PackageName, sema::SemaSession& Session, const sema::SemaCompileOutput& Output, const BackendOptions& Options, const BackendOutputPaths& Paths, core::DiagnosticEngine* DiagEngine = nullptr);

    // Stage 2+ 完整包编译、增量复用与启动桩接口蓝图（PackageCompiler / AotProgramInitSynthesizer）：
    struct DependencyInput
    {
            std::string ExpectedPackageName;
            std::string InkMetaPath;
            bool IsDirect = false;
    };

    struct FailedDependency
    {
            std::string ExpectedPackageName;
            std::string ManifestPath;
            std::string GenerationId; // 可用时取 BuildUuid，否则取文件摘要或缺失标志
    };

    using DependencySourceFallbackFn = std::function<std::expected<std::string, core::Diagnostic>(const FailedDependency& Failure)>;

    class PublicationPermit
    {
        public:
            virtual ~PublicationPermit() = default;
    };

    using AcquirePublicationPermitFn = std::function<std::unique_ptr<PublicationPermit>(const inkmeta::PackageStoreRegistry& Mounted)>;
    using BuildCompanionArchiveFn = std::function<std::expected<void, core::Diagnostic>(std::string_view ObjectPath, std::string_view ArchivePath)>;

    class PackageOutputSink
    {
        public:
            virtual ~PackageOutputSink() = default;
            virtual bool onTokens(const frontend::tokenizer::TokenizedBuffer& Tokens) = 0;
            virtual bool onPreprocessed(const frontend::preprocessor::PreprocessedBuffer& Tokens) = 0;
            virtual bool onParsed(const frontend::parser::ParsedUnit& Unit) = 0;
            virtual bool onChecked(sema::SemaSession& Session, const sema::SemaCompileOutput& Output) = 0;
            virtual void discardAttempt() noexcept = 0;
    };

    struct PackageBuildOptions
    {
            std::string PackageName;
            std::string PackageSemVer = "0.1.0";
            std::string PackageRootDir;
            std::vector<std::string> SourceFilePaths;
            std::vector<DependencyInput> Dependencies;
            std::vector<target::NativeProviderSpec> NativeProviders;
            core::CancellationToken Cancel;
            inkmeta::PackageResourceRootMap DependencyResourceRoots;
            DependencySourceFallbackFn DependencySourceFallback;
            AcquirePublicationPermitFn AcquirePublicationPermit; // 由调度器捕获包名与本次尝试身份
            // 目标解析见 sema/session.md#arch-sema-target。
            target::TargetContext Target = target::TargetContext::native();
            frontend::preprocessor::PreprocessorStandardOptions PreprocOptions;
            sema::SemaSessionOptions SessionOptions;
            std::shared_ptr<const sema::LintRegistry> Lints;
            core::SemaConfigLimits Limits; // 调用方按 arch-sema-config 选定来源并校验后传入。
            bool EnableIncremental = true;
            bool PublishPackage = true;
            BuildCompanionArchiveFn BuildCompanionArchive;
            PackageOutputSink* IntermediateOutputs = nullptr;
            BackendOutputPaths BackendOutputs;
            DebugInfoLevel DebugInfo = DebugInfoLevel::None;
            CodeGenOptLevel OptLevel = CodeGenOptLevel::O2;
            RelocModelKind RelocModel = RelocModelKind::Default;
            CodeModelKind CodeModel = CodeModelKind::Default;
            std::string OutputInkMetaPath;
            std::string OutputCodeArtifactPath;
    };

    struct PackageBuildResult
    {
            bool Succeeded = false;
            bool ReusedIncrementalCache = false;
            bool NeedsReschedule = false;
            bool Cancelled = false;
            std::unique_ptr<inkmeta::PackageStoreRegistry> PinnedPackages;
            const inkmeta::PackageMetadataStore* PublishedPackage = nullptr; // 借自 PinnedPackages
    };

    class BackendEmitter final
    {
        public:
            static std::expected<std::unique_ptr<BackendEmitter>, core::Diagnostic> create(const BackendOptions& Options);
            ~BackendEmitter();

            const BackendOptions& options() const noexcept;
            inkmeta::BackendBuildKey buildKey() const;

            void configureModule(llvm::Module& Mod) const;
            // IR 验证或中端优化管线内部失败经 reportICE<INK-G0002> 直接终止进程。
            void runMiddleEndOptimizations(llvm::Module& Mod, core::DiagnosticEngine* DiagEngine = nullptr) const;
            // 可恢复目标或写出失败返回 INK-G0001 / INK-G0003 诊断。
            std::expected<BackendEmitResult, core::Diagnostic> emitAotObjectFile(llvm::Module& Mod, const BackendOutputPaths& Paths, core::DiagnosticEngine* DiagEngine = nullptr, bool RunMiddleEnd = true) const;
            static std::string printModuleIr(const llvm::Module& Mod);

        private:
            BackendEmitter(BackendOptions Options, std::unique_ptr<llvm::TargetMachine> Machine);
            BackendOptions Options;
            std::unique_ptr<llvm::TargetMachine> Machine;
    };

    class PackageCompiler final
    {
        public:
            // Frontend 持有本轮前端上限，Options.Limits 提供对应的语义预算。
            explicit PackageCompiler(frontend::FrontendContext& Frontend);

            PackageBuildResult compilePackage(const PackageBuildOptions& Options);

        private:
            bool parsePackageSources(const PackageBuildOptions& Options, sema::SemaSession& Session, std::vector<frontend::parser::ParsedUnit>& OutParsedUnits, std::vector<sema::ModuleId>& OutPackageModules);
            bool loadDependencyPackages(const PackageBuildOptions& Options, inkmeta::PackageStoreRegistry& StoreRegistry, sema::SemaSession& Session);
            bool emitLlvmIrForPackage(sema::SemaSession& Session, const sema::SemaCompileOutput& CompileOutput, const sema::SymbolMangler& Mangler, DebugInfoLevel DebugInfo, llvm::Module& OutLlvmModule);

            frontend::FrontendContext& Frontend;
    };

    // 在最终链接阶段将已调度的计划发射为启动目标文件。
    class AotProgramInitSynthesizer final
    {
        public:
            explicit AotProgramInitSynthesizer(core::DiagnosticEngine& Diagnostics);

            bool emitProgramInitStub(const sema::ProgramStartupPlan& Plan, const target::TargetContext& Target, CodeGenOptLevel OptLevel, RelocModelKind RelocModel, CodeModelKind CodeModel, DebugInfoLevel DebugInfo, std::string_view OutputObjectPath, std::vector<inkmeta::CompilerSupportRef>& RequiredCompilerSupport);

        private:
            core::DiagnosticEngine& Diagnostics;
    };
} // namespace ink::codegen
```

#### 宿主入口适配器

[入口选择结果](../sema/emission.md#程序入口的选择)有值时，在根包内合成目标 CRT 的外链入口。以目标 C ABI 分类宿主侧签名，按选定函数的[实际调用契约](abi.md#目标-abi-分类结果)发出 Ink 调用。适配器的最终名和物理契约在建壳前进入[生成定义核验](#arch-codegen-link-symbols)，并由[链接记录](../inkmeta/schema.md#arch-inkmeta-link)关联 Ink 声明。Ink 函数保留自己的链接属性，私有入口可在同一目标文件内直接调用。

CRT 运行[自动启动桩](#arch-codegen-driver)后进入适配器，不在适配器内重复启动。按 [`basic-program-entry`](../../semantic/01-basic-concepts.md#basic-program-entry) 截取宿主参数。有参时将宿主文本转换为 [`string`](../../semantic/02-types-and-conversions.md#type-string)，在连续的元素槽上构造切片，不能将原生参数指针数组直接解释为 Ink 字符串数组。返回后释放参数存储，将保存的结果经目标 CRT 交回宿主，由[退出登记服务](emit.md#aot-运行时入口)执行已登记的清理。

为参数转换记录已构造的元素数，按[入口的解码约定](../../semantic/01-basic-concepts.md#basic-program-entry)逐个校验后填槽。解码失败时保留出错的用户参数序号，逆序清理完整前缀并释放适配器分配的存储，报告后经 CRT 正常返回对应失败状态，跳过 Ink 调用，已登记的全局清理仍走同一退出服务。用空串、有效非 ASCII 参数、孤立 `FF` 字节或未配对的 UTF-16 代理项做入口测试，核对 `main` 的调用次数、参数顺序、部分构造清理和退出状态。无参签名不生成这段转换。

### arch-codegen-reloc-model

**目标重定位模型与后端配置** `[DONE]`

在构建图中向依赖传递最终产物的重定位要求。单包请求使用本次目标与产物用途。`Default` 在 Linux 和 macOS 上选 PIC，Windows COFF 使用目标默认模型。对多个产物共用的包，按全部用途核对实际模型，确保动态库依赖和启动桩满足平台要求。显式模型无法满足要求时按[目标能力诊断](#arch-codegen-diagnostics)拒绝，不能静默改写。独立链接和[受控装载](../toolchain/driver/linker.md#arch-driver-managed-loader)按[配套记录](../inkmeta/schema.md#arch-inkmeta-machine-compat)检查已发射的依赖，核对失败时指明不兼容的产物。

`BackendEmitter::prepare` 在探测可复用的后端产物前按[生效目标](../sema/session.md#arch-sema-target)建立目标机，AOT 由 `Target`（含 `abiEnvironment()`）构建 LLVM 三元组，启动桩沿用相同配置。创建目标机时核对生效的 ABI 环境、`abiFlags()`、`cpu()` 和 `machineFeatures()`，并核验[逐步浮点精度](emit.md#浮点精度)。纯前端、仅语义分析及离线契约核验不建立目标机。后端无法实现配置时返回 [`INK-G0001`](#arch-codegen-diagnostics) 诊断，不发布不匹配的清单。`buildKey()` 以[代码复用键](../inkmeta/schema.md#arch-inkmeta-reuse)所需的规范形式导出实际传给 LLVM 的优化级别、[调试等级](../toolchain/ecosystem/debug.md#arch-ecosystem-debug)、重定位与代码模型、后端版本、CPU 和特性。不得在发射时重新读取宿主环境覆盖已核验的配置。

### arch-codegen-package-archive

**配套目标与单包发行归档** `[DONE]`

驱动在[同包复验](../inkmeta/schema.md#arch-inkmeta-reuse)前确定 `inkmeta::CompanionArtifactKind ArtifactKind`，将其传给 `canReuseCodeArtifact` 和 `emitPackageMetadata`。正式构建中仅[工作区的预编译发行路径](../toolchain/workspace/scheduler.md#arch-workspace-prebuilt)注入 `BuildCompanionArchive`。两种生成方式如下。

| 请求 | 本代配套产物 | 构建方式 |
| --- | --- | --- |
| 未注入回调，含随后还要做[最终静态归档](../toolchain/driver/linker.md#配套目标和静态归档)的普通编译 | `ObjectFile` | 直接交付本包的 AOT 目标 |
| 注入回调 | `StaticLibrary` | 回调将本次发射的目标作为归档的唯一成员。依赖包保留在[清单依赖边](../inkmeta/schema.md#arch-inkmeta-dependency-edges)中 |

1. 在 `Publication.codeArtifactPath()` 同目录创建本次独占的临时路径，调用 `Backend.emitAotObjectFile(LlvmMod, ObjectPath, RequiredCompilerSupport)`。按实际[辅助引用](emit.md#目标辅助库)补做[同名组核验](#arch-codegen-link-symbols)。归档分支再将已关闭的目标和另一临时输出路径传给回调，失败时交付回调返回的诊断。
2. 将选中的目标或归档关闭后，以无异常 `std::error_code` 接口或 Windows `MoveFileExW` 原子替换至本代预留路径。目标文件写出或最终替换失败报 [`INK-G0003`](#arch-codegen-diagnostics)。所有路径清理临时文件，失败废弃未提交代。由[发布协议](../inkmeta/schema.md#arch-inkmeta-publication)对最终文件生成清单，保留本包成员的机器特性和辅助需求。

验收时对同一包依次请求普通目标、单包归档和普通目标，核对种类、路径与文件摘要，检查两次切换都未误命中。另测归档器失败时没有切换清单，旧代仍可消费。

### arch-codegen-outputs

**中间输出与结果所有权** `[DONE]`

- 驱动按[阶段计划](../toolchain/driver/inkc.md#arch-driver-emit-plan)提供输出接收器和目标临时路径。仅在需要前端或语义中间结果时传入非空 `IntermediateOutputs`。解析时依次调用前三个回调，封口成功后在会话、展开树和 HIR 仍有效时调用 `onChecked`。回调只处理所选种类，借用不得逸出。任一回调失败即停止。重试前调用 `discardAttempt()`，撤销本轮所有暂存输出，避免重复写入。
- 在建立模块时向发射器传入 `DebugInfo`。优化验证完成后调用 `Backend.emitIntermediateFiles`，按需从同一模块写出文本 IR 和位码。汇编发射使用独立克隆，按 `AssemblySupport` 补做[同名核验](#arch-codegen-link-symbols)。无汇编输出时该列表为空，不能用它代替目标文件的实际辅助引用。后端输出 I/O 失败走 [`INK-G0003`](#arch-codegen-diagnostics)。接收器非空或 `BackendOutputs` 有请求时，单凭缓存对象不能交付全部结果，必须运行所需阶段。
- 若提供 `AcquirePublicationPermit`，在交付缓存命中或调用 `emitPackageMetadata` 前将实际挂载的注册表交给[工作区调度器](../toolchain/workspace/scheduler.md#arch-workspace-rebuild)。取得的许可持续到命中交付或清单切换结束。先核对取消信号。没有取消时，空许可表示本轮过时，放弃未发布代和暂存输出，丢弃本轮诊断，返回 `Succeeded = false`、`NeedsReschedule = true`。重试与依赖回退前须释放许可。
- [工作区取消](../toolchain/workspace/scheduler.md#arch-workspace-cancellation)使用 `PackageBuildOptions::Cancel` 贯穿包请求和语义会话。进入回退或重排前、取得许可和交付结果时都检查同一令牌。即使没有调度器或直接命中缓存，也不能跳过取消检查。已取消时清空暂存交付，结果只置 `Cancelled`，不置 `Succeeded`、`ReusedIncrementalCache` 或 `NeedsReschedule`。已获许可的提交按调度器规定收尾。包请求的 `Cancelled` 只描述该次处理结果。批次交付另按[公共退出规则](../toolchain/diagnostics.md#arch-toolchain-cli-common)合并已提交的失败与取消，不让末次取消抹掉先前已交付的错误。
- 发布或命中后，`PublishedPackage` 指向此次核验的存储。真实清单路径、构建代、配套产物路径与摘要取自 `artifactPath()`、`buildUuid()` 与 `companionArtifacts()`。先释放驱动及会话，清除注册表的会话绑定，再把拥有该存储和依赖闭包的注册表移入 `PinnedPackages`，租约延续到交付与链接完成。[受控装载](../toolchain/driver/linker.md#arch-driver-managed-loader)另行移交长期租约。失败或仅输出中间结果时不交付注册表。

### arch-codegen-dependency-fallback

**依赖清单与源码回退** `[DONE]`

1. 调用方从包解析结果提供本次依赖闭包的 `Dependencies`。驱动按规范包名和清单路径建立双向索引，同一输入可重复引用，拒绝包名或路径存在歧义的映射。同一输入按[直接依赖规则](../inkmeta/schema.md#arch-inkmeta-dependency-edges)合并 `IsDirect`，每项调用 [`loadAndRegisterPackage(ExpectedPackageName, InkMetaPath, IsDirect)`](../inkmeta/schema.md#arch-inkmeta-reuse)，再对全图调用 `wireAndVerifyAllDependencies()`。在打开文件前就持有预期身份。懒读失败时按 `ModuleLoadError.ArtifactPath` 取回对应项，转发引用出错时使用实际出错记录所属清单。
2. 先按[元数据 I/O 分流](../inkmeta/format.md#arch-inkmeta-diagnostics)排除不能靠重建恢复的错误。依赖文件缺失、坏头、包名不符或[预检与懒读](../inkmeta/schema.md#arch-inkmeta-reuse)失败时，仅对[求解结果](../toolchain/workspace/manifest.md#arch-workspace-variant-discovery)允许从源码重建的输入，在能定位且配置了 `DependencySourceFallback` 时，用输入项构造 `FailedDependency` 请求[合并重建](../toolchain/workspace/scheduler.md#arch-workspace-rebuild)。不得依据文件名、损坏内容或当前消费包猜包名。同包增量候选失败直接排除该代，使用本包源码，不调用依赖回调。
3. 重试前释放原驱动、会话及未提交产物，丢弃该轮缓冲诊断。依赖重建时，仅用回调返回路径更新本次输入副本的 `InkMetaPath`，保留 `IsDirect`，重新核对本次装配依据的请求与生效权限，若原输入不再成立则交回装配方重新求解，不继承过期许可。即使路径相同也创建新注册表并重新核验完整依赖图，包括反向依赖方所要求的构建代。仅排除同包候选而保留原注册表时，先调用 `clearAllSessionBindings()`。从第 1 步重新创建会话，不在失败的查询栈中换包。按 `FailedDependency` 记录已重试输入。相同输入再次失败或依赖图无进展时停止重试。无法回退时提交原错误，回调失败则连同原依赖位置报告回调诊断。发布写入失败独立处理，不触发此回退。

验收时将预期包 `a` 映射到 `cache/42.inkmeta`，依次测试缺失、截断、清单宣称为 `b`、传递依赖懒读失败和回调再次返回坏文件。检查回调包名、重挂载结果和最终诊断次数。

### arch-codegen-link-symbols

**发射与程序链接前的外部符号核验** `[DONE]`

本包在可达性、链接属性和 ABI 分类确定后、创建 LLVM 符号壳之前，根据实际外链计划核验已知最终符号。发布时沿用同一份计划，不能根据 LLVM 自动改名后的结果反推原始名称。最终链接前，`ProgramLinkVerifier` 从所有参与包的[固定快照](../inkmeta/schema.md#arch-inkmeta-link)重建相同分组。两处均按 [`ffi-link-symbol`](../../semantic/09-layout-and-ffi.md#ffi-link-symbol) 检查。

| 输入 | 最终名称与比较依据 |
| --- | --- |
| 显式导入、导出 | 使用 `RuntimeSymbol.MangledSymbolNameStr` 的平台修饰结果，排除 [LLVM 字面量前缀](abi.md#arch-codegen-abi)，不二次修饰。 |
| 生成的外链定义 | 使用 `GeneratedLinkSymbol.FinalSymbolNameStr`。AOT 按目标对象格式对 LLVM 全局名应用与实际发射相同的修饰，包含平台可能添加的前缀。 |
| [Ink 固定运行时入口](emit.md#aot-运行时入口) | 按目标 C ABI 取得最终名称与物理契约。该项表示入口要求及默认提供者，不能将其按一份额外的强定义计数。 |
| [目标辅助入口](emit.md#目标辅助库) | 取目标辅助入口表的全名和物理契约。辅助引用本身不计为提供者。 |

先按完整身份消除同一声明的重复路径。对同名组中的显式声明，从 `FfiDirection`、`SymbolKind`、`SymbolTypeRef`、`IsReadonly` 还原[包内检查](../sema/emission.md#arch-sema-link-symbols)的 `FfiSymbolSignature`，调用同一 `FfiSymbolConflictChecker::checkGroup`。跨文件先还原完整键，不能比较文件内引用号或以段属性代替声明只读性。 对 COFF 导入再合并[提供者绑定](../inkmeta/schema.md#arch-inkmeta-native-imports)。该检查独立于语言签名。

**COFF 导入地址的物理引用**。按[已选绑定](emit.md#arch-codegen-coff-dll)从 DLL 导入的目标最终名派生对象格式实际使用的地址符号。以最终名字节登记其导入槽角色、所指入口或数据的身份及提供者。合并同一绑定的重复引用。若同一物理名另被普通定义或要求不同角色的引用占用，按本节同名冲突处理。发布和跨包核验均从相同绑定恢复这些引用，不按前缀保留整组语言名称。用 x64 的 DLL 导入 `count` 与另一包普通定义 `__imp_count` 验证冲突，再改为静态提供验证不会产生该槽。

再按[生成定义记录](../inkmeta/schema.md#arch-inkmeta-link)的身份与角色检查同名提供者，复用[目标 ABI 分类](abi.md#目标-abi-分类结果)核验种类及物理契约。`AllocatorBridge` 须对应 `PackageManifest.GlobalAllocatorRef` 所指的已核验声明，两项方向各有一份且均满足运行时契约。默认分配器归档成员仅在没有桥接时满足该要求。`InternalLinkage` 的启动桩不占用外链名，但它引用的退出登记入口仍纳入核验。原生库实际实现不参与 Ink 记录比较。

取得[辅助引用](emit.md#目标辅助库)后按[固定入口的同名规则](../../semantic/09-layout-and-ffi.md#ffi-link-symbol)补查。包内沿用建壳前的分组。跨包从[配套产物记录](../inkmeta/schema.md#arch-inkmeta-link)取得各包实际需求。启动桩发射成功后若有新增需求，由[链接驱动](../toolchain/driver/linker.md#严格链接执行时序)将其交给同一核验器，在原固定闭包上复核。

包内冲突报 [`INK-G0005`](#arch-codegen-diagnostics) 并停止发射。跨包冲突返回 `ProgramLinkConflict`，固定契约一方由目标、入口名及签名定位。

验收覆盖 ELF、Mach-O 及 Windows x86-32 的最终名字节。分别用错误签名、同名数据、签名相同的普通导出占用堆入口，另测用户导出与兄弟包隐藏外链的删除入口同名。检查在相应阶段拒绝，再验证默认分配器、合法成对桥接以及仅前缀相同的无冲突声明均通过。

#### 目标文件内的本地名字

先固定外链名。每个目标文件分别维护 LLVM 全局名集合和实际目标符号字节集合，预占上表在本文件中的定义与引用，包括固定入口、跨包引用、上述导入地址符号和[目标辅助入口表](emit.md#目标辅助库)中的候选名。此处预占只影响本地名字分配。两套名字均按实际发射路径计算，计入字面量前缀、目标修饰及本地标签前缀各自的作用。

按候选名、完整稳定实体键和合成角色的规范字节序排列本地定义，包含内部函数、数据和启动桩。重复合成项按稳定发射计划中的序号区分。依次尝试候选名，冲突时从 1 起试加 `.local.N`，取两套名字都空闲的首项并同时登记。用实体到 `GlobalValue` 的映射连接全部调用、取址、初值、表项和 `llvm.used`，调试链接名沿用分配结果。优化后对新增或改名的本地项复核并按同一规则避让。该映射不改[修饰器](../sema/types.md#arch-sema-mangler)的身份或外链记录，不为本地撞名报外链冲突。

在 ELF 中同时发射本地 `@example` 和显式 `@"\01example"`，再占用 `example.local.1`。颠倒输入顺序后，目标文件中本地定义仍为 `example.local.2`，两处取址各自指向正确实体。另测 Mach-O 平台前缀与启动桩引用重名。

---

### arch-codegen-diagnostics

**代码生成诊断域注册（`INK-G`）** `[DONE]`

本模块规划在 [`core::DiagnosticDomain`](../../../src/include/ink/core/diagnostic/diagnostic.h) 启用 `CodeGen = 0x07`（文本前缀 `"INK-G"`，编码 `Number = (0x07U << 24) | DecimalCode`，并同步在 `DiagnosticArgumentName` 增补 `Path` 字段）。`BackendEmitter` 与 `AotProgramInitSynthesizer` 的全部后端与文件写出失败均经 `core::DiagnosticEngine` 统一报告，严禁混用裸 `std::string` 错误输出或 C++ 异常：

| 诊断码 | Hex 编号 | 枚举名（`DiagnosticKind`） | 分类（`DiagnosticClass`） | 格式模板与参数 | 触发场景 |
| --- | --- | --- | --- | --- | --- |
| `INK-G0001` | `0x07000001U` | `CodeGenTargetInitFailed` | `User` | `unsupported target configuration for '{Context}': {Description}` | 无法解析目标、创建目标机、满足[浮点精度](emit.md#浮点精度)或实现[所需 ABI](../sema/driver.md#arch-sema-target-failure) |
| `INK-G0002` | `0x07000002U` | `CodeGenMiddleEndOptFailed` | `InternalCompilerError` | `LLVM module verification or optimization pass pipeline failed: {Description}` | 编译器生成的 LLVM IR 未通过 `verifyModule` 或优化管线内部构建失败（注册于 `diagnostic_ice.def`） |
| `INK-G0003` | `0x07000003U` | `CodeGenArtifactWriteFailed` | `User` | `failed to emit code artifact '{Path}': {Description}` | 无法打开或写出后端中间产物或 AOT 目标文件 |
| `INK-G0004` | `0x07000004U` | `CodeGenInitStubFailed` | `User` | `failed to synthesize AOT startup init stub '{Path}': {Description}` | `AotProgramInitSynthesizer` 写出启动目标文件 I/O 失败。`#[init]` 依赖环在[计划调度](../sema/emission.md#arch-sema-init-order)时另报 [`INK-S0965`](../sema/diagnostics.md#编译期求值反射与封口-ink-s0900) |
| `INK-G0005` | `0x07000005U` | `CodeGenProgramLinkConflict` | `User` | `link conflict for '{Context}': {Description}` | 发射或链接前核对失败。`Context` 为共享实体或最终符号，`Description` 包含双方的来源及冲突项。源码或生成实体给出包、模块和位置，固定入口给出目标契约 |

## CLI 工具链驱动对接边界

CLI 按[请求配置](../sema/session.md#arch-sema-config)和[目标解析](../toolchain/driver/inkc.md#arch-driver-target-sysroot)组装 `PackageBuildOptions`。[阶段计划](../toolchain/driver/inkc.md#arch-driver-emit-plan)决定何时调用[链接驱动](../toolchain/driver/linker.md#arch-driver-linker)。

`INK-G0001` 与 `INK-G0005` 映射为编译错误，`INK-G0003` 与 `INK-G0004` 映射为 I/O 失败，`INK-G0002` 属于内部错误。输出与退出码由[公共 CLI 契约](../toolchain/diagnostics.md#arch-toolchain-cli-common)统一规定。
