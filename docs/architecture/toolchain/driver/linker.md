# `ink-link` 程序级核验、启动桩合成与原生链接驱动

- **源码路径**：`src/include/ink/toolchain/driver/program_linker.h`、`src/lib/toolchain/driver/`、`src/tools/ink-link/`、`src/tools/ink-lld-worker/`、`src/include/ink/toolchain/loader/`、`src/lib/toolchain/loader/`

---

### arch-driver-linker

**程序级链接编排（`ProgramLinker`）与原生链接器调用（`NativeLinkerInvoker`）** `[DONE]`

`ink-link` 和 `ProgramLinker` 先核验各包 `.inkmeta`，再把配套目标交给原生链接器。独立工具供 CMake、Bazel、Ninja 等构建系统调用，驱动库供 `inkc` 与 [`ink`](../workspace/scheduler.md#arch-workspace-scheduler) 复用。

首版对 [`basic-runtime-loading`](../../../semantic/01-basic-concepts.md#basic-runtime-loading) 的初始闭包提供两种互斥的交付方式。`exe` 静态链接闭包所需的 Ink 代码，或由原生宿主使用一个将闭包与运行时封装在一起的独立 `dylib`。导出边界见 [`ffi-library-boundary`](../../../semantic/09-layout-and-ffi.md#ffi-library-boundary)。受控追加安排在二期，走[进程级装载器](#arch-driver-managed-loader)。

## 命令行语法与参数表

> 公共选项（`-h`/`--help`、`-V`/`--version`、`-v`/`--verbose`、`@<FILE>`、`--error-format`、`--color`）与退出码见 [公共 CLI 契约](../diagnostics.md#arch-toolchain-cli-common)；目标三元组与代码生成选项（`--target`、`--target-cpu`、`--target-feature`、`--abi-env`、`--abi-flag`、`-O`、`-g`、`--debug-info`、`--reloc-model`、`--code-model`、`--sysroot`）沿用 [`arch-driver-target-sysroot`](inkc.md#arch-driver-target-sysroot) 与 [`arch-driver-inkc`](inkc.md#arch-driver-inkc)。

```text
ink-link [OPTIONS] --meta <PKG>=<PATH.inkmeta>... [-o <OUTPUT>]
```

| 参数 | 说明 |
| --- | --- |
| `--meta <PKG>=<PATH.inkmeta>` | 可重复，提供完整传递依赖闭包。未给任何输入、选项缺值见[参数诊断](../diagnostics.md#驱动与链接诊断码表-ink-d)，闭包核对见[挂载步骤](#严格链接执行时序) |
| `--kind <exe\|dylib\|staticlib>` | 链接产物种类（默认 `exe`）。`staticlib` 仅打包目标文件为 `.a`/`.lib`，不合成可执行启动桩 |
| `-o <PATH>` | 最终产物输出路径（`--verify-only` 时可省略） |
| `--runtime-lib <PATH>` | 显式指定 `ink::runtime` 静态库（省略时由 `SysrootLocator` 定位） |
| `--native-toolchain <PATH>` | 沿用 [`inkc` 的原生工具链选项](inkc.md#arch-driver-inkc)，只读核验和归档不触发平台预检 |
| `--linker <lld\|system\|PATH>` | 默认用[内建 LLD](#arch-driver-lld-isolation)，需根 CMake 启用 `INK_ENABLE_LLD` 并安装 `ink-lld-worker`。`system` 使用目标配置选定的原生链接器（如 `link.exe`、`ld`、`ld64`、`cc`），`PATH` 指定可执行文件。缺失报 [`INK-D0009`](../diagnostics.md#驱动与链接诊断码表-ink-d) |
| `--object <FILE>` | 附加外部原生目标文件（如 C/C++/汇编 `.o`/`.obj`） |
| `-L <DIR>` / `-l <KIND=>NAME` | 附加原生库搜索路径与原生库 |
| `--link-arg <ARG>` / `-Wl,<ARG>` | 将原始参数传给底层原生链接器，目标路径受[产物选项核验](../ecosystem/debug.md#arch-ecosystem-debug-delivery)约束 |
| `--strip` / `--gc-sections` / `--no-gc-sections` | 控制[符号剥离](../ecosystem/debug.md#arch-ecosystem-debug-delivery)与未引用段回收（启动桩已标记 `llvm.used`，不受 `--gc-sections` 误删） |
| `--verify-only` | 只执行[只读核验](#严格链接执行时序)，与 `--keep-init-stub`、`--emit-startup-plan` 互斥 |
| `--keep-init-stub <PATH>` | 将合成的启动桩 `.o`/`.obj` 保留至指定路径供审计 |
| `--emit-startup-plan <PATH>` | 以可读文本或 JSON 导出三阶段 `ProgramStartupPlan`（用于排查 `#[init]` 优先级与动态全局初始化序） |

## 严格链接执行时序

`ProgramLinker::linkProgram` 在单个 [`inkmeta::PackageStoreRegistry`](../../inkmeta/schema.md#arch-inkmeta-reuse) 的生命周期内按下列顺序执行，确保从核验到原生链接器落盘期间全部参与包的[发布代读租约](../../inkmeta/schema.md#arch-inkmeta-publication)持续有效：

1. **挂载并固定发布代**。内嵌调用优先使用[包编译结果](../../codegen/driver.md#arch-codegen-outputs)已固定的完整注册表，直接核对参与包与代集合，禁止再按可切换路径打开。独立调用按 `--meta` 清单逐个调用 `Registry.loadAndRegisterPackage(PkgName, Path)` 并调用 `Registry.wireAndVerifyAllDependencies()`。对两种入口均按[容器必需特性](../../inkmeta/format.md#必需特性登记)和[兼容性复验](../../inkmeta/schema.md#arch-inkmeta-reuse)核验含[表布局版本](../../../semantic/09-layout-and-ffi.md#layout-pointer-abi)的实际输入。传递缺项、包名或构建代不符归[依赖核验](../../inkmeta/schema.md#加载与依赖复验)。以上及后续读取遇到 `MetaError` 按[元数据诊断映射](../../inkmeta/format.md#arch-inkmeta-diagnostics)停止链接。
2. **程序级核验**。`exe` 先从各固定快照读取 [`hasProgramEntryAdapter()`](../../inkmeta/schema.md#arch-inkmeta-link)。恰有一个提供包时以其为可执行根包，缺失或多个提供包报 [`INK-D0011`](../diagnostics.md#驱动与链接诊断码表-ink-d)，按规范包名顺序分别列出参与包或冲突的提供包。独立链接须包含按 [`--crate-type=bin`](inkc.md#arch-driver-inkc) 发布的根包，不能靠 `--object` 或原生库补出 Ink 入口。随后三种产物均调用 [`inkmeta::ProgramLinkVerifier::verify(Registry, Target)`](../../inkmeta/schema.md#arch-inkmeta-link)，含[配套机器码兼容性](../../inkmeta/schema.md#arch-inkmeta-machine-compat)。需要位置无关代码的映像另核对[重定位条件](../../codegen/driver.md#arch-codegen-reloc-model)。`ProgramLinkConflict` 原样经 [`INK-G0005`](../../codegen/driver.md#arch-codegen-diagnostics) 报告（并可用 [`SymbolDemangler`](../inspect/demangle.md#arch-inspect-demangle) 在附加笔记中呈现可读符号名）。
3. **只读启动核验**。仅 `exe` 与 `dylib` 从固定存储调用 [`readStartupManifest()`](../../inkmeta/schema.md#arch-inkmeta-module-init)，将全体输入交给 [`InitHookScheduler::scheduleProgramStartup`](../../sema/emission.md#arch-sema-init-order)，保留同一份 `ProgramStartupPlan`。`staticlib` 无启动计划。
4. **统一返回点**。三种 `Kind` 在此检查 `VerifyOnly`，通过即返回。此路径允许省略 `-o`，不查找原生链接器或运行时库，不创建临时输出，不生成计划文件、启动桩或归档。与只读模式冲突的写出请求以及向 `staticlib` 请求启动产物，均在参数阶段报 [`INK-D0001`](../diagnostics.md#驱动与链接诊断码表-ink-d)。
5. **选择调用器**。从 `OuterDelivery` 或空计划建立本次[交付计划](inkc.md#交付路径核验)，登记固定代和附加目标。`staticlib` 单独创建归档器，先核验输出路径，再将[归档成员](#配套目标和静态归档)交给 `createStaticArchive`，成功后直接进入交付步骤。`exe` 与 `dylib` 使用本轮 [`NativeToolchainResolver`](../ecosystem/debug.md#arch-ecosystem-native-inputs) 的预检结果创建调用器。内嵌调用已传入 `PreparedToolchain` 时核对目标、用途和链接器，未传时按 `NativeToolchainPath` 解析一次。
6. **生成启动桩**。按需暂存 `--emit-startup-plan`，用同一计划、[已解析目标](inkc.md#arch-driver-target-sysroot)和代码生成选项调用 [`emitProgramInitStub`](../../codegen/driver.md#arch-codegen-driver)。若启动桩返回新增需求，调用 [`ProgramLinkVerifier::verify(Registry, Target, RequiredCompilerSupport)`](../../inkmeta/schema.md#arch-inkmeta-link)，在原注册表上连同全部启动桩需求补做[同名契约核验](../../codegen/driver.md#arch-codegen-link-symbols)。
7. **组装原生命令**。按[目标辅助库](../../codegen/emit.md#目标辅助库)合并各配套产物的 `RequiredCompilerSupport` 与启动桩需求，按[与打包方共用的相对路径](../ecosystem/debug.md#arch-ecosystem-sysroot-delivery)从[目标 Sysroot](inkc.md#arch-driver-target-sysroot)定位提供库，将核实过的路径写入 `NativeLinkCommand::CompilerSupportLibraries`。缺少必需库或入口时报 [`INK-D0005`](../diagnostics.md#驱动与链接诊断码表-ink-d)。按 [COFF 跨 DLL 边界](../../codegen/emit.md#arch-codegen-coff-dll)从全闭包的 [`CompanionArtifactDesc::NativeImports`](../../inkmeta/schema.md#arch-inkmeta-native-imports) 收取静态库与导入库名。仅为 DLL 从已核验的 `RuntimeSymbol` 填充 `CoffExports` 和 `IsData`。按[调试交付规则](../ecosystem/debug.md#arch-ecosystem-debug-delivery)填入等级和路径。在交给 `invokeLink` 前按[静态库回引规则](#arch-driver-native-rescan)确定分组计划。将本轮实际使用的库、CRT 及需交付的文件补入[交付计划](inkc.md#交付路径核验)，核验后再调用链接器。内嵌调用沿用 `PreparedSysroot` 持有的[目标租约](../ecosystem/debug.md#arch-ecosystem-sysroot-delivery)。
8. **原生链接**。`invokeLink` 依次放置平台前置 CRT、顶层启动桩目标、全部包配套输入、`--object`、`ink::runtime` 静态库、原生库（含导入库）、编译器辅助库及平台后置 CRT。默认分配器的归档规则见[桥接发射](../../codegen/emit.md#核心降低规则)。调用失败时将截获的诊断附入 [`INK-D0010`](../diagnostics.md#驱动与链接诊断码表-ink-d)，启用反修饰时附注 Ink 符号名。
9. **交付**。所有写出先使用父进程为本请求建立的临时目录。父进程等待调用完成，核对产物完整性及[调试标识](../ecosystem/debug.md#arch-ecosystem-debug-delivery)，按[交付路径核验](inkc.md#交付路径核验)复核本批计划，将需要保留的启动计划、`--keep-init-stub` 和独立符号文件交付到各自路径，最后在输出所在文件系统原子替换最终映像或归档。`ProgramLinkResult::EmittedArtifacts` 只列成功交付的最终路径。只读核验和取消均不交付路径。失败时不覆盖原主产物，清理本次未提交的文件。交付写入失败报 [`INK-D0007`](../diagnostics.md#驱动与链接诊断码表-ink-d)。

父进程在启动调用器前及原子提交前按[工作区取消边界](../workspace/scheduler.md#arch-workspace-cancellation)检查 `ProgramLinkRequest::Cancel`。取消时回收在途子进程，释放本次租约，在 `ProgramLinkResult::Status` 中返回 `LinkStatus::Cancelled`。因取消而终止的子进程不报告为链接器崩溃。

## 内建 LLD 的并发边界

仓库固定的 LLD 版本只支持每个进程同时使用一个[链接上下文](../../../../src/third_party/llvm/lld/include/lld/Common/CommonLinkerContext.h)。在[承载进程](#arch-driver-lld-isolation)或组件测试进程内，所有 `EmbeddedLldInvoker` 实例共用一把互斥锁，覆盖全部目标格式。调用器在进入 LLD 前加锁，成功或发生可恢复的链接错误时，均在收集本次诊断、清理链接上下文后解锁。

这把锁只保护本进程的 LLD 上下文。包编译、程序级核验、启动桩生成、独立归档和外部链接器调用不持有这把锁。

使用 [`lldMain`](../../../../src/third_party/llvm/lld/include/lld/Common/Driver.h) 时，在锁内核对承载进程仍可用，调用返回后仍在锁内先检查 `canRunAgain`，再判定返回码。若为假，立即用 [`lld::exitLld`](../../../../src/third_party/llvm/lld/include/lld/Common/ErrorHandler.h) 以失败状态终止承载进程，禁止已排队或后续请求再次进入该进程的 LLD。[清理失败](../../../../src/third_party/llvm/lld/Common/DriverDispatcher.cpp)也可能返回 `{0, false}`。在隔离进程中分别注入零和非零返回码的不可重入结果，核对进程终止与排队请求的进入次数。

### arch-driver-lld-isolation

**内建 LLD 与 LLVM 发射的共享状态隔离** `[DONE]`

[COFF](../../../../src/third_party/llvm/lld/COFF/Driver.cpp) 和 [ELF](../../../../src/third_party/llvm/lld/ELF/Driver.cpp) 链接都可能[重置全局命令行选项](../../../../src/third_party/llvm/llvm/lib/Support/CommandLine.cpp)。例如，包 A 链接时重置 `enable-ipra`，包 B 的[目标发射](../../../../src/third_party/llvm/llvm/lib/CodeGen/TargetPassConfig.cpp)可能同时读取该选项。即使两次链接互斥，透传的 LLVM 选项也可能影响后续发射。

`--linker lld` 对每次实际链接启动一个新 `ink-lld-worker`。该内部程序与驱动同版安装，链接仓库固定的 LLD 库，只执行一次 `EmbeddedLldInvoker` 调用。不同承载进程允许并行，父进程不调用 LLD。排队任务和后续请求都不复用已启动的进程。

父进程的 `LldWorkerInvoker` 传入由 [`NativeLinkCommand`](#核心类与核心接口) 生成的目标格式、完整参数和暂存路径。子进程不重开清单或重新解析工具链。可重入时通过专用通道传回带长度的完整结果，含 `retCode`、`canRunAgain` 和捕获的诊断。父进程只有在收到完整的 `{0, true}` 结果且子进程正常以零退出时才继续[交付](#严格链接执行时序)。将可恢复的链接报错、承载进程异常退出和结果缺失或截断分别写明，交给同一驱动诊断通道。不得用临时文件存在或单独的零退出码判断成功。

在组件测试中同进程依次执行成功、可恢复失败、成功，检查[上下文互斥与清理](#内建-lld-的并发边界)。实际驱动另测进程异常和结果截断，确认原产物及其他任务不受影响。分别让 A 链接与 B 的包发射、启动桩发射同时就绪，核对进程与共享状态访问区间。再仅向 A 传入改变 `enable-ipra` 的链接器选项，确认它实际生效，随后以相同输入和配置独立发射 B，对照干净进程的选项和生成结果。成功与可恢复失败各测一次。

## 配套目标和静态归档

从固定代的 [`companionArtifacts()`](../../inkmeta/schema.md#arch-inkmeta-reuse) 取得已核验的路径、种类和摘要，按规范包名及包内记录顺序收集，同一包同一代的同一条记录只消费一次。将清单相对路径按该清单的目录解析为已核验的绝对路径，连同包名、构建代和记录序号装入 `LinkArtifact`。

- 最终链接时，`ObjectFile` 作为普通顶层目标。`StaticLibrary` 按目标链接器逐库强制纳入全部成员，GNU 兼容链接器用局部 `--whole-archive` 并恢复之前的状态，COFF 用 `/WHOLEARCHIVE:<path>`，Mach-O 用 `-force_load <path>`。不得扩大到运行时库和用户原生库。无法保证该语义时报告链接失败。
- 生成静态库时，保留独立目标，将配套归档按成员顺序展开成目标文件，校验目标格式，排除原归档索引并重建索引。成员身份包括所属包、产物和成员序号，同名成员不得相互覆盖。连同 `--object` 交给归档器，不嵌套归档，不加入启动桩或运行时库。

分别准备不含可执行根包的库清单、一个可执行根包和两个可执行根包三组输入。每组以相同的 `--meta` 分别执行 `--verify-only` 和实际链接，核对两条路径的入口诊断一致。成功时用两个用户参数和返回值 `7` 对照[入口示例](../../../semantic/01-basic-concepts.md#basic-program-entry)，并核对启动动作和退出清理各一次。另按[宿主入口适配器](../../codegen/driver.md#宿主入口适配器)用空参数和非 BMP 字符核对顺序，分别注入非法 UTF-8 字节和宽字符孤立代理，核对参数序号、程序进入次数、启动失败状态及已登记的清理。

用有效的 B 清单要求 A 的指定代，依次漏掉 A、传入同名异代、将 A 指向其他包。对比独立链接及其只读模式、[`verify-link`](../inspect/meta.md#子命令与参数表)和内嵌注册表核验，均在启动检查前得到 `INK-M0003`。另在独立命令中分别省略全部 `--meta` 和只写选项名，按[参数诊断](../diagnostics.md#驱动与链接诊断码表-ink-d)区分。

验收用仅由启动桩引用的归档成员，分别检查 GNU ld、LLD 和再归档结果。三种输出均以 `--verify-only` 省略 `-o` 测试，断言所有输出及调用器计数为零。

[用户原生库](../workspace/scheduler.md#arch-workspace-native-inputs)另测静态回引。顶层只需要 A 的 `a`，`a` 需要 B 的 `b`，按 B、A 输入。在已验证能分组重扫的单向扫描器和具有等效能力的 LLD 上核对提取成员及结果。另加已提供 `b` 的目标，检查不替换它。再按 B、A、C 排列，C 在首轮已提供 `b` 时不得抢先重扫 B 改变结果。关闭重扫能力，先核对失败提示，再显式输入 B、A、B，检查最后一项未被去重。

#### arch-driver-native-rescan

**用户静态库回引** `[DONE]`

工作区采用[原生库输入顺序](../workspace/scheduler.md#arch-workspace-native-inputs)，独立请求保留显式顺序及重复项。按实际原生命令的顺序分析首轮提取结果。若从用户静态归档提取的成员需要前面已越过的归档提供符号，而该符号尚无选定的提供者，则构成回引。对涉及的归档按原顺序再次按需提取，直至不再新增成员。保留每个显式重复项，不替换已经选定的提供者。同轮多个归档可解同一未决引用时，沿用该轮的输入顺序与目标链接规则。不得将此过程扩展为[强制纳入全部成员](#配套目标和静态归档)。

驱动按实际目标、链接器及版本确认调用器的能力。依据归档符号索引和成员的定义及未决引用模拟按需提取，定位回引，在 `NativeLinkCommand::RescanGroups` 记录相对 `NativeLibraries` 的有序下标组，遇到重叠依赖合并并保留原顺序。可用保持上述选取结果的局部分组参数（如 `--start-group`、`--end-group`）或等效的原生按需重扫。分组不能改变其他输入的位置、搜索选项的作用域或先前胜者，不把 DLL 导入库、动态库或运行时库当作用户静态归档。无等效能力且回引未解时，在[原生链接失败](#严格链接执行时序)中列出引用成员、未解符号及应在其后显式重复的归档。只读核验和生成归档不执行这一步。

### arch-driver-managed-load

**交给进程级装载器的批次** `[DONE]`

受控装载从首批就使用[固定代的配套产物](#配套目标和静态归档)和对应的清单。按包保留可重定位的目标与归档成员，连同待绑定的符号、启动入口和辅助库需求交付装载器。首批为完整闭包，准备运行时及其退出登记服务。追加时引用已装载代，只为新增部分准备映射，复用首批的运行时和已选定的分配器。两批均保留可由装载器调用的启动入口，省去[普通最终链接的自动启动桩](../../codegen/driver.md#arch-codegen-driver)。

由[装载器](#arch-driver-managed-loader)掌握核验、重定位、启动和发布时机。测试时检查装入目标本身不会触发 Ink 启动动作。首版独立 `dylib` 已完成最终绑定和自动启动，无法据此补录首次执行记录，不能直接用作这里的首批或追加输入。

#### arch-driver-managed-loader

**进程级装载器的归属与跨批接口** `[DONE]`

[独立库 `ink::loader`](../README.md#工具链模块依赖-dag严格无环)由原生宿主调用。首个目标为 Linux x86-64，按[配套记录](../../inkmeta/schema.md#arch-inkmeta-machine-compat)检查 PIC，接收 ELF `ET_REL` 文件及其归档成员。按[固定版 JITLink](../../../../src/third_party/llvm/llvm/lib/ExecutionEngine/JITLink/ELF_x86_64.cpp) 解析重定位，覆盖取址、直接调用和经 PLT、GOT 引用的形式（含 `R_X86_64_64`、`R_X86_64_PC32`、`R_X86_64_PLT32`、`R_X86_64_GOTPCREL` 及其可松弛变体）。准备时拒绝不支持的目标、重定位及不能满足的寻址范围。后续先扩展 Windows x64 COFF，再扩展其他目标。

```cpp
namespace ink::loader
{
    struct SymbolKey
    {
            std::string FinalSymbolName;
    };

    struct LoadBatch
    {
            target::TargetContext Target;
            std::unique_ptr<inkmeta::PackageStoreRegistry> NewPackages;
            std::vector<std::string> NativeLibraries;
    };

    class ProcessLoader final
    {
        public:
            static std::expected<std::vector<SymbolKey>, core::Diagnostic> validate(const LoadBatch& Batch);
            std::expected<void, core::Diagnostic> loadInitial(LoadBatch&& Batch);
            std::expected<void, core::Diagnostic> append(LoadBatch&& Batch);
            std::optional<std::uintptr_t> lookup(SymbolKey Key) const;
            std::expected<void, core::Diagnostic> shutdown();
    };
} // namespace ink::loader
```

1. **接管**。各 `ProcessLoader` 实例共享一份[进程运行环境](../../../semantic/01-basic-concepts.md#basic-runtime-loading)控制块。`loadInitial`、`append` 和 `shutdown` 经同一变更门禁串行进入，取得变更权后才读取基线并校验状态。在控制块中记录当前变更和回调作用域，在进入可能等待的步骤前拒绝启动期间的重入变更，由相应接口返回错误。执行用户代码时不持有查询所需的锁。`validate` 独立检查目标与重定位并返回符号名，不装入代码、不执行启动项，也不发布地址。宿主无法执行的目标只可走这条检查路径。`loadInitial` 从空环境接收[首批输入](#arch-driver-managed-load)，`append` 只向已提交的同一目标环境增加输入。`NewPackages` 按所有权移交本次新增包及其依赖的固定注册表与[读租约](../../inkmeta/schema.md#arch-inkmeta-publication)，不复用仅借到 `linkProgram` 返回的 `PinnedPackages`。`NativeLibraries` 提供运行时、辅助库和外部入口，按[分配器桥接](../../codegen/emit.md#核心降低规则)选择归档成员，追加时保留原提供者。
2. **准备**。创建本批私有注册表，按[注册表继承](../../inkmeta/schema.md#arch-inkmeta-link)合并已提交代和 `NewPackages`。按[容器特性](../../inkmeta/format.md#必需特性登记)与[表布局兼容条件](../../inkmeta/schema.md#arch-inkmeta-reuse)核验各固定输入。执行[联合核验、共享绑定选择与调度输入投影](../../sema/emission.md#arch-sema-loaded-state)。在 JITLink 的链接图中把重复定义及其内部引用统一指向已选绑定，禁止自动运行构造入口。暂存区持有新映射、运行库引用及待提交记录，准备失败时一并释放。
3. **启动和提交**。按[调度计划](../../sema/emission.md#arch-sema-loaded-state)显式启动。成功后才将注册表、绑定、映射和执行记录作为不可变快照在同一同步边界发布。读者按[发布同步关系](../../../semantic/01-basic-concepts.md#basic-memory-model)取得快照并保活至此次查询结束。启动中的回查仍读取上次提交，首批尚未发布时可见集合为空。`lookup` 以[平台最终名](../../codegen/driver.md#arch-codegen-link-symbols)查询已发布入口，未发布返回空。启动失败遵循 [`basic-runtime-loading`](../../../semantic/01-basic-concepts.md#basic-runtime-loading)，不可恢复的失败不从批次接口返回。
4. **正常退出**。把控制块与首批使用的[进程退出服务](../../codegen/emit.md#aot-运行时入口)关联。宿主满足[退出前静止条件](../../../semantic/01-basic-concepts.md#basic-runtime-loading)后发起关闭。`lookup` 返回的裸地址本身不持有快照。正常进程退出的宿主入口与显式 `shutdown` 使用同一关闭流程。排空中的重入先交退出服务判定，不等待调用者自身持有的变更权。关闭后不再受理新查询，等在途读者离开后请求该服务排空。排空期间保活所有映射和登记目标，完成后解除服务与映射的关联，最后释放快照和租约。重复关闭不再进入原映射。退出不提供单批卸载。

分别验证旧代读取和动作筛选。首批 B 启动成功即释放原驱动和调用方的编译结果，再切换磁盘清单并追加依赖旧代的 C，复验旧代绑定。注入未支持的重定位，检查未发布的符号无法查询、准备失败后可重试。另从同一首批条件分别执行两例。

- B 使用默认分配器，C 引入唯一的显式全局分配器。按 [`mem-new-delete`](../../../semantic/03-memory-and-ownership.md#mem-new-delete) 检查在重定位前拒绝替换，原分配器仍可用。
- 让[实例装饰器](../../../semantic/08-comptime-and-metaprog.md#meta-instantiation-output)为 `G[i32]` 和 `G[u8]` 分别生成优先级 0 和 −1 的钩子。B 已执行前者。C 重用前一实例，首次请求旧定义模块的后一实例，并有本批动态初始化。按 [`basic-init-order`](../../../semantic/01-basic-concepts.md#basic-init-order) 核对旧钩子不重跑，新钩子只执行一次且早于本批动态初始化。
- 两个实例并发追加同一钩子，暂停首个请求的启动。钩子回查已发布入口和待发布入口，并尝试重入追加。核对无死锁、无半批可见、第二笔变更不沿用旧基线、钩子只执行一次。
- 保持一个入口使用者和一次在途查询，分步放行后再退出。分别验证只经进程退出、显式关闭两次后正常返回、多个批次交错登记。核对[清理顺序](../../../semantic/01-basic-concepts.md#basic-global-init)与执行次数，晚到的退出回调不进入已释放映射。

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

    enum class LinkStatus
    {
        Succeeded,
        Cancelled,
    };

    struct ProgramLinkResult
    {
            LinkStatus Status;
            std::vector<std::string> EmittedArtifacts;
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
            std::optional<ResolvedSysroot> PreparedSysroot;
            DeliveryPlan OuterDelivery;
            codegen::DebugInfoLevel DebugInfo = codegen::DebugInfoLevel::None;
            codegen::CodeGenOptLevel OptLevel = codegen::CodeGenOptLevel::Default;
            codegen::RelocModelKind RelocModel = codegen::RelocModelKind::Default;
            codegen::CodeModelKind CodeModel = codegen::CodeModelKind::Small;
            std::string ExplicitSysroot;
            std::optional<std::string> NativeToolchainPath;
            std::optional<ResolvedNativeToolchain> PreparedToolchain;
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
            core::CancellationToken Cancel;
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

    struct CoffExport
    {
            std::string FinalSymbolName;
            bool IsData = false;
    };

    struct NativeLinkCommand
    {
            target::TargetContext Target = target::TargetContext::native();
            LinkOutputKind Kind = LinkOutputKind::Executable;
            ResolvedNativeToolchain Toolchain;
            std::vector<LinkArtifact> PackageArtifacts;
            std::string InitStubObjectFile; // 仅 Executable / DynamicLibrary 非空，须作为顶层输入传给链接器
            std::vector<std::string> ExtraObjectFiles;
            std::string RuntimeStaticLibPath;
            std::vector<std::string> CompilerSupportLibraries;
            std::vector<CoffExport> CoffExports;
            std::vector<std::string> NativeSearchDirs;
            std::vector<std::string> NativeLibraries;
            std::vector<std::vector<std::size_t>> RescanGroups;
            std::vector<std::string> ExtraLinkerArgs;
            std::string OutputPath; // 暂存映像
            codegen::DebugInfoLevel DebugInfo = codegen::DebugInfoLevel::None;
            std::optional<std::string> StagedSymbolPath;
            std::optional<std::string> FinalSymbolFileName;
            bool StripSymbols = false;
            bool GcSections = true;
    };

    class NativeLinkerInvoker
    {
        public:
            virtual ~NativeLinkerInvoker() = default;
            virtual std::expected<LinkStatus, core::Diagnostic> invokeLink(const NativeLinkCommand& Command, core::CancellationToken Cancel) = 0;
            virtual std::expected<void, core::Diagnostic> createStaticArchive(const target::TargetContext& Target, std::span<const LinkArtifact> PackageArtifacts, std::span<const std::string> ExtraObjects, std::string_view OutputArchivePath) = 0;
    };

    // LldWorkerInvoker 调用内部进程，SubprocessLinkerInvoker 调用外部链接器。
    class DefaultLinkerInvokerFactory final
    {
        public:
            static std::expected<std::unique_ptr<NativeLinkerInvoker>, core::Diagnostic> create(std::string_view LinkerChoice, const ResolvedNativeToolchain& Toolchain);
            static std::expected<std::unique_ptr<NativeLinkerInvoker>, core::Diagnostic> createArchiver(const target::TargetContext& Target);
    };

    class ProgramLinker final
    {
        public:
            explicit ProgramLinker(core::DiagnosticEngine& Diagnostics);

            static std::expected<ProgramLinkRequest, core::Diagnostic> parseArguments(std::span<const std::string_view> Args);
            std::expected<ProgramLinkResult, core::Diagnostic> linkProgram(const ProgramLinkRequest& Request);

        private:
            core::DiagnosticEngine& Diagnostics;
    };
} // namespace ink::driver
```
