# 调试信息发射、调试器视图与 `inkup` 工具链管理

- **源码路径**：`src/include/ink/codegen/debug_info_emitter.h`（代码生成前置扩展）、`share/ink/debug/`（`ink_lldb.py`、`ink_gdb.py`、`ink.natvis`）、`src/include/ink/toolchain/manager/`、`src/lib/toolchain/manager/`、`src/tools/inkup/`

---

### arch-ecosystem-debug

**DWARF / CodeView 调试信息规划与调试器 Pretty-Printers** `[DONE]`

Ink 不另造独立操作系统调试器，而是通过“标准原生调试符号 + Ink ABI 视图脚本”无缝集成 LLDB、GDB 与 Visual Studio / WinDbg：

## 1. `ink::codegen::DebugInfoEmitter`（代码生成前置扩展）

读取 [`PackageBuildOptions.DebugInfo`](../../codegen/driver.md#arch-codegen-driver)，在 `FunctionEmitter` 与 `GlobalDataEmitter` 中经 LLVM `llvm::DIBuilder` 发射调试元数据：

- **目标格式自动选择**：ELF / Mach-O 目标发射 DWARF v5；Windows MSVC COFF 目标发射 CodeView（供 `lld-link`/`link.exe` 生成 `.pdb`）。
- **等级划分**：
  - `None`：不发射调试元数据；
  - `LineTables`：仅发射编译单元、子程序与指令行号表（供崩溃栈与采样剖析器定位，零类型调试体积开销）；
  - `Full`：完整发射所有具体类型、字段偏移、局部变量、参数、命名空间/模块路径及 `DeclOrigin` 源码位置（展开生成节点同时保留调用点内联链 `DILocation::InlinedAt`）。
- **[协程发射](../../codegen/emit.md#arch-codegen-async)**。为合成的轮询、取项和销毁入口保留所属函数的调试归属。用行表区分首次求值、等待恢复、元素交付、继续取项、取消清理和用户 `defer`，完整调试信息按挂起状态限定变量位置的有效区间，不把已移出槽或复用槽显示成原对象。
- **与优化护栏兼容**：调试元数据指令不改变 [无异常函数降低](../../codegen/emit.md#arch-codegen-functions) 的控制流与浮点收缩契约。

## 2. 调试器类型视图脚本（`share/ink/debug/`）

视图脚本严格遵循 [`layout-pointer-abi`](../../../semantic/09-layout-and-ffi.md#layout-pointer-abi) 的内存布局契约，不重复定义 ABI 位布局：

| Ink 运行期表示 | 视图脚本展示逻辑 |
| --- | --- |
| `string` | 读取双槽 `{data, taggedLen}`：提取最高位区分 `[static]`/`[heap]`，按低位字节长度解码 UTF-8 文本预览 |
| `slice[T]` / `mut_slice[T]` | 读取 `{data, count}` 并按连续元素展开视图（上限保护防大数组拖慢调试器） |
| `optional[T]` | 读取内部状态位，无值显示 `none`，有值直接展示内嵌载荷 |
| `*Interface` / `&Interface` | 空指针显示为空，不读取表。非空时展示数据地址，按[当前有效表](../../codegen/emit.md#有效表查找)选择描述符，依据[接口视图有效性](../../../semantic/06-oop-and-interfaces.md#iface-polymorphism)展示当前实现类型。视图已失效、缺少判定依据或所需内存不可读时标为不可用，不能用缓存表中的旧类型替代 |
| Ink ABI `func` | 展示 `vtable_ptr->invoker_fn` 反修饰名与闭包存储摘要 |
| `std` 集合（`List` / `Map` / `Set`） | 展开逻辑元素数量、容量与条目列表 |

用非类实现、空接口指针和派生类析构时保留的接口视图分别验收。对类在虚表回退前后各暂停一次，区分基类仍实现该接口和仅派生类实现两种结果。

### arch-ecosystem-debug-delivery

**原生链接与最终调试产物** `[DONE]`

[包级调试信息](#arch-ecosystem-debug)随目标文件交付。`staticlib` 原样保留成员，不生成独立符号文件。对 `exe` 与 `dylib`，[`ProgramLinker`](../driver/linker.md#严格链接执行时序) 将请求的 `DebugInfo` 同时传给启动桩和 `NativeLinkCommand`。链接无法补出依赖包未发射的行表或类型。`None` 不请求额外调试产物，也不隐含剥离。`LineTables` 和 `Full` 使用相同的交付方式，内容由每个输入实际携带的记录决定。

| 最终映像 | `LineTables` / `Full` 的交付与校验 |
| --- | --- |
| Windows MSVC COFF | 对 [LLD](../../../../src/third_party/llvm/lld/COFF/Driver.cpp) 与 `link.exe` 显式传 `/DEBUG:FULL`、`/PDB:<暂存路径>`，用 `/PDBALTPATH` 将映像中的名称指向最终 `<输出名>.<本次代号>.pdb`。核对映像与 PDB 的 GUID 和 Age |
| ELF | 保留映像内的 DWARF，不另生成符号文件 |
| Mach-O | 在启动桩、各目标及其租约仍有效时对链接结果运行 `dsymutil`，生成 `<输出名>.<本次代号>.dSYM`，逐架构核对 UUID |

独立符号文件放在映像同一目录，每次链接分配未占用的代号。`NativeLinkCommand` 分开传暂存路径和交付名，调试器不得依赖临时目录。按[交付顺序](../driver/linker.md#严格链接执行时序)发布。符号生成或匹配失败按 [`INK-D0010`](../diagnostics.md#驱动与链接诊断码表-ink-d) 处理。

档案中的 `strip` 只作用于最终映像。对最终映像，档案或命令行启用剥离时，生效的调试等级必须是 `None`。`ink-link --kind staticlib` 不接受显式 `--strip`。剥离时移除调试记录及可剥离符号，保留动态链接必需的导入导出。参数阶段检查展开后的透传选项，若与调试等级、剥离或产物路径冲突（如 `None` 配 `/DEBUG`、改写 `/PDB` 路径、`Full` 配 `-s`），连同互斥组合报 [`INK-D0001`](../diagnostics.md#驱动与链接诊断码表-ink-d)。

逐级比较内建与外部链接命令、交付目录和剥离结果。移走中间文件，在目标调试器检查断点、类型及混合等级的包。换入同名但标识不同的 PDB 或 dSYM，确认不会误判为匹配。

---

### arch-ecosystem-inkup

**`inkup` 多版本工具链与交叉编译 Sysroot 管理器** `[DONE]`

`inkup` 面向多版本工具链切换与开箱即用的交叉编译，目录默认位于 `$INK_HOME`（未设置时取宿主用户目录 `~/.ink`）：

```text
$INK_HOME/
├── settings.toml                          # 全局默认工具链
├── toolchains/<version>-<host_triple>/
│   ├── bin/{ink,inkc,ink-link,ink-meta,ink-lsp,ink-fmt,...}
│   ├── lib/ink/sysroot/<target_triple>/   # 与 SysrootLocator 约定完全一致
│   └── share/ink/debug/
└── overrides.toml                         # 目录级工具链绑定
```

## 命令行语法与参数表

> 公共选项见 [公共 CLI 契约](../diagnostics.md#arch-toolchain-cli-common)；执行失败统一报 [`INK-L0010`](../diagnostics.md#质量文档ffi-与生态工具诊断码表-ink-l)。

```text
inkup <toolchain|default|target|component|override|show|which> [OPTIONS]
```

| 子命令 | 参数 | 说明 |
| --- | --- | --- |
| `inkup toolchain install <VER>` / `uninstall <VER>` / `list` | `--profile <minimal\|default\|complete>`、`--no-self-update` | 安装、卸载或列出本地工具链发行版（安装前强制校验清单 `SHA-256`） |
| `inkup default <VER>` | — | 切换全局默认工具链 |
| `inkup override set <VER>` / `unset` / `list` | `--path <DIR>` | 绑定指定项目目录使用的工具链版本 |
| `inkup target add <TRIPLE>` / `remove <TRIPLE>` / `list` | `--toolchain <VER>`、`--installed` | 按[目标发行清单](#arch-ecosystem-sysroot-delivery)安装、移除或列出目标 Sysroot |
| `inkup component add <NAME>` / `remove <NAME>` / `list` | `--toolchain <VER>` | 管理可选组件（`ink-lsp`、`ink-fmt`、`ink-lint`、`ink-doc`、`ink-ffi`） |
| `inkup show` / `inkup which <TOOL>` | — | 打印当前生效工具链、已安装目标列表或解析出的实际工具二进制路径 |

总语法与帮助共用上表的命令描述。回归在独立的 `INK_HOME` 中依次设置默认项和两个项目绑定，再移除其中一个绑定。核对读写对象与[目录分工](#arch-ecosystem-inkup)一致，其他配置不受影响。

对使用当前工具链的命令，`ToolchainRegistry::resolveActiveToolchain` 依次查询显式环境变量 `INK_TOOLCHAIN`、从工作目录开始向上找到的最近目录绑定、全局默认项。目录绑定的读写使用同一规范目录路径。只核对首个命中的版本与宿主对应的安装目录。命中项未安装时报告版本和选择来源并中止，无任何选择时报告缺少活动工具链，不自动换用其他已安装版本。管理命令已给出具体版本时直接操作所指版本，例如 `inkup target add <TRIPLE> --toolchain <VER>` 不需要先解析当前工具链。

`show` 同时输出 `ActiveToolchainName` 和 `Reason`，`which` 从同一选择的 `BinDir` 查找，不到其他版本补找缺少的工具。让环境选已安装的 v3，父目录和当前目录分别绑定 v2 和缺失的 v1。先验证选中 v3，撤销环境后验证错误指向当前目录和 v1，移除该绑定后再验证 v2，最后清除父目录绑定并核对默认项。

### arch-ecosystem-native-inputs

**目标原生工具链与 SDK 的取得方式** `[DONE]`

[Ink Sysroot](../driver/inkc.md#arch-driver-target-sysroot) 交付 Ink 自身的[目标文件清单](#arch-ecosystem-sysroot-delivery)。目标 C 工具链、平台 SDK 和 CRT 从外部取得，安装 Ink 目标或[启用 LLVM 后端](../../codegen/README.md#构建系统与前序模块前置接口约定)不提供这些输入。`ink::driver` 的 `NativeToolchainResolver` 复用已规范化的目标三元组、ABI 环境和标志，按以下顺序选取一份配置。

1. 显式 `--native-toolchain <PATH>` 指定的配置文件。
2. 已登记且精确匹配该目标与 ABI 的配置。
3. 仅目标与宿主平台及 ABI 相同时，探测本机工具链。交叉构建隔离宿主默认的头文件、库搜索路径和环境变量。

已选配置不兼容或缺少本步必需输入时就地报告，不从下一来源拼接。记录配置来源、工具路径与版本、目标参数、SDK、搜索目录和按输出种类排列的 CRT 输入。调用 C 驱动时由其隐式提供的启动文件和库也计入顺序核对，避免重复添加。交叉调用时若不能关闭隐式宿主搜索路径，该配置不可用。

```cpp
namespace ink::driver
{
    enum class NativeToolchainUse
    {
        BuildRuntime,
        LinkExecutable,
        LinkDynamicLibrary,
        Run,
    };

    struct ResolvedNativeToolchain
    {
            ResolvedTargetSpec Target;
            NativeToolchainUse Use;
            std::string Source;
            std::vector<std::pair<std::string, std::string>> ToolVersions;
            std::string SdkRoot;
            std::string CCompiler;
            std::vector<std::string> CArgs;
            std::string Archiver;
            std::optional<std::string> ArchiveIndexer;
            bool RequiresPic = false;
            std::string Linker;
            std::vector<std::string> LinkArgs;
            std::vector<std::string> LibrarySearchDirs;
            std::vector<std::string> CrtBefore;
            std::vector<std::string> CrtAfter;
            std::optional<std::string> Dsymutil;
            std::optional<std::string> Runner;
    };

    class NativeToolchainResolver final
    {
        public:
            static std::expected<ResolvedNativeToolchain, core::Diagnostic> resolve(const ResolvedTargetSpec& Target, const std::optional<std::string>& NativeToolchainPath, NativeToolchainUse Use, std::string_view LinkerChoice);
    };
} // namespace ink::driver
```

- **构建运行库**。按[独立 C 构建](#arch-ecosystem-runtime-build)产出目标静态库。包与启动桩使用[目标重定位模型](../../codegen/driver.md#arch-codegen-reloc-model)。
- **最终链接**。按[链接器选择](../driver/linker.md#命令行语法与参数表)解析实际程序，预检所选输出所需的平台文件、CRT 和重定位条件，按[链接时序](../driver/linker.md#严格链接执行时序)交付前后两组 CRT。仅生成 Ink 包、只读核验和静态归档均无需解析平台 SDK、CRT 或最终链接器。
- **运行**。需要运行器时单独检查，只影响执行。缺少运行器的交叉测试须单列未执行项，保留链接结果。

缺少合适的配置、SDK 或必需的 CRT 时，在调用前报 [`INK-D0013`](../diagnostics.md#驱动与链接诊断码表-ink-d)。分别验证本机探测、显式覆盖登记项、交叉环境仅有宿主同名库、移走目标 CRT 和只移走运行器。另按[驱动诊断表](../diagnostics.md#驱动与链接诊断码表-ink-d)区分 Ink 目标文件缺失、链接器缺失与调用失败。

#### arch-ecosystem-runtime-build

**目标运行库的独立 C 构建**

让 [`src/lib/runtime/CMakeLists.txt`](../../../../src/lib/runtime/CMakeLists.txt) 同时支持[宿主子目录](../../../../src/lib/CMakeLists.txt)和独立配置。作为顶层入口时声明 CMake 最低版本并以 `project(ink_runtime LANGUAGES C)` 配置，跳过宿主 C++、LLVM 和测试工程。两种入口共用 C11 静态库目标 `ink_runtime` 与别名 `ink::runtime`，头文件根按 `${CMAKE_CURRENT_SOURCE_DIR}/../../include` 定位到仓库的 `src/include`。

按 [`BuildRuntime`](#arch-ecosystem-native-inputs) 的解析结果准备 CMake 工具链文件，设置目标系统与架构、`CCompiler`、包含目标及 ABI 选项的 `CArgs`、SDK、`Archiver` 和需要时的 `ArchiveIndexer`。配置探测只构建静态库。按 `RequiresPic` 设置 `POSITION_INDEPENDENT_CODE`，使同一发行库可用于该目标的动态库链接。不同目标、ABI 或影响运行库的配置分别使用独立构建目录，配置变化后重建。

```text
cmake -S src/lib/runtime -B <build-dir> -DCMAKE_TOOLCHAIN_FILE=<absolute-toolchain-file> -DCMAKE_TRY_COMPILE_TARGET_TYPE=STATIC_LIBRARY -DCMAKE_BUILD_TYPE=Release
cmake --build <build-dir> --config Release --target ink_runtime
```

先在宿主上分别通过两种入口构建，再在无目标 C++ 工具链的环境中独立交叉构建。核对实际 C 编译命令、头文件来源、归档索引、各成员的机器类型与重定位，检查[默认分配器的成员归属](../../codegen/emit.md#核心降低规则)。按[目标目录约定](../driver/inkc.md#arch-driver-target-sysroot)暂存本次生成的归档，在目标可执行文件和动态库链接中分别验证[运行时入口](../../codegen/emit.md#aot-运行时入口)。当宿主与目标的机器类型不同时，换入宿主归档应在组装发行物前检出不匹配。

### arch-ecosystem-sysroot-delivery

**目标 Sysroot 的发行清单与安装验收** `[DONE]`

每个发行目标有一份以 [`TargetDir`](../driver/inkc.md#arch-driver-target-sysroot) 为基准的文件清单。打包方按包名登记各清单路径、构建代、依赖和配套文件，核对各文件摘要与全体依赖代。构建阶段可先用基础两包的暂存清单验收链接。加入[上层包](#arch-ecosystem-std-delivery)后重新组装完整清单，发行与安装均使用完整清单。`SysrootInstaller` 按相对路径安装同一组文件，保持[工具链管理器的依赖边界](../README.md#工具链模块依赖-dag严格无环)，无需运行编译器。

- 收入[发行构建器](../driver/inkc.md#arch-driver-std-builder)复验或生成的 `std.builtin`、`std.core` 及全部上层包的清单和各包[同一发布代的配套文件](../../codegen/driver.md#arch-codegen-package-archive)，以及[该目标的运行库归档](#arch-ecosystem-runtime-build)。
- 按发行目标支持的平台和 ABI，从[目标辅助入口表](../../codegen/emit.md#目标辅助库)取得提供库种类。打包方与链接驱动共用各类提供库在该目标下的相对路径，打包方核对相应入口并收入库文件。标准库自身没有引用的入口也可能由下游代码或启动桩使用。实际链接输入由[最终链接时序](../driver/linker.md#严格链接执行时序)决定。

**目标文件集的固定与切换**

`SysrootInstaller` 按工具链与目标隔离安装。把新文件集完整解包到独立目录，按发行清单核验后在跨进程写保护下原子切换目标选择记录。选择记录指向不可变的文件集，保持清单相对路径。核验或切换失败时保留原选择。`removeTargetSysroot` 在同一保护下撤销目标选择，阻止新读者进入已撤销的版本。

[`SysrootLocator`](../driver/inkc.md#arch-driver-target-sysroot) 在同一同步边界读取选择并固定该目录。`SysrootLease` 将路径解析到对应物理目录。请求包括其编译、调试和链接子任务，在最后一次访问前持有租约。发行清单、运行时与辅助库共用这一选择。旧文件集只在已撤销选择且无读者时回收。[包级读租约](../../inkmeta/schema.md#arch-inkmeta-publication)仍保护各包发布代，不替代目标文件集的固定。

让读者固定旧目标后暂停，分别在另一进程完成更新、移除或制造校验失败。恢复后读取先前未打开的运行时及辅助库，核对仍取自旧目标。新请求按当前选择定位，最后一个旧读者退出后才允许回收。

按[原生工具链输入](#arch-ecosystem-native-inputs)准备动态库链接环境，核实[浮点精度](../../codegen/emit.md#浮点精度)。先用[后端的 i386 用例](../../codegen/emit.md#目标辅助库)生成真实目标文件，按[实际辅助引用](../../inkmeta/schema.md#arch-inkmeta-link)发布对应清单，作为 Sysroot 外的链接测试包。测试发行物将目标 `libatomic` 放在 `lib/libatomic.a`，该路径只用于示例。[`Atomic`](../../../std/memory.md#原子值) 接入后，用产生实际辅助引用的 Ink 源码复跑，覆盖常量与运行期内存序。

1. 先对暂存目录执行 `ink-link --kind dylib`，传入目标、Sysroot 根、完整的 `--meta` 闭包和输出路径。完整发行物就绪后，为尚未安装该目标的工具链执行 `inkup target add <TRIPLE>`。移走暂存目录，按已安装的包代复验或重建消费包，再重复链接。两次均不手写 `-l`，检查 `NativeLinkCommand::CompilerSupportLibraries` 只引用本次目标目录内的提供库，同一库只出现一次。
2. 在已安装目标的两份测试副本中，分别移走提供库、换入只缺一个被引用入口的同目标库。保持包及运行时完整，即使宿主存在同名库或显式传入 `--runtime-lib`，也应在调用原生链接器前得到 [`INK-D0005`](../diagnostics.md#驱动与链接诊断码表-ink-d)。用整个闭包及启动桩均无该库需求的输入复测，缺库不应阻止链接。

### arch-ecosystem-std-delivery

**上层标准库自举与分发范围** `[DONE]`

包的根模块与公开接口见[上层标准库](../../../std/README.md#上层标准库)，安装范围由[发行清单](#arch-ecosystem-sysroot-delivery)确定。

基础两包就绪后，由[发行构建器](../driver/inkc.md#arch-driver-std-builder)继续构建上层包。更新上游代后复验并重建受影响的依赖者。发布前按[独立 C 构建](#arch-ecosystem-runtime-build)重建包含新增入口的运行库，重新组装并核验[发行清单](#arch-ecosystem-sysroot-delivery)。工程按[标准库依赖声明](../workspace/manifest.md#arch-workspace-std-dependencies)选择所需包，安装范围不决定名称可见性。

验收时按 [`BuildingStdConcurrency`](../../sema/driver.md#arch-sema-bootstrap-timing) 核对[私有原语](../../sema/session.md#arch-sema-core-items)在并发模块中可用、普通包不能直接访问。对照[互斥锁降低](../../codegen/emit.md#arch-codegen-atomics)检查 Ink 内联存储与目标 C 实现的尺寸和对齐。移走标准库源码和暂存目录，用干净安装的目标逐包复测导入、链接和运行，核对路径、配套产物和实际调用的入口。跨线程行为按[原子与锁的降低验收](../../codegen/emit.md#arch-codegen-atomics)复测。

以[发行构建身份](../driver/inkc.md#arch-driver-bootstrap-identity)编译 `std.collections`，检查[缓冲区内部取出操作](../../../semantic/03-memory-and-ownership.md#mem-buffer-take)在库内的解析和来自已发布模板的实例化。换成普通包、其他标准库包和仅伪造包名的请求分别复验，不能取得该私有入口。

`std.iter` 直接依赖 `std.task`，后者不依赖生成器包。另测两个包的[构建与消费绑定](../../sema/session.md#arch-sema-task-items)，在独立安装中运行[驱动与撤销验收](../../runtime/README.md#执行器集成)，核对[任务调度表](../../codegen/abi.md#arch-codegen-task-abi)、[生成器调度表](../../codegen/abi.md#arch-codegen-generator-abi)及其运行库适配器的目标调用约定。

## 核心类与核心接口

```cpp
namespace ink::toolchain_mgr
{
    struct InstalledToolchain
    {
            std::string Name;
            core::Version InkVersion = core::Version(0, 1, 0);
            std::string HostTriple;
            std::string InstallDir;
            std::vector<std::string> InstalledTargetTriples;
            std::vector<std::string> InstalledComponents;
    };

    struct ToolchainSelection
    {
            std::string ActiveToolchainName;
            std::string Reason; // "env:INK_TOOLCHAIN" | "override:<dir>" | "default"
            std::string BinDir;
    };

    class ToolchainRegistry final
    {
        public:
            explicit ToolchainRegistry(std::string InkHomeDir);

            std::expected<std::vector<InstalledToolchain>, core::Diagnostic> listInstalled() const;
            std::expected<ToolchainSelection, core::Diagnostic> resolveActiveToolchain(std::string_view WorkingDir) const;
            std::expected<void, core::Diagnostic> setDefault(std::string_view ToolchainName);
            std::expected<void, core::Diagnostic> setDirectoryOverride(std::string_view Directory, std::string_view ToolchainName);
            std::expected<void, core::Diagnostic> removeDirectoryOverride(std::string_view Directory);

        private:
            std::string InkHomeDir;
    };

    class SysrootInstaller final
    {
        public:
            explicit SysrootInstaller(ToolchainRegistry& Registry);

            std::expected<void, core::Diagnostic> installTargetSysroot(std::string_view ToolchainName, std::string_view TargetTriple, std::string_view ArchivePathOrUrl, std::span<const std::uint8_t, 32> ExpectedSha256);
            std::expected<void, core::Diagnostic> removeTargetSysroot(std::string_view ToolchainName, std::string_view TargetTriple);

        private:
            ToolchainRegistry& Registry;
    };
} // namespace ink::toolchain_mgr
```
