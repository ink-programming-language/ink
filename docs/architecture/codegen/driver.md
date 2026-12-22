# `ink::codegen` 目标发射与包级编译驱动

- **源码路径**：`src/include/ink/codegen/backend_emitter.h`、`src/include/ink/codegen/package_compiler.h`、`src/lib/codegen/`

---

### arch-codegen-driver

**目标发射与包级编译驱动（`BackendEmitter` 与 `PackageCompiler`）** `[DONE]`

`PackageCompiler` 协调单个包的构建、发布与整包复用（第 1–5 步）。第 6 步由最终链接驱动执行。 只请求中间产物时按[阶段计划](../toolchain/driver/inkc.md#arch-driver-emit-plan)截断。

1. **建立包环境**。`Options.Target` 是依照[目标接口](../sema/session.md#arch-sema-target)完成规范化的唯一目标输入。调用方按[请求快照](../sema/session.md#arch-sema-config)建立前端上下文。从 `Options.DependencyResourceRoots` 构造 [`inkmeta::PackageStoreRegistry`](../inkmeta/schema.md#arch-inkmeta-reuse)，构造 `sema::SemaContext Context(Frontend, Options.Limits)`。将 `Options.PackageName`、`Options.PackageSemVer`、`Options.PackageRootDir` 和 `Options.DependencyResourceRoots.PackageNameToDirectory` 写入 `SessionOptions` 副本的对应字段，再构造 `sema::SemaSession Session(Context, Options.Target, SessionOptions)`。
2. **解析源码与核验依赖**。`parsePackageSources` 将 `Options.Target` 和其 `enabledFeatures()` 分别注入 `PreprocOptions` 副本的目标与 `TargetFeatures`，以同一预处理环境处理本包源码并调用 `Session.setPreprocEnvDigest(Environment.computeDigest())`，原样传递[可选摘要](../frontend/preprocessor.md#arch-frontend-preprocessor)。构造 `BackendEmitter`（要求根 [`CMakeLists.txt`](README.md#构建系统与前序模块前置接口约定) 已编入对应 LLVM 目标后端）并保存 `BackendKey = Backend.buildKey()`。`loadDependencyPackages` 按[启动模式](../sema/driver.md#arch-sema-bootstrap-timing)选取依赖并执行[挂载与回退](#arch-codegen-dependency-fallback)。仅当 `EnableIncremental`、`PublishPackage` 均为真且[输出计划](#arch-codegen-outputs)允许复用时，才探测 `OutputInkMetaPath` 的同包增量候选。若存在候选，在隔离注册表内以 `Options.PackageName` 核验该代。构造 `InkMetaDependencyVerifier` 时，`CurrentDependencies` 使用已挂载的[本次依赖注册表](../inkmeta/schema.md#arch-inkmeta-dependency-edges)，不借用候选表。`verifyTargetAndPreprocCompatibility(Store, true)` 返回 `false` 时走源码路径。仅在[整包语义与产物复验](../inkmeta/schema.md#arch-inkmeta-reuse)通过后才调用 [`restoreSemanticWarnings(Store)`](../inkmeta/schema.md#arch-inkmeta-warnings)。结果缺失则放弃命中，解码错误走[回退](#arch-codegen-dependency-fallback)。命中后保留已核验的注册表与该代读租约，依次经 `DiagnosticEngine::report` 交付恢复的告警，跳过第 3–5 步。仅在本轮无错误且所需输出齐备时成功。禁用增量时同时跳过本包查询恢复，保留依赖核验与新代发布。
3. **生成并封口**。构造 [`sema::SemaDriver Driver(Session)`](../sema/driver.md#arch-sema-driver)，调用 `Driver.compilePackage(PackageModules)`。先按[取消协议](../sema/query.md#arch-sema-query-cancellation)处理 `CompileOutput.Cancelled`。未取消时检查 [`CompileOutput.LoadFailure`](../sema/driver.md#arch-sema-load-failure)，存在时将原始错误连同 `ArtifactPath` 交给[回退流程](#arch-codegen-dependency-fallback)，禁止继续封口或按普通编译错误返回。随后检查 [`CompileOutput.TargetFailure`](../sema/driver.md#arch-sema-target-failure)，存在时在 `Source` 与 `Span` 所指位置用目标配置和 `Description` 报 [`INK-G0001`](#arch-codegen-diagnostics)，不触发依赖重建，不发射或发布。用本轮缓冲式 `DiagnosticConsumer` 收集这次调用中已提交的[本包语义告警](../inkmeta/schema.md#arch-inkmeta-warnings)作为 `CommittedWarnings`，按[回退规则](#arch-codegen-dependency-fallback)只向用户交付最终一轮诊断。仅当 `CompileOutput.Succeeded` 且无错误时，发射器与序列化器消费同一个 `SemaCompileOutput` 中的[封口结果](../sema/emission.md#arch-sema-emission)，含延迟分支可能引用的依赖。建壳前完成[本包最终符号核验](#arch-codegen-link-symbols)，并检查 [`CompactSymbols`](../sema/types.md#arch-sema-mangler)，若相邻两项同名且原始载荷不同，报 [`INK-G0005`](#arch-codegen-diagnostics) 并在建壳前停止。两者均借用 `*Driver.services().Mangler`，须在 `Driver` 析构前完成。
4. **发射本代产物**。需要发布时才按[发布协议](../inkmeta/schema.md#arch-inkmeta-publication)调用 `inkmeta::PackagePublication::begin(Options.OutputInkMetaPath, Options.OutputCodeArtifactPath)`。成功结果持有 `Publication`。驱动按[外链核验](#arch-codegen-link-symbols)取得 `std::vector<inkmeta::GeneratedLinkSymbol> GeneratedSymbols`，保存至发布结束。以 `GlobalDataEmitter` 与 `FunctionEmitter` 建立 `llvm::Module`，由 `Backend` 优化。先完成[后端中间输出](#arch-codegen-outputs)。`PublishPackage` 为假时至此返回，不创建发布代。否则调用 `Backend.emitAotObjectFile(LlvmMod, Publication.codeArtifactPath(), RequiredCompilerSupport)`，配套产物种类为 `ObjectFile`。从输出参数取得[目标辅助引用](emit.md#目标辅助库)，发布前补做[同名组核验](#arch-codegen-link-symbols)，失败时废弃本代。在产物同目录写唯一临时文件，落盘关闭后以无异常 `std::error_code` 接口或 Windows `MoveFileExW` 原子替换至本代预留路径。I/O 失败清理临时文件并报 [`INK-G0003`](#arch-codegen-diagnostics)。
5. **发布包**。构造 `inkmeta::InkMetaSerializer Serializer(Session, CompileOutput, *Driver.services().Mangler)`，调用 `Serializer.emitPackageMetadata(Options.PackageName, PackageModules, Publication, BackendKey, Options.PreprocOptions.Features, CommittedWarnings, GeneratedSymbols, RequiredCompilerSupport, StoreRegistry)`，取成功返回的存储交付[固定代结果](#arch-codegen-outputs)。发布与程序核验对配套产物共用[机器特性契约](../inkmeta/schema.md#arch-inkmeta-machine-compat)。失败按[回退规则](#arch-codegen-dependency-fallback)处理。
6. **程序核验与 AOT 最终链接**。执行次序、只读检查与归档规则由 [`ProgramLinker`](../toolchain/driver/linker.md#arch-driver-linker) 定义。启动桩发射器消费[初始闭包](../sema/emission.md#arch-sema-loaded-state)已核验的 `ProgramStartupPlan`，不重新打开清单或重新调度。它将计划原子写为独立目标文件，包含单一 **`InternalLinkage`** 入口函数（候选名 `__ink_run_all_init_hooks`，按[本地名规则](#目标文件内的本地名字)分配），避免 ELF DSO 间符号抢占。该入口按 `ProgramStartupPlan::StaticExits` 逐项发出 [`__ink_register_global_dtor`](emit.md#aot-运行时入口) 调用，实参为 `StorageSymbol` 的地址和 `DropSymbol` 对应入口，不执行静态对象的构造。随后按计划顺序调用各启动符号，同时向 LLVM `llvm.global_ctors` 写入引用实际入口的记录（无重名时为 `{ i32 65535, ptr @__ink_run_all_init_hooks, ptr null }`），对应 ELF `.init_array`、Windows MSVC COFF `.CRT$XCU`、MinGW COFF `.ctors`、Mach-O `__DATA,__mod_init_func` / PIE `__DATA_CONST,__mod_init_func`。将入口列入 `llvm.used`（防止链接器 `--gc-sections` / `/OPT:REF` 裁去启动桩）。[受控追加](../sema/emission.md#arch-sema-loaded-state)的产物只向装载器交付可调用的启动入口，不在 `llvm.global_ctors` 注册自动执行本批计划的桩。

```cpp
namespace ink::codegen
{
    // 以下四个枚举位于独立纯头目标 ink::codegen_options，不引入 LLVM 或发射器。
    enum class DebugInfoLevel : std::uint8_t
    {
        None,
        LineTables,
        Full,
    };

    enum class CodeGenOptLevel : std::uint8_t
    {
        None = 0,
        Less = 1,
        Default = 2,
        Aggressive = 3,
    };

    enum class RelocModelKind : std::uint8_t
    {
        Default = 0, // 按目标默认选择（Linux/macOS 默认 PIC，Win32/Win64 COFF 遵循目标默认而非强制 PIC）
        Static,
        Pic,
        DynamicNoPic,
    };

    enum class CodeModelKind : std::uint8_t
    {
        Tiny = 0,
        Small,
        Kernel,
        Medium,
        Large,
    };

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

    struct BackendOutputPaths
    {
            std::optional<std::string> LlvmIr;
            std::optional<std::string> Bitcode;
            std::optional<std::string> Assembly;
    };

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
            inkmeta::PackageResourceRootMap DependencyResourceRoots;
            DependencySourceFallbackFn DependencySourceFallback;
            AcquirePublicationPermitFn AcquirePublicationPermit; // 由调度器捕获包名与本次尝试身份
            // 目标解析见 sema/session.md#arch-sema-target。
            target::TargetContext Target = target::TargetContext::native();
            frontend::preprocessor::PreprocessorStandardOptions PreprocOptions;
            sema::SemaSessionOptions SessionOptions;
            sema::SemaConfigLimits Limits = sema::SemaConfigLimits::loadFromConfig();
            bool EnableIncremental = true;
            bool PublishPackage = true;
            PackageOutputSink* IntermediateOutputs = nullptr;
            BackendOutputPaths BackendOutputs;
            DebugInfoLevel DebugInfo = DebugInfoLevel::None;
            CodeGenOptLevel OptLevel = CodeGenOptLevel::Default;
            RelocModelKind RelocModel = RelocModelKind::Default;
            CodeModelKind CodeModel = CodeModelKind::Small;
            std::string OutputInkMetaPath;
            std::string OutputCodeArtifactPath;
    };

    struct PackageBuildResult
    {
            bool Succeeded = false;
            bool ReusedIncrementalCache = false;
            bool NeedsReschedule = false;
            std::unique_ptr<inkmeta::PackageStoreRegistry> PinnedPackages;
            const inkmeta::PackageMetadataStore* PublishedPackage = nullptr; // 借自 PinnedPackages
    };

    class BackendEmitter final
    {
        public:
            BackendEmitter(const target::TargetContext& Target, CodeGenOptLevel OptLevel, RelocModelKind RelocModel, CodeModelKind CodeModel, DebugInfoLevel DebugInfo, core::DiagnosticEngine& Diagnostics);
            inkmeta::BackendBuildKey buildKey() const;

            // 可恢复失败经 Diagnostics 报告（INK-G0001 / INK-G0003）并返回 false；IR 验证或中端优化管线内部失败经 reportICE<INK-G0002> 直接终止进程。
            bool runMiddleEndOptimizations(llvm::Module& LlvmMod);
            bool emitIntermediateFiles(const llvm::Module& Optimized, const BackendOutputPaths& Paths, std::vector<inkmeta::CompilerSupportRef>& AssemblySupport);
            bool emitAotObjectFile(llvm::Module& LlvmMod, std::string_view OutputObjectPath, std::vector<inkmeta::CompilerSupportRef>& RequiredCompilerSupport);

        private:
            const target::TargetContext& Target;
            CodeGenOptLevel OptLevel = CodeGenOptLevel::Default;
            RelocModelKind RelocModel = RelocModelKind::Default;
            CodeModelKind CodeModel = CodeModelKind::Small;
            DebugInfoLevel DebugInfo = DebugInfoLevel::None;
            core::DiagnosticEngine& Diagnostics;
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

`BackendEmitter` 按[生效目标](../sema/session.md#arch-sema-target)建立目标机，AOT 由 `Target`（含 `abiEnvironment()`）构建 LLVM 三元组，启动桩沿用相同配置。创建目标机时核对生效的 ABI 环境、`abiFlags()`、`cpu()` 和 `machineFeatures()`，并核验[逐步浮点精度](emit.md#浮点精度)。后端无法实现该配置时按 [`INK-G0001`](#arch-codegen-diagnostics) 退出，不发布不匹配的清单。`buildKey()` 以[代码复用键](../inkmeta/schema.md#arch-inkmeta-reuse)所需的规范形式导出实际传给 LLVM 的优化级别、[调试等级](../toolchain/ecosystem/debug.md#arch-ecosystem-debug)、重定位与代码模型、后端版本、CPU 和特性。不得在发射时重新读取宿主环境覆盖已核验的配置。

### arch-codegen-outputs

**中间输出与结果所有权**

- 驱动按[阶段计划](../toolchain/driver/inkc.md#arch-driver-emit-plan)提供输出接收器和目标临时路径。仅在需要前端或语义中间结果时传入非空 `IntermediateOutputs`。解析时依次调用前三个回调，封口成功后在会话、展开树和 HIR 仍有效时调用 `onChecked`。回调只处理所选种类，借用不得逸出。任一回调失败即停止。重试前调用 `discardAttempt()`，撤销本轮所有暂存输出，避免重复写入。
- 在建立模块时向发射器传入 `DebugInfo`。优化验证完成后调用 `Backend.emitIntermediateFiles`，按需从同一模块写出文本 IR 和位码。汇编发射使用独立克隆，按 `AssemblySupport` 补做[同名核验](#arch-codegen-link-symbols)。无汇编输出时该列表为空，不能用它代替目标文件的实际辅助引用。后端输出 I/O 失败走 [`INK-G0003`](#arch-codegen-diagnostics)。接收器非空或 `BackendOutputs` 有请求时，单凭缓存对象不能交付全部结果，必须运行所需阶段。
- 若提供 `AcquirePublicationPermit`，在交付缓存命中或调用 `emitPackageMetadata` 前将实际挂载的注册表交给[工作区调度器](../toolchain/workspace/scheduler.md#arch-workspace-rebuild)。取得的许可持续到命中交付或清单切换结束。空许可表示本轮过时，放弃未发布代和暂存输出，丢弃本轮诊断，返回 `Succeeded = false`、`NeedsReschedule = true`。重试与依赖回退前须释放许可。
- 发布或命中后，`PublishedPackage` 指向此次核验的存储。真实清单路径、构建代、配套产物路径与摘要取自 `artifactPath()`、`buildUuid()` 与 `companionArtifacts()`。先释放驱动及会话，清除注册表的会话绑定，再把拥有该存储和依赖闭包的注册表移入 `PinnedPackages`，租约延续到交付与链接完成。失败或仅输出中间结果时不交付注册表。

### arch-codegen-dependency-fallback

**依赖清单与源码回退**

1. 调用方从包解析结果提供本次依赖闭包的 `Dependencies`。驱动按规范包名和清单路径建立双向索引，同一输入可重复引用，拒绝包名或路径存在歧义的映射。同一输入按[直接依赖规则](../inkmeta/schema.md#arch-inkmeta-dependency-edges)合并 `IsDirect`，每项调用 [`loadAndRegisterPackage(ExpectedPackageName, InkMetaPath, IsDirect)`](../inkmeta/schema.md#arch-inkmeta-reuse)，再对全图调用 `wireAndVerifyAllDependencies()`。在打开文件前就持有预期身份。懒读失败时按 `ModuleLoadError.ArtifactPath` 取回对应项，转发引用出错时使用实际出错记录所属清单。
2. 依赖文件缺失、坏头、包名不符或[预检与懒读](../inkmeta/schema.md#arch-inkmeta-reuse)失败时，若能定位且配置了 `DependencySourceFallback`，用输入项构造 `FailedDependency` 请求[合并重建](../toolchain/workspace/scheduler.md#arch-workspace-rebuild)。不得依据文件名、损坏内容或当前消费包猜包名。同包增量候选失败直接排除该代，使用本包源码，不调用依赖回调。
3. 重试前释放原驱动、会话及未提交产物，丢弃该轮缓冲诊断。依赖重建时，仅用回调返回路径更新本次输入副本的 `InkMetaPath`，保留 `IsDirect`，即使路径相同也创建新注册表并重新核验完整依赖图，包括反向依赖方所要求的构建代。仅排除同包候选而保留原注册表时，先调用 `clearAllSessionBindings()`。从第 1 步重新创建会话，不在失败的查询栈中换包。按 `FailedDependency` 记录已重试输入。相同输入再次失败或依赖图无进展时停止重试。无法回退时提交原错误，回调失败则连同原依赖位置报告回调诊断。发布写入失败独立处理，不触发此回退。

验收时将预期包 `a` 映射到 `cache/42.inkmeta`，依次测试缺失、截断、清单宣称为 `b`、传递依赖懒读失败和回调再次返回坏文件。检查回调包名、重挂载结果和最终诊断次数。

### arch-codegen-link-symbols

**发射与程序链接前的外部符号核验**

本包在可达性、链接属性和 ABI 分类确定后、创建 LLVM 符号壳之前，根据实际外链计划核验已知最终符号。发布时沿用同一份计划，不能根据 LLVM 自动改名后的结果反推原始名称。最终链接前，`ProgramLinkVerifier` 从所有参与包的[固定快照](../inkmeta/schema.md#arch-inkmeta-link)重建相同分组。两处均按 [`ffi-link-symbol`](../../semantic/09-layout-and-ffi.md#ffi-link-symbol) 检查。

| 输入 | 最终名称与比较依据 |
| --- | --- |
| 显式导入、导出 | 使用 `RuntimeSymbol.MangledSymbolNameStr` 的平台修饰结果，排除 [LLVM 字面量前缀](abi.md#arch-codegen-abi)，不二次修饰。 |
| 生成的外链定义 | 使用 `GeneratedLinkSymbol.FinalSymbolNameStr`。AOT 按目标对象格式对 LLVM 全局名应用与实际发射相同的修饰，包含平台可能添加的前缀。 |
| [Ink 固定运行时入口](emit.md#aot-运行时入口) | 按目标 C ABI 取得最终名称与物理契约。该项表示入口要求及默认提供者，不能将其按一份额外的强定义计数。 |
| [目标辅助入口](emit.md#目标辅助库) | 取目标辅助入口表的全名和物理契约。辅助引用本身不计为提供者。 |

先按完整身份消除同一声明的重复路径。对同名组中的显式声明，从 `FfiDirection`、`SymbolKind`、`SymbolTypeRef`、`IsReadonly` 还原[包内检查](../sema/emission.md#arch-sema-link-symbols)的 `FfiSymbolSignature`，调用同一 `FfiSymbolConflictChecker::checkGroup`。跨文件先还原完整键，不能比较文件内引用号或以段属性代替声明只读性。

再按[生成定义记录](../inkmeta/schema.md#arch-inkmeta-link)的身份与角色检查同名提供者，复用[目标 ABI 分类](abi.md#目标-abi-分类结果)核验种类及物理契约。`AllocatorBridge` 须对应 `PackageManifest.GlobalAllocatorRef` 所指的已核验声明，两项方向各有一份且均满足运行时契约。默认分配器归档成员仅在没有桥接时满足该要求。`InternalLinkage` 的启动桩不占用外链名，但它引用的退出登记入口仍纳入核验。原生库实际实现不参与 Ink 记录比较。

取得[辅助引用](emit.md#目标辅助库)后按[固定入口的同名规则](../../semantic/09-layout-and-ffi.md#ffi-link-symbol)补查。包内沿用建壳前的分组。跨包从[配套产物记录](../inkmeta/schema.md#arch-inkmeta-link)取得各包实际需求。启动桩发射成功后若有新增需求，由[链接驱动](../toolchain/driver/linker.md#严格链接执行时序)将其交给同一核验器，在原固定闭包上复核。

包内冲突报 [`INK-G0005`](#arch-codegen-diagnostics) 并停止发射。跨包冲突返回 `ProgramLinkConflict`，固定契约一方由目标、入口名及签名定位。

验收覆盖 ELF、Mach-O 及 Windows x86-32 的最终名字节。分别用错误签名、同名数据、签名相同的普通导出占用堆入口，另测用户导出与兄弟包隐藏外链的删除入口同名。检查在相应阶段拒绝，再验证默认分配器、合法成对桥接以及仅前缀相同的无冲突声明均通过。

#### 目标文件内的本地名字

先固定外链名。每个目标文件分别维护 LLVM 全局名集合和实际目标符号字节集合，预占上表在本文件中的定义与引用，包括固定入口、跨包引用和[目标辅助入口表](emit.md#目标辅助库)中的候选名。此处预占只影响本地名字分配。两套名字均按实际发射路径计算，计入字面量前缀、目标修饰及本地标签前缀各自的作用。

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
