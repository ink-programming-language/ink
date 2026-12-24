# 工具链诊断域注册与公共命令行契约

- **源码路径**：`src/include/ink/core/diagnostic/`（`diagnostic.h`、`diagnostic_user.def`、`diagnostic_formatter.h`、`structured_diagnostic_formatter.h`）、`src/include/ink/core/source/text_edit.h`、`src/lib/core/diagnostic/`

---

### arch-toolchain-diagnostics

**工具链诊断域注册（`INK-D`、`INK-W`、`INK-L`）** `[DONE]`

本节是工具链全部错误与告警诊断码的**唯一事实来源（SSOT）**。在 [`core::DiagnosticDomain`](../../../src/include/ink/core/diagnostic/diagnostic.h) 既有及已规划域（`0x01`–`0x08`，见 [架构总览](../README.md#arch-overview)）之后，依次注册以下三个域，沿用 `Number = (Domain << 24) | DecimalCode` 编码，均归类为 `DiagnosticClass::User`，绝不通过 C++ 异常报告，亦不触发 `reportICE`：

- `Driver = 0x09`（文本前缀 `"INK-D"`）：CLI 参数解析、响应文件、目标规范化、Sysroot、原生链接器与归档失败；
- `Workspace = 0x0A`（文本前缀 `"INK-W"`）：`ink.toml`/`ink.lock`、包源解析、跨包依赖图、缓存与调度失败；
- `Tooling = 0x0B`（文本前缀 `"INK-L"`）：格式化检查、扩展 Lint 与自动修复、测试执行、文档生成、FFI 绑定与工具链管理失败。

新增所需的 `DiagnosticArgumentName`（在 [语义诊断扩展](../sema/diagnostics.md#arch-sema-diagnostics) 基础上增补）：`OptionName`、`ToolName`、`PackageName`、`TargetTriple`、`ExitStatus`（均取 `String` 或 `SignedInteger`）。

[元数据 I/O 故障](../inkmeta/format.md#arch-inkmeta-diagnostics)按本次操作归入下表的输入、发布或工作区缓存项，保留操作阶段、路径和底层原因。

## 驱动与链接诊断码表 INK-D

| 诊断码 | Hex 编号 | 枚举名（`DiagnosticKind`） | 级别 | 退出码 | 格式模板与参数 | 触发场景 |
| --- | --- | --- | --- | --- | --- | --- |
| `INK-D0001` | `0x09000001U` | `DriverInvalidArgument` | `Error` | `2` | `invalid command-line option '{OptionName}': {Description}` | 未知选项、缺失选项值、互斥选项组合或值格式错误 |
| `INK-D0002` | `0x09000002U` | `DriverMissingInput` | `Error` | `2` | `missing required input for '{ToolName}': {Description}` | 缺少输入源文件、包根目录，或要求以 `--meta` 提供输入的命令未给任何清单。选项本身缺值见 `INK-D0001`，已给出清单后的闭包缺项由[依赖核验](../inkmeta/schema.md#加载与依赖复验)判定 |
| `INK-D0003` | `0x09000003U` | `DriverResponseFileFailed` | `Error` | `2` | `failed to read response file '{Path}': {Description}` | `@<FILE>` 读取或[分词](#响应文件与参数透传)失败、递归环或嵌套深度超限 |
| `INK-D0004` | `0x09000004U` | `DriverInvalidTargetSpec` | `Error` | `2` | `invalid or conflicting target specification '{TargetTriple}': {Description}` | 目标三元组非法、架构、OS、CPU 或特性组合不受支持，或显式 `--abi-env`/`--abi-flag` 与三元组冲突 |
| `INK-D0005` | `0x09000005U` | `DriverSysrootNotFound` | `Error` | `2` | `unable to locate Ink sysroot or required target artifact '{Path}': {Description}` | 缺少必需的 [目标标准库](ecosystem/debug.md#arch-ecosystem-sysroot-delivery) 元数据、`ink::runtime` 静态库或[目标辅助库及其入口](driver/linker.md#严格链接执行时序) |
| `INK-D0006` | `0x09000006U` | `DriverSourceReadFailed` | `Error` | `2` | `failed to read input file '{Path}': {Description}` | 独立驱动读取源码、依赖清单或配套输入失败，含打开、获取读租约和读取 |
| `INK-D0007` | `0x09000007U` | `DriverArtifactWriteFailed` | `Error` | `2` | `failed to write output file '{Path}': {Description}` | 驱动写出 `--emit` 产物、依赖文件 `.d`、归档或发布包失败，含发布锁、预留、写入、落盘与替换 |
| `INK-D0008` | `0x09000008U` | `DriverInvalidConfigOverride` | `Error` | `2` | `invalid config or preprocessor option '{OptionName}': {Description}` | `--config`/`--feature`/`--ink-version` 或资源上限数值越界、格式非法（含[请求级语义预算](../sema/session.md#arch-sema-config)生效的环境值），[扩展规则清单](quality/lint.md#arch-quality-lint)无效 |
| `INK-D0009` | `0x09000009U` | `DriverLinkerNotFound` | `Error` | `2` | `failed to locate native linker '{Path}': {Description}` | 指定的 `--linker` 不存在、当前构建未启用内建 `lld` 或缺少 `ink-lld-worker` |
| `INK-D0010` | `0x0900000AU` | `DriverLinkerInvocationFailed` | `Error` | `1` | `native link step failed ({ExitStatus}): {Description}` | 原生链接器或归档器执行失败（含未定义外部符号、原生库冲突）、[LLD 子进程](driver/linker.md#arch-driver-lld-isolation)异常或结果不完整、[调试产物](ecosystem/debug.md#arch-ecosystem-debug-delivery)生成或校验失败 |
| `INK-D0011` | `0x0900000BU` | `DriverEntryPointUnavailable` | `Error` | `1` | `cannot determine executable program entry: {Description}` | [可执行链接](driver/linker.md#arch-driver-linker)无法确定唯一有效的[程序入口](../../semantic/01-basic-concepts.md#basic-program-entry) |
| `INK-D0012` | `0x0900000CU` | `DriverVerifyDiagnosticsMismatch` | `Error` | `1` | `diagnostic verification failed for '{Path}': {Description}` | `--verify-diagnostics` 模式下实际诊断与源码期望标记不符 |
| `INK-D0013` | `0x0900000DU` | `DriverNativeToolchainUnavailable` | `Error` | `2` | `native toolchain for target '{TargetTriple}' is unavailable: {Description}` | [原生工具链预检](ecosystem/debug.md#arch-ecosystem-native-inputs)时配置不适用或缺少必需的目标 SDK、CRT 等平台输入 |

## 工程与工作区诊断码表 INK-W

| 诊断码 | Hex 编号 | 枚举名（`DiagnosticKind`） | 级别 | 退出码 | 格式模板与参数 | 触发场景 |
| --- | --- | --- | --- | --- | --- | --- |
| `INK-W0001` | `0x0A000001U` | `WorkspaceManifestNotFound` | `Error` | `2` | `could not find 'ink.toml' in '{Path}' or any parent directory` | 从当前目录向上未找到有效工程清单 |
| `INK-W0002` | `0x0A000002U` | `WorkspaceManifestParseFailed` | `Error` | `2` | `failed to parse manifest '{Path}': {Description}` | TOML 语法错误、缺失必填字段、未知键、非法版本约束、生效的清单预算值非法、[测试配置](quality/testing.md#测试用例配置)错误或[清单特性引用与配置冲突](workspace/manifest.md#arch-workspace-features) |
| `INK-W0003` | `0x0A000003U` | `WorkspaceLockfileMismatch` | `Error` | `2` | `lockfile '{Path}' is out of date or corrupted: {Description}` | [锁文件](workspace/manifest.md#arch-workspace-lockfile)格式错误，或只读锁定时缺失、校验失败或与清单不一致 |
| `INK-W0004` | `0x0A000004U` | `WorkspacePackageCycle` | `Error` | `1` | `cyclic package dependency in workspace graph: {CyclePath}` | 工作区或依赖声明存在跨包循环依赖（对应 [`basic-module-cycle`](../../semantic/01-basic-concepts.md#basic-module-cycle)） |
| `INK-W0005` | `0x0A000005U` | `WorkspaceDependencyResolutionFailed` | `Error` | `1` | `failed to resolve dependency '{PackageName}': {Description}` | [语言版本要求](workspace/manifest.md#最低语言版本)无法满足、版本冲突、离线模式下缺少缓存、路径/Git/仓库依赖不可达 |
| `INK-W0006` | `0x0A000006U` | `WorkspaceDuplicatePackageName` | `Error` | `1` | `duplicate package name '{PackageName}' in workspace: {Description}` | 同一依赖闭包内出现同名冲突包或[标准库保留包名](driver/inkc.md#arch-driver-bootstrap-identity) 被普通包占用 |
| `INK-W0007` | `0x0A000007U` | `WorkspaceUnknownFeatureOrProfile` | `Error` | `2` | `unknown feature or profile '{SymbolName}' in package '{PackageName}'` | CLI 请求了清单中未声明的特性名或构建配置档案 |
| `INK-W0008` | `0x0A000008U` | `WorkspaceSourceDiscoveryFailed` | `Error` | `2` | `failed to enumerate package sources under '{Path}': {Description}` | 源码目录缺失、符号链接环、磁盘文件名规范化错误、[测试根归属冲突](workspace/manifest.md#arch-workspace-test-roots)或 [UI 用例名冲突](quality/testing.md#arch-quality-ui-discovery) |
| `INK-W0009` | `0x0A000009U` | `WorkspaceCacheIoFailed` | `Error` | `2` | `artifact cache I/O failed at '{Path}': {Description}` | 工作区缓存操作失败，含创建目录、读取、租约、锁、发布写入、原子替换与旧代回收 |
| `INK-W0010` | `0x0A00000AU` | `WorkspaceSubtoolNotFound` | `Error` | `2` | `failed to locate subcommand tool '{ToolName}': {Description}` | `ink` 分发外部子工具（如 `ink-fmt`/`ink-doc`）时未在同工具链目录找到可执行文件 |

## 质量、文档、FFI 与生态工具诊断码表 INK-L

| 诊断码 | Hex 编号 | 枚举名（`DiagnosticKind`） | 级别 | 退出码 | 格式模板与参数 | 触发场景 |
| --- | --- | --- | --- | --- | --- | --- |
| `INK-L0001` | `0x0B000001U` | `ToolFormatCheckDiff` | `Error` | `1` | `formatting differences found in '{Path}'` | `ink-fmt --check` 检测到源码未满足格式化规范 |
| `INK-L0002` | `0x0B000002U` | `ToolFormatSyntaxError` | `Error` | `1` | `cannot format '{Path}' due to lexical or syntax errors` | 源码存在未闭合块/词法语法错误导致无法安全重构排版 |
| `INK-L0003` | `0x0B000003U` | `ToolLintWarning` | `Warning` | `0` | `lint '{LintName}': {Description}` | `ink-lint` 外部静态分析规则告警（经 `-D` 升级为错误时退出码为 `1`） |
| `INK-L0004` | `0x0B000004U` | `ToolLintFixConflict` | `Error` | `2` | `overlapping or unsafe fix edits in '{Path}': {Description}` | `ink-lint --fix` 遇到重叠 `TextEdit` 或工作区存在未提交改动 |
| `INK-L0005` | `0x0B000005U` | `ToolTestExecutionFailed` | `Error` | `1` | `test suite failed ({ActualCount} of {ExpectedCount} failed)` | 单元/集成/文档/UI 测试存在失败、超时或非预期崩溃用例 |
| `INK-L0006` | `0x0B000006U` | `ToolDocBrokenLink` | `Error` | `1` | `unresolved documentation link '{SymbolName}' in '{Path}'` | `ink-doc --check-links` 发现无效跨符号文档引用 |
| `INK-L0007` | `0x0B000007U` | `ToolFfiExportUnsupported` | `Error` | `1` | `cannot export C header item '{SymbolName}': {Description}` | 导出项不满足 C ABI 边界或无法映射到目标 C/C++ 类型 |
| `INK-L0008` | `0x0B000008U` | `ToolFfiImportParseFailed` | `Error` | `1` | `failed to parse C header '{Path}' with Clang: {Description}` | Clang 22.1.8 解析目标 `.h` 文件出错 |
| `INK-L0009` | `0x0B000009U` | `ToolMetaBreakingChange` | `Error` | `1` | `breaking change detected for '{SymbolName}': {Description}` | [`ink-meta diff` 的破坏性变更判定](inspect/meta.md#arch-inspect-diff)要求失败 |
| `INK-L0010` | `0x0B00000AU` | `ToolManagerOperationFailed` | `Error` | `2` | `toolchain manager operation failed for '{Context}': {Description}` | `inkup` 下载校验、解包安装、[选择工具链](ecosystem/debug.md#arch-ecosystem-inkup)、切换默认工具链或校验 Sysroot 失败 |
| `INK-L0011` | `0x0B00000BU` | `ToolFfiImportUnsupported` | `Error` | `1` | `cannot import C declaration '{SymbolName}': {Description}` | 解析成功但所选声明不能保持原 ABI，见[反向导入](ecosystem/ffigen.md#arch-ecosystem-ffigen) |
| `INK-L0012` | `0x0B00000CU` | `ToolDocCheckIncomplete` | `Error` | `1` | `cannot verify documentation for '{SymbolName}': {Description}` | [链接检查](quality/docgen.md#arch-quality-doc-links)缺少可核验的正文或目标索引 |

---

### arch-core-diagnostic-severity

**Core 交付诊断的有效级别** `[DONE]`

在 [`core::Diagnostic`](../../../src/include/ink/core/diagnostic/diagnostic.h) 末尾增加 `std::optional<DiagnosticSeverity> SeverityOverride` 和 `DiagnosticSeverity effectiveSeverity() const noexcept`。查询返回覆盖值，缺省取 `diagnosticDefaultSeverity(Kind)`。正式提交时由产生方在 `DiagnosticEngine::report(Diagnostic)` 前写入已决议且不同于默认值的级别，保留原 `Kind`、`Class`、来源和关联信息。分发期间引擎按值持有该条诊断，允许从消费者的记录中重新提交，即使回调会扩充记录容器。抑制项不提交。[候选缓冲](../sema/diagnostics.md#arch-sema-candidate-effects)只保存策略决议前的告警。同包重放使用[已交付的告警记录](../inkmeta/schema.md#arch-inkmeta-warnings)。

交付后，诊断判等、错误计数、阶段门禁、[文本格式化器](../../../src/lib/core/diagnostic/diagnostic_formatter.cpp)、结构化输出、验证器和 IDE 统一读取 `effectiveSeverity()`。序列化交付结果须保留该级别。退出状态按[公共退出码](#arch-toolchain-cli-common)处理。回归用同一 `INK-S9001` 分别验证默认告警、`-D unused_variable` 的错误和 `-A unused_variable` 的无输出。另在 `-D` 下验证词法抑制及淘汰候选中的[候选私有告警](../sema/diagnostics.md#arch-sema-candidate-effects)均无交付、无错误计数。对同一落选候选中实际执行一次的 `compileWarning`，用 `-D compile_warning` 验证错误计数增加一次。

### arch-toolchain-cli-common

**公共命令行约定、退出码与结构化诊断输出** `[DONE]`

`ink run` 转交给目标程序的参数和返回的进程状态按[子命令约定](workspace/scheduler.md#arch-workspace-cli)处理，以下选项解析与工具退出码映射只适用于工具自身。

全部工具链可执行文件共享以下基础契约，各分册不再重复列举：

1. **帮助、版本与响应文件**：
   - 所有工具均支持 `-h` / `--help` 与 `-V` / `--version`（简写区分大小写），输出写至 stdout 并返回退出码 `0`；
   - 支持 `-v` / `--verbose` 提升内部运行日志等级，去向见下述输出通道；
   - `inkc`、`ink-link`、`ink`、`ink-ffi` 支持 [`@<FILE>` 响应文件](#响应文件与参数透传)。
2. **输出通道与 `spdlog` 隔离**：
   - 诊断默认写 stderr，包括 `--error-format=json` 的 JSON Lines 和 `sarif` 的单份完整文档。结构化诊断禁用颜色、日志前缀及普通文本混入。日志和耗时在普通模式下走 stderr，在结构化模式下可用独立 `--log-file <PATH>`。无独立日志文件时，结构化模式不输出普通日志。显式请求详细日志或计时的同时使用结构化诊断时，将这些附加信息写入独立日志文件，缺少 `--log-file` 时按[参数冲突](#驱动与链接诊断码表-ink-d)处理。
   - 输出到终端的主产物（含 JSON 格式的检查结果、Token 流、格式化源码）走 stdout，产物格式不改变诊断去向。`ink-lsp --stdio` 的 stdout 只允许 JSON-RPC 帧。用 `inkc --emit=tokens --error-format=json` 和 `ink-fmt --stdin` 分别验证诊断与产物可独立解析。
   - 测试工具在启动子进程前，给直接透传、机器可读报告、结构化诊断及独立日志分别确定实际去向。不得向机器可读流混写其他内容。重定向只释放该流原来占用的通道，复用同一文件或已知的同一输出句柄仍视为冲突，报 [`INK-D0001`](#驱动与链接诊断码表-ink-d)。[测试选项](quality/testing.md#测试输出与捕获)规定如何分离子进程的两个通道。
   - 遵守[仓库协作规范](../../../AGENTS.md)，各工具在各自的 `main.cpp` 中独立初始化 stdout/stderr `spdlog` logger 与 sink。
3. **批次退出状态**。将已提交的结果按下列顺序归并，取首个适用项，不按数值大小、完成顺序或诊断出现次数选择。按[有效级别](#arch-core-diagnostic-severity)和本页各域码表分类，`INK-G` 域先按[驱动对接边界](../codegen/driver.md#cli-工具链驱动对接边界)归类。
   - `2` 表示参数、配置或 I/O 失败，含 `INK-M0004`。
   - `1` 表示源程序或工具检查失败，含未被[诊断验证](quality/testing.md#arch-quality-verify)匹配的前端和语义错误，以及 `INK-M0001` 至 `INK-M0003`。
   - `3` 表示已取消且无前两类失败。
   - `0` 表示成功完成，含验证通过、仅有未升级告警等情况。

   [工作区取消](workspace/scheduler.md#arch-workspace-cancellation)后保留已提交的诊断和结果，清除被撤销或重排的尝试。即使已有失败，也单独记录取消和覆盖不完整。进程级致命错误独立处理，ICE 仍由 `core::DiagnosticEngine::reportICE` 经 `spdlog` 刷新后终止进程。
4. **结构化诊断输出选项**：
   - 产出源码诊断的工具统一支持 `--error-format <human|short|json|sarif>`（默认 `human`）与 `--color <auto|always|never>`（默认 `auto`，检测 stderr 是否为 TTY 且尊重 `NO_COLOR` 环境变量）。
   - 取消时仍写完已提交的记录并关闭结构。JSON Lines 最后另写一行 `{"kind":"summary","cancelled":true,"complete":false}`。SARIF 在对应 `run.properties` 写入相同两个布尔量。两者均不生成虚构的源码诊断。测试报告在[各自的管道](quality/testing.md#测试输出与捕获)内结束。

验收交换语义错误和缓存写入失败的完成顺序，两次均取 `2`。去除写入失败后取消，已提交语义错误仍取 `1`，把该错误改成撤销轮次的结果则取 `3`。空批次正常完成取 `0`。分别解析两种结构化输出，核对取消标志、有效轮次和末尾记录。

## 响应文件与参数透传

[`ResponseFileExpander`](driver/inkc.md#核心类与核心接口) 与当前命令的选项解析器共用从左到右的参数流。原始命令行已由宿主解析，不再次分词。在可展开的位置遇到 `@<FILE>` 时，读取 UTF-8 文件并在原处插入其参数。顶层相对路径从本次工作目录解析，嵌套相对路径从直接包含它的响应文件所在目录解析。直接由命令行引用的文件深度为 `1`，每次嵌套加一，最多 `16` 层，按当前展开栈检测递归环。无效 UTF-8 作为读取失败，不能插入替换字符。读取、环和超限错误见[驱动诊断表](#驱动与链接诊断码表-ink-d)，保留引用文件与参数位置。

在响应文件内，仅用双引号外的空格、水平制表符、回车和换行（`U+0020`、`U+0009`、`U+000D`、`U+000A`）分隔参数，不依赖宿主区域设置。双引号本身不写入参数，引号内空白原样保留，相邻的带引号与无引号片段拼成一项，`""` 可以单独表示空参数。只在双引号内将 `\"` 和 `\\` 分别读作双引号和反斜线，其余反斜线保留。单引号按普通字符处理。文件结束时仍有未闭合的双引号，错误定位到该文件内的开引号，不与下一个文件接续。

当解析器认出 [`ink run`](workspace/scheduler.md#arch-workspace-cli)、[测试桩参数](quality/testing.md#命令行语法与参数表)或 [Clang 参数](ecosystem/ffigen.md#命令行语法与参数表)的 `--` 分隔符时，后续参数只作透传。该状态跨嵌套返回保持，保留空参数、含空格的单项、`@` 前缀与后续分隔符。外层 `ink` 分发已处理的参数时，下游不再执行 Ink 响应文件展开。独立工具支持范围见[公共选项](#arch-toolchain-cli-common)。

用 `ink run -- @missing "" --` 的实参序列验证不读取 `missing`。另将分隔符放在响应文件末尾，文件外接相同参数，检查透传结果一致。

再从工程根展开 `@cfg/a.rsp`，其中是 `@sub.rsp "" "x y" "a\"b" "C:\bin\\f"`。让两处 `sub.rsp` 分别给出 `root` 和 `nested`，验证首项为 `nested`，后四项依次为空串、`x y`、`a"b`、`C:\bin\f`。删去最后一个引号，确认 [`INK-D0003`](#驱动与链接诊断码表-ink-d) 指向 `cfg/a.rsp`。再用不换行空格（`U+00A0`）连接两个片段，应保留为一项。分别覆盖第十六层成功、第十七层失败及内层文件含无效 UTF-8 时的报错位置。

## 结构化诊断与文本编辑接口

```cpp
namespace ink::core
{
    struct TextEdit
    {
            SourceRange Span;
            std::string Replacement;
    };

    enum class DiagnosticOutputStyle : std::uint8_t
    {
        Human,
        Short,
        JsonLines,
        Sarif210,
    };

    enum class ColorPolicy : std::uint8_t
    {
        Auto,
        Always,
        Never,
    };

    class StructuredDiagnosticFormatter final
    {
        public:
            StructuredDiagnosticFormatter(const SourceManager& Sources, DiagnosticOutputStyle Style, bool EnableAnsiColor);

            // 将单条诊断格式化为内存 UTF-8 文本（Human/Short/JSON Lines），由调用方工具交给自身 spdlog sink 输出。
            std::string formatDiagnostic(const Diagnostic& Entry) const;
            // 将整批诊断封装为完整 SARIF 2.1.0 文档（JSON UTF-8）。
            std::string formatSarifLog(std::span<const Diagnostic> Entries, std::string_view ToolName, std::string_view ToolVersion, bool Cancelled) const;
            static std::string formatJsonCancellationSummary();

        private:
            const SourceManager& Sources;
            DiagnosticOutputStyle Style = DiagnosticOutputStyle::Human;
            bool EnableAnsiColor = false;
    };
} // namespace ink::core
```
