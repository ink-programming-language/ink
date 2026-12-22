# `ink-test` 测试发现、编译失败校验与并发运行器

- **源码路径**：`src/include/ink/toolchain/testing/`（`test_descriptor.h`、`test_runner.h`、`test_reporter.h`）、`src/lib/toolchain/testing/`、`src/tools/ink-test/`

---

### arch-quality-testing

**四类测试执行架构、UI 诊断码校验与 `[OPEN]` 发现钩子** `[PARTIAL]`

## 四类测试模式

| 类别 | 输入来源 | 执行方式 |
| --- | --- | --- |
| **包内单元测试（`Unit`）** | 目标包[源码发现范围](../workspace/manifest.md#确定性源码发现packagesourcediscovery)内的测试声明 | 与包源码同作用域编译（可访问同模块 `private` 声明），经测试桩链接为可执行测试器运行 |
| **包外集成测试（`Integration`）** | [集成测试发现](../workspace/manifest.md#arch-workspace-test-roots)返回的独立测试源码 | 作为独立下游包仅经公开 API 与 `.inkmeta` 依赖被测包编译并运行 |
| **文档测试（`DocTest`）** | [`ink::docgen`](docgen.md#arch-quality-docgen) 提取的文档源码片段 | 包装为独立测试用例并按集成测试方式编译/运行 |
| **编译失败／诊断码测试（`CompileFailUi`）** | 标注期望诊断注释的 `.ink` 文件 | 调用 [`CompilerDriver`](../driver/inkc.md#arch-driver-inkc)（开启 `--verify-diagnostics`），使用[诊断验证协议](#arch-quality-verify) |

`ink-test` 在构造 `TestRunner` 之前将 `TestRunRequest::RunIntegration` 传入 `BuildOptions.DiscoverIntegrationTests`，调用 [`WorkspaceResolver::resolve`](../workspace/scheduler.md#arch-workspace-scheduler) 取得与请求对应的工程图。`--list`、`--no-run` 按所选类别执行发现。测试器按[文件归属](../workspace/manifest.md#arch-workspace-test-roots)读取 `SourceFiles` 和 `IntegrationSourceFiles`，将 `IntegrationRootDir` 作为独立测试包的根，不再遍历磁盘或把测试文件追加到被测模块。文档用例沿用下游包编译方式，不触发磁盘集成测试发现。

> [!NOTE]
> **显式留白 `[OPEN]`**：
> 1. 源码中声明单元测试的标记形式（例如内置属性 vs 标准库 `@test` 装饰器）尚未由语言规范确定，本架构以抽象接口 `TestDiscoveryHook` 隔离，待语言规则定稿后接入，不在工具链文档中擅自规定语法。
> 2. 运行期测试二进制的进程入口装配与运行期陷阱捕获策略依赖 [`basic-program-entry`](../../../semantic/01-basic-concepts.md#basic-program-entry)（`[OPEN]`）。
> 3. 文档测试提取依赖 [`docgen.md`](docgen.md#arch-quality-docgen) 的 `[OPEN]` 文档注释约定。

## 命令行语法与参数表

> 公共选项见 [公共 CLI 契约](../diagnostics.md#arch-toolchain-cli-common)；工作区选择参数沿用 [`arch-workspace-cli`](../workspace/scheduler.md#arch-workspace-cli)；目标选项沿用 [`arch-driver-inkc`](../driver/inkc.md#arch-driver-inkc)。

```text
ink-test [OPTIONS] [FILTER...] [-- HARNESS_ARGS...]
```

| 参数 | 说明 |
| --- | --- |
| `<FILTER...>` | 按规范测试路径子串过滤（配合 `--exact` 切换全名精确匹配） |
| `--unit` / `--integration` / `--doc` / `--ui` | 指定运行的测试类别（默认启用 `unit` + `integration` + `doc`） |
| `--no-run` | 仅编译测试目标与合成桩，不启动测试进程 |
| `--list` | 输出全部匹配用例的规范名称清单并退出 |
| `--test-threads <N>` | 并行执行测试用例的并发度（独立于构建并发度 `-j`） |
| `--nocapture` | 实时将测试子进程 stdout/stderr 透传至控制台 |
| `--timeout-ms <N>` | 单测试用例强制超时毫秒数（默认 `60000`） |
| `--fail-fast` | 首个用例失败后立即取消其余队列 |
| `--include-ignored` / `--ignored` | 包含或仅运行被忽略的用例 |
| `--runner <CMD>` | 指定交叉测试外部运行器前缀（如 `qemu-aarch64`） |
| `-- HARNESS_ARGS...` | 分隔符后的参数逐项写入 `TestRunRequest::HarnessArgs`，包括空串、含空格的单项及后续的 `--`。仅在启动测试进程时按原顺序附在测试桩参数末尾，外部运行器前缀置于测试程序路径之前。不得拼接成命令字符串或交给编译器重新解析 |
| `--format <pretty\|terse\|json\|junit>` / `--output-report <PATH>` | 控制终端输出格式及 JUnit XML / JSON 报告落盘路径；任一用例失败报 [`INK-L0005`](../diagnostics.md#质量文档ffi-与生态工具诊断码表-ink-l)（退出码 `1`） |

### arch-quality-verify

**诊断验证协议**

`--verify-diagnostics` 由[编译器驱动](../driver/inkc.md#arch-driver-inkc)内的 `UiDiagnosticVerifier` 实现。`ink::testing` 通过 `CompilerDriver` 调用，不形成驱动对测试库的反向依赖。执行到足以收集诊断的阶段，最深至 Sema，禁用同包复用、生成代码和发布产物。不能与显式发射请求组合。

1. 从真实行注释读取 `// expected-<error|warning|note> <INK-code> @<行>:<列>..<行>:<列> [消息子串]`，一条注释对应一项，文件取注释所在文件。行和列从 1 开始，列以原文 UTF-8 字节计，范围左闭右开，位置须落在码点边界。行末剩余文本去掉两端空白后为可选的字面消息子串。字符串内的相同文本不计。例如 `// expected-error INK-S0230 @4:8..4:11` 要求第 4 行从第 8 字节起的三个字节。
2. 对最终交付的源码诊断，按同一 `SourceManager` 内的 `SourceId`、主范围、[有效级别](../diagnostics.md#arch-core-diagnostic-severity)、由 `DiagnosticKind` 取得的诊断码及可选消息条件一对一匹配。用完整匹配处理同码重复项，不能让一条实际诊断满足两项期望。附属位置不作为独立诊断。覆盖中文标识符、同一行两处同码、跨行范围和零宽位置。A、B 两文件在相同范围各期望一次同码诊断时，两条实际诊断都来自 B 必须判为不匹配。
3. 所有期望与实际诊断恰好匹配时，即使含预期编译错误也按验证成功返回。标记无效、少报、多报或错位均报 [`INK-D0012`](../diagnostics.md#驱动与链接诊断码表-ink-d)。参数、I/O、[目标能力失败](../driver/inkc.md#arch-driver-emit-plan)、损坏依赖与内部错误不参与匹配，按[公共退出规则](../diagnostics.md#arch-toolchain-cli-common)处理。

```cpp
namespace ink::driver
{
    struct ExpectedDiagnosticSpec
    {
            core::SourceId Source;
            core::SourceRange PrimaryRange;
            core::DiagnosticSeverity Severity = core::DiagnosticSeverity::Error;
            std::string ExpectedCode;
            std::optional<std::string> MessageSubstring;
    };

    class UiDiagnosticVerifier final
    {
        public:
            static std::expected<std::vector<ExpectedDiagnosticSpec>, core::Diagnostic> parseExpectations(core::SourceId Source, const core::SourceManager& Sources);
            static std::expected<void, core::Diagnostic> verify(std::span<const ExpectedDiagnosticSpec> Expected, std::span<const core::Diagnostic> Actual, const core::SourceManager& Sources);
    };
} // namespace ink::driver
```

## 文档测试与进程验收

`TestRunner` 通过[直接库依赖](../README.md#工具链模块依赖-dag严格无环)调用 [`DocModelBuilder::buildFromSession`](docgen.md#arch-quality-docgen)，以 `DocItemEntry::CanonicalPath` 和片段序号关联 `DocMarkdown` 中的用例。注释提取器由外层注入。提取约定未定时保留文档测试为未接入状态，不能把缺少提取器记作测试通过。

进程参数回归分别走直启和外部运行器，测试桩须依次读到 `"a b"`、`""`、`"--"` 三个尾部参数。`--list`、`--no-run` 和诊断验证路径不得启动测试桩。

## 核心类与核心接口

```cpp
namespace ink::testing
{
    enum class TestSuiteKind : std::uint8_t
    {
        Unit,
        Integration,
        DocTest,
        CompileFailUi,
    };

    enum class TestStatus : std::uint8_t
    {
        Passed,
        Failed,
        TimedOut,
        Skipped,
        Crashed,
    };

    struct TestCaseDescriptor
    {
            std::string PackageName;
            std::string CanonicalTestName;
            TestSuiteKind Kind = TestSuiteKind::Unit;
            bool ExpectTrap = false;
            bool Ignored = false;
            std::string SourcePath;
            core::SourceRange Span;
    };

    struct TestCaseOutcome
    {
            TestCaseDescriptor Descriptor;
            TestStatus Status = TestStatus::Passed;
            std::uint64_t DurationMicros = 0;
            std::string CapturedStdout;
            std::string CapturedStderr;
            std::optional<std::string> FailureSummary;
    };

    struct TestRunRequest
    {
            workspace::BuildPlanOptions BuildOptions;
            std::vector<std::string> Filters;
            std::vector<std::string> HarnessArgs;
            bool ExactFilter = false;
            bool RunUnit = true;
            bool RunIntegration = true;
            bool RunDocTests = true;
            bool RunCompileFailUi = false;
            bool CompileOnly = false;
            bool ListOnly = false;
            bool NoCapture = false;
            bool FailFast = false;
            bool IncludeIgnored = false;
            bool OnlyIgnored = false;
            std::uint32_t TestThreads = 0;
            std::uint64_t TimeoutMillis = 60'000;
            std::optional<std::string> ExternalRunnerPrefix;
            std::optional<std::string> ReportOutputPath;
    };

    // [OPEN] 测试发现扩展点：待语言规范定稿测试标记协议后接入具体实现。
    class TestDiscoveryHook
    {
        public:
            virtual ~TestDiscoveryHook() = default;
            virtual std::vector<TestCaseDescriptor> discoverUnitTests(const sema::SemaSession& Session, std::span<const sema::ModuleId> Modules) const = 0;
    };

    class TestReporter
    {
        public:
            virtual ~TestReporter() = default;
            virtual std::string formatSummary(std::span<const TestCaseOutcome> Outcomes) const = 0;
    };

    class TestRunner final
    {
        public:
            TestRunner(const workspace::WorkspaceGraph& Graph, workspace::ArtifactCacheStore& Cache, core::DiagnosticEngine& Diagnostics, const TestDiscoveryHook& Discovery, const docgen::DocCommentExtractor* Extractor = nullptr);

            std::expected<std::vector<TestCaseOutcome>, core::Diagnostic> execute(const TestRunRequest& Request);

        private:
            const workspace::WorkspaceGraph& Graph;
            workspace::ArtifactCacheStore& Cache;
            core::DiagnosticEngine& Diagnostics;
            const TestDiscoveryHook& Discovery;
            const docgen::DocCommentExtractor* Extractor = nullptr;
    };
} // namespace ink::testing
```
