# `ink::codegen` 目标发射与包级编译驱动

- **源码路径**：`src/include/ink/codegen/backend_emitter.h`、`src/include/ink/codegen/package_compiler.h`、`src/lib/codegen/`

---

### arch-codegen-driver

**目标发射与包级编译驱动（`BackendEmitter` 与 `PackageCompiler`）** `[DONE]`

`PackageCompiler` 是单个包从源码加载到同时产出 `.inkmeta` 与后端代码产物的顶层协调类，`AotProgramInitSynthesizer` 负责在 AOT 最终链接阶段跨全部参与包合成统一的 `#[init]` 启动入口：

1. **建立包环境**。从 `Options.DependencyResourceRoots` 构造 [`inkmeta::PackageStoreRegistry`](../inkmeta/schema.md#arch-inkmeta-reuse)，构造 `sema::SemaContext Context(Frontend)`。将 `Options.PackageName`、`Options.PackageSemVer`、`Options.PackageRootDir` 和 `Options.DependencyResourceRoots.PackageNameToDirectory` 写入 `SessionOptions` 副本的对应字段，再以[已规范化的目标](../sema/session.md#arch-sema-target)构造 `sema::SemaSession Session(Context, Options.Target, SessionOptions)`。
2. **解析源码与核验依赖**。`parsePackageSources` 将 `Options.Target` 注入 `PreprocOptions` 副本，以同一预处理环境处理本包源码并调用 `Session.setPreprocEnvDigest(Environment.computeDigest())`，原样传递[可选摘要](../frontend/preprocessor.md#arch-frontend-preprocessor)。构造 `BackendEmitter`（要求根 [`CMakeLists.txt`](README.md#构建系统与前序模块前置接口约定) 已编入对应 LLVM 目标后端）并保存 `BackendKey = Backend.buildKey()`。`loadDependencyPackages` 按[依赖与复用校验](../inkmeta/schema.md#arch-inkmeta-reuse)预检、挂载依赖包。若 `OutputInkMetaPath` 存在同包增量候选，另在隔离的注册表中核验该代。`verifyTargetAndPreprocCompatibility(Store, true)` 返回 `false` 时走源码路径。仅在整包语义复验通过且 `canReuseCodeArtifact(Store, BackendKey)` 返回 `true` 时保留该代并跳过第 3–5 步。`MetaError` 走元数据错误处理（若配置了 `Options.DependencySourceFallback` 则可从依赖包源码重建后再挂载）。
3. **生成并封口**。构造 [`sema::SemaDriver Driver(Session)`](../sema/driver.md#arch-sema-driver)，调用 `Driver.compilePackage(PackageModules)`。零错误时，发射器与序列化器消费同一个 `SemaCompileOutput` 中的[封口结果](../sema/emission.md#arch-sema-emission)，含延迟分支可能引用的依赖。两者均借用 `*Driver.services().Mangler`，须在 `Driver` 析构前完成。
4. **原子发射本代目标文件**。按[发布协议](../inkmeta/schema.md#arch-inkmeta-publication)调用 `inkmeta::PackagePublication::begin(Options.OutputInkMetaPath, Options.OutputCodeArtifactPath)`。成功后以 `GlobalDataEmitter` 与 `FunctionEmitter` 建立 `llvm::Module`，由 `Backend` 优化并调用 `Backend.emitAotObjectFile(LlvmMod, Publication.codeArtifactPath())`（同目录唯一临时文件写出、关闭落盘后再经无异常 `std::error_code` / Windows `MoveFileExW` 原子替换至目标路径，失败清理临时文件并报 `INK-G0003`）。`Publication` 指成功结果持有的对象。`OutputCodeArtifactPath` 仅为命名基准，不能作为覆盖写入的路径。[InkVM 的能力边界](README.md#arch-codegen)单独列出（发射失败报 `INK-G0006`）。
5. **发布包**。构造 `inkmeta::InkMetaSerializer Serializer(Session, CompileOutput, *Driver.services().Mangler)`，调用 `Serializer.emitPackageMetadata(Options.PackageName, PackageModules, Publication, BackendKey)`，发布成功才报告本代构建成功。离开构建流程按 `Driver`、`Session`、`StoreRegistry` 的相对顺序释放借用。若[懒解码错误允许源码重建](../inkmeta/schema.md#arch-inkmeta-reuse)，则先销毁驱动与会话，对留用的注册表调用 `clearAllSessionBindings()`，排除失败候选并经 `Options.DependencySourceFallback`（若涉及依赖包）改用新会话走源码路径。
6. **校验、合成三阶段启动桩并链接整个程序**。最终链接驱动为本包与所有参与包固定同一组发布代，在启动桩合成、链接器合并与重定位前调用 [`inkmeta::ProgramLinkVerifier::verify(ParticipatingPackages, Target)`](../inkmeta/schema.md#arch-inkmeta-link)。`MetaError` 走[元数据诊断](../inkmeta/format.md#arch-inkmeta-diagnostics)（[`INK-M0001`–`INK-M0003`](../inkmeta/format.md#arch-inkmeta-diagnostics)），`ProgramLinkConflict` 将 `Context` 与 `Description` 原样传给 [`INK-G0005`](#arch-codegen-diagnostics)，均停止链接。校验成功后，`AotProgramInitSynthesizer` 经无会话依赖的 [`PackageMetadataStore::readStartupManifest()`](../inkmeta/schema.md#arch-inkmeta-reuse) 读取全部参与包的 `StartupInitHook`、`ModuleDynamicGlobalInit` 与 `ModuleImportEdge`（遇损坏或缺失记录同样经 `INK-M0001`–`INK-M0003` 终止），调用 [`InitHookScheduler::scheduleProgramStartup`](../sema/emission.md#arch-sema-init-order) 产出 `ProgramStartupPlan`，并原子写出包含单一 **`InternalLinkage`** 入口函数 `__ink_run_all_init_hooks()`（使用内部链接杜绝 ELF DSO 间符号抢占）的独立目标文件：依次调用全部 `NegativeInitHooks`（`priority < 0`）→ 全部 `ModuleDynamicGlobalInits`（SCC 缩点拓扑序 + 循环 SCC 内 UTF-8 规范路径字典序）→ 全部 `NonNegativeInitHooks`（`priority >= 0`），同时向 LLVM `llvm.global_ctors` 写入 `{ i32 65535, ptr @__ink_run_all_init_hooks, ptr null }`（对应 ELF `.init_array`、Windows MSVC COFF `.CRT$XCU`、MinGW COFF `.ctors`、Mach-O `__DATA,__mod_init_func` / PIE `__DATA_CONST,__mod_init_func`）并列入 `llvm.used`（防止链接器 `--gc-sections` / `/OPT:REF` 裁去启动桩）。**最终链接与运行时库契约**：① 该启动桩 `.o` / `.obj` 必须直接作为顶层目标文件传入最终链接命令（严禁未加 `--whole-archive` / `/WHOLEARCHIVE` / `-force_load` 打包进 `.a` / `.lib` 静态归档，以免链接器因无显式符号引用而静默丢弃）；② 最终链接命令顺序传入所有参与包的配套目标文件（来自固定注册表，至链接结束保持各代有效）、启动桩目标文件与 `ink::runtime` 静态库（其中默认 `__ink_heap_alloc`/`__ink_heap_free` 置于独立归档成员以兼容用户 `#[globalAllocator]` 强符号覆写）。

```cpp
namespace ink::codegen
{
    // ink::codegen 自有配置枚举，隔离公开头与 LLVM 内部头依赖（BackendEmitter 实现内部再映射到 llvm::CodeGenOptLevel / Reloc::Model / CodeModel::Model）。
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

    // 当依赖包 .inkmeta 损坏且调用方拥有该依赖源码时，由驱动回调源码重建并返回新生成的 .inkmeta 路径。
    using DependencySourceFallbackFn = std::function<std::expected<std::string, core::Diagnostic>(std::string_view PackageName)>;

    struct PackageBuildOptions
    {
            std::string PackageName;
            std::string PackageSemVer = "0.1.0";
            std::string PackageRootDir;
            std::vector<std::string> SourceFilePaths;
            std::vector<std::string> DependencyInkMetaPaths;
            inkmeta::PackageResourceRootMap DependencyResourceRoots;
            DependencySourceFallbackFn DependencySourceFallback;
            // 目标解析见 sema/session.md#arch-sema-target。
            target::TargetContext Target = target::TargetContext::native();
            frontend::preprocessor::PreprocessorStandardOptions PreprocOptions;
            sema::SemaSessionOptions SessionOptions;
            CodeGenOptLevel OptLevel = CodeGenOptLevel::Default;
            RelocModelKind RelocModel = RelocModelKind::Default;
            CodeModelKind CodeModel = CodeModelKind::Small;
            std::string OutputInkMetaPath;
            std::string OutputCodeArtifactPath;
    };

    struct PackageBuildResult
    {
            bool Succeeded = false;
            std::unique_ptr<vm::MachineModule> InMemoryVmModule;
    };

    class BackendEmitter final
    {
        public:
            BackendEmitter(const target::TargetContext& Target, CodeGenOptLevel OptLevel, RelocModelKind RelocModel, CodeModelKind CodeModel, core::DiagnosticEngine& Diagnostics);
            inkmeta::BackendBuildKey buildKey() const;

            // 可恢复失败经 Diagnostics 报告（INK-G0001 / INK-G0003 / INK-G0006）并返回 false；IR 验证或中端优化管线内部失败经 reportICE<INK-G0002> 直接终止进程。
            bool runMiddleEndOptimizations(llvm::Module& LlvmMod);
            bool emitAotObjectFile(llvm::Module& LlvmMod, std::string_view OutputObjectPath);
            // InkVM 现状记录详见 codegen/README.md；不支持特性或发射失败报告 INK-G0006 并返回 false。
            bool emitInkVmModule(llvm::Module& LlvmMod, std::unique_ptr<vm::MachineModule>& OutModule);

        private:
            const target::TargetContext& Target;
            CodeGenOptLevel OptLevel = CodeGenOptLevel::Default;
            RelocModelKind RelocModel = RelocModelKind::Default;
            CodeModelKind CodeModel = CodeModelKind::Small;
            core::DiagnosticEngine& Diagnostics;
    };

    class PackageCompiler final
    {
        public:
            // 从可改写静态 core::ConfigManager（见 sema/session.md#arch-sema-config）读取当前生效资源上限。
            explicit PackageCompiler(frontend::FrontendContext& Frontend);

            PackageBuildResult compilePackage(const PackageBuildOptions& Options);

        private:
            bool parsePackageSources(const PackageBuildOptions& Options, sema::SemaSession& Session, std::vector<frontend::parser::ParsedUnit>& OutParsedUnits, std::vector<sema::ModuleId>& OutPackageModules);
            bool loadDependencyPackages(const PackageBuildOptions& Options, inkmeta::PackageStoreRegistry& StoreRegistry, sema::SemaSession& Session);
            bool emitLlvmIrForPackage(sema::SemaSession& Session, const sema::SemaCompileOutput& CompileOutput, const sema::SymbolMangler& Mangler, llvm::Module& OutLlvmModule);

            frontend::FrontendContext& Frontend;
    };

    // AOT 最终链接阶段：汇聚所有参与包的 .inkmeta 启动清单（#[init] 钩子、模块动态全局初始化入口与模块依赖边），合成挂入平台启动构造节与 llvm.used 的内部链接 __ink_run_all_init_hooks() 目标文件。
    class AotProgramInitSynthesizer final
    {
        public:
            explicit AotProgramInitSynthesizer(core::DiagnosticEngine& Diagnostics);

            bool emitProgramInitStub(inkmeta::PackageStoreRegistry& ParticipatingPackages, const target::TargetContext& Target, CodeGenOptLevel OptLevel, RelocModelKind RelocModel, CodeModelKind CodeModel, std::string_view OutputObjectPath);

        private:
            core::DiagnosticEngine& Diagnostics;
    };
} // namespace ink::codegen
```

`BackendEmitter` 由 `Target`（含 `abiEnvironment()`）构建 LLVM 三元组，启动桩沿用相同配置。`buildKey()` 以[代码复用键](../inkmeta/schema.md#arch-inkmeta-reuse)所需的规范形式导出实际传给 LLVM 的优化级别、重定位与代码模型、后端版本、CPU 和特性。不得在发射时重新读取宿主环境覆盖已核验的配置。

---

### arch-codegen-diagnostics

**代码生成诊断域注册（`INK-G`）** `[DONE]`

本模块规划在 [`core::DiagnosticDomain`](../../../src/include/ink/core/diagnostic/diagnostic.h) 启用 `CodeGen = 0x07`（文本前缀 `"INK-G"`，编码 `Number = (0x07U << 24) | DecimalCode`，并同步在 `DiagnosticArgumentName` 增补 `Path` 字段）。`BackendEmitter` 与 `AotProgramInitSynthesizer` 的全部后端与文件写出失败均经 `core::DiagnosticEngine` 统一报告，严禁混用裸 `std::string` 错误输出或 C++ 异常：

| 诊断码 | Hex 编号 | 枚举名（`DiagnosticKind`） | 分类（`DiagnosticClass`） | 格式模板与参数 | 触发场景 |
| --- | --- | --- | --- | --- | --- |
| `INK-G0001` | `0x07000001U` | `CodeGenTargetInitFailed` | `User` | `failed to initialize LLVM target machine for '{Context}': {Description}` | 无法为当前 `TargetContext` 解析目标三元组或创建 `llvm::TargetMachine` |
| `INK-G0002` | `0x07000002U` | `CodeGenMiddleEndOptFailed` | `InternalCompilerError` | `LLVM module verification or optimization pass pipeline failed: {Description}` | 编译器生成的 LLVM IR 未通过 `verifyModule` 或优化管线内部构建失败（注册于 `diagnostic_ice.def`） |
| `INK-G0003` | `0x07000003U` | `CodeGenArtifactWriteFailed` | `User` | `failed to emit code artifact '{Path}': {Description}` | 无法打开/写出 `.o` / `.obj` 目标文件（CLI 映射为 I/O 退出码 `2`） |
| `INK-G0004` | `0x07000004U` | `CodeGenInitStubFailed` | `User` | `failed to synthesize AOT startup init stub '{Path}': {Description}` | `AotProgramInitSynthesizer` 写出启动目标文件 I/O 失败（CLI 映射为 I/O 退出码 `2`；`#[init]` 依赖环则报语义错误 `INK-S0965` 对应退出码 `1`） |
| `INK-G0005` | `0x07000005U` | `CodeGenProgramLinkConflict` | `User` | `link conflict for '{Context}': {Description}` | 链接前核对失败。`Context` 为共享实体或最终外部符号，`Description` 包含两方的包、模块、来源位置及冲突项 |
| `INK-G0006` | `0x07000006U` | `CodeGenInkVmEmitFailed` | `User` | `failed to emit InkVM module for '{Context}': {Description}` | `BackendEmitter::emitInkVmModule` 遇到现行 InkVM 后端未支持特性或目标发射失败（CLI 映射为编译诊断退出码 `1`） |

## CLI 工具链驱动对接边界

命令行前端（[`docs/command-line.md`](../../command-line.md)，当前 `inkc` 仅接入词法阶段，后续逐步对接完整编译管线）与库级 `PackageCompiler` / `AotProgramInitSynthesizer` 的边界约定如下：

1. **配置与构建参数映射**：CLI 负责解析命令行参数与环境变量，通过 [`core::ConfigManager`](../sema/session.md#arch-sema-config) 的运行期改写接口写入生效的资源上限配置，随后组装 `PackageBuildOptions`（含内嵌 `TargetContext::backend()` 的 `Target`、`PreprocessorStandardOptions` 与 `SemaSessionOptions`）。
2. **输出、日志与退出码**：依据[仓库协作规范](../../../AGENTS.md)，各命令行工具自行初始化绑定至 stdout / stderr 的 `spdlog` logger 与 sink，将 `core::DiagnosticEngine` 格式化结果写至 stderr，并严格沿用 [`command-line.md`](../../command-line.md#退出码) 的退出码语义：`0` 成功；`1` 编译诊断错误（含 `INK-G0001`、`INK-G0005`、`INK-G0006` 与 [`INK-S0965`](../sema/diagnostics.md#编译期求值反射与封口-ink-s0900)）；`2` 参数或文件 I/O 失败（CLI 显式将 `INK-G0003` / `INK-G0004` 映射至退出码 `2`）；内部编译器错误（含 `INK-G0002`）由 `core::DiagnosticEngine::reportICE` 直接终止进程。
