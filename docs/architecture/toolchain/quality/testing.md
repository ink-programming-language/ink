# `ink-test` 测试发现、编译失败校验与并发运行器

- **源码路径**：`src/include/ink/toolchain/testing/`（`test_descriptor.h`、`test_runner.h`、`test_reporter.h`）、`src/lib/toolchain/testing/`、`src/tools/ink-test/`

---

### arch-quality-testing

**四类测试执行架构、测试发现与 UI 诊断码校验** `[DONE]`

## 四类测试模式

`ink-test` 在构造 `TestRunner` 前，将 `TestRunRequest` 中的类别选择按下表写入 `BuildOptions`，调用 [`WorkspaceResolver::resolve`](../workspace/scheduler.md#arch-workspace-scheduler)。列表与执行共用[文件归属](../workspace/manifest.md#arch-workspace-test-roots)和[测试依赖图](../workspace/manifest.md#arch-workspace-dev-dependencies)。测试器直接消费[对应测试图](../workspace/scheduler.md#arch-workspace-test-graphs)，不再扫描磁盘。

| 测试类别 | 请求字段 → `BuildPlanOptions` 字段 | 输入与执行方式 |
| --- | --- | --- |
| 包内单元测试（`Unit`） | `RunUnit` → `BuildUnitTests` | [发现测试函数并生成测试桩](#arch-quality-unit) |
| 包外集成测试（`Integration`） | `RunIntegration` → `DiscoverIntegrationTests` | 按[独立测试包](#独立测试包)逐根编译并运行，经 `.inkmeta` 访问被测包公开 API |
| 文档测试（`DocTest`） | `RunDocTests` → `BuildDocTests` | 由 [`ink::docgen`](docgen.md#arch-quality-docgen) 提取片段，各自按独立下游包编译运行，无需发现集成测试文件 |
| 诊断测试（`CompileFailUi`） | `RunCompileFailUi` → `DiscoverUiTests` | 将[每一组文件](#arch-quality-ui-discovery)交给一次独立的 [`CompilerDriver`](../driver/inkc.md#arch-driver-inkc) 请求，开启 [`--verify-diagnostics`](#arch-quality-verify) |

### arch-quality-unit

**包内单测发现与运行桩** `[DONE]`

1. 读取[单测版本的输入](../workspace/scheduler.md#arch-workspace-test-graphs)。`TestDiscoveryHook::discoverUnitTests` 的 `Modules` 传入被测包的全部模块。从[单测索引](../../sema/emission.md#单测函数的可达性) `Session.unitTests()` 取得完整清单，按定义模块和展开序排列。规范名称由模块路径、`unit` 和函数名以 `::` 连接。同一名称有多项时附加各自在模块内的展开序号。按请求模块与用例名筛选时保留原编号。
2. 从索引复制 `DispatchSymbol` 和 `Ordinal` 到 `TestCaseDescriptor::UnitDispatchSymbol` 和 `UnitOrdinal`。在原会话内将函数身份转为[稳定声明键](../../inkmeta/schema.md#arch-inkmeta-identity)，连同来源和名称写入发现记录。不能跨会话传递 `DefId`。
3. `TestRunner` 为单测合成独立的可执行根包，按 [`basic-program-entry`](../../../semantic/01-basic-concepts.md#basic-program-entry) 生成接收参数的入口。以固定的被测包为直接依赖，按分派符号在该代的 [`RuntimeSymbol`](../../inkmeta/schema.md#arch-inkmeta-link) 中核对提供方与签名，用 [`EntityRef`](../../inkmeta/schema.md#arch-inkmeta-identity) 恢复本会话的调用目标，生成传入用例序号的直接调用。该绑定仅用于合成桩，不向源码开放私有声明。被测包自身的 `main` 不参与[根包入口选择](../../sema/emission.md#程序入口的选择)。按用例分别启动进程，结果按[测试进程事件](#测试进程事件)判定。

**发现清单与构建代**

在请求生成单测版本时，以[中间输出接收器](../../codegen/driver.md#arch-codegen-outputs)的 `onChecked` 收集本轮清单。只在本轮成功交付后，将完整记录、顺序摘要、[输入复验证据](../../inkmeta/schema.md#arch-inkmeta-reuse)和实际依赖代按被测包 `BuildUuid` 存入测试器的缓存。重试或失效时丢弃该轮暂存。用例与桩均由同一份 `UnitDiscovery` 派生，启动前核对被测包与桩所依赖的代。

命中包缓存但需要补做发现时，对相同输入运行[只检查流程](../workspace/scheduler.md#arch-workspace-check)。先复核输入和依赖，再用该代保留的摘要比对完整有序清单。缺少该代证据、序号或来源不符时，用接收器重新生成被测包和匹配的桩。不以分派符号同名或签名未变推断编号相同。

回归时让源模块中的 `#[test] func smoke() -> void { checkLocal(); }` 调用同模块私有函数 `checkLocal`，再用[测试专用模块](../workspace/manifest.md#arch-workspace-test-roots)导入开发依赖并声明另一项。同一工程先普通构建，再列举和运行单测，切回普通构建。核对两个用例均可发现、私有函数未被裁掉、只有测试桩提供入口适配器，普通版本未重用单测结果。另测[换用无条件导入](../workspace/manifest.md#arch-workspace-dev-dependencies)和[非法签名](../../../semantic/08-comptime-and-metaprog.md#attr-test)。

另在相同模块的首项前插入一个单测，保持分派符号不变。制造旧包命中但缺发现结果、清单摘要不符和仅按名称过滤三种输入，核对补查不会将新序号发给旧桩。

#### 测试用例配置

`ManifestLoader` 从被测包[清单](../workspace/manifest.md#清单节与字段定义)读入 `TestCasePolicies`，每个键是 `--list` 所用的完整 `CanonicalTestName`。例如模块 `P` 中有两个有效的[测试函数](../../../semantic/08-comptime-and-metaprog.md#attr-test) `slow` 和 `bounds`，可写如下配置。

```toml
[test.cases."P::unit::slow"]
ignored = true

[test.cases."P::unit::bounds"]
expect-trap = true
```

`ignored` 和 `expect-trap` 均为可省略的布尔项，未提供时取 `false`。前者控制选取，后者仅适用于会启动测试进程的类别。按[单测名](#arch-quality-unit)、[集成与文档用例名](#独立测试包)或 [UI 名](#arch-quality-ui-discovery)校验键。清单中的重复键及不符合规范用例名结构的键直接报错。本次请求类别发现完成后、名称筛选前，对应键必须唯一命中一项，未知、歧义或给 UI 启用陷阱期望时报 [`INK-W0002`](../diagnostics.md#工程与工作区诊断码表-ink-w)，不能因为过滤掉该项而跳过校验。未请求的类别不为校验键额外发现源码。

将两项写入 `TestCaseDescriptor`。缓存仅复用原始发现结果，每次按当前配置重新绑定。列举与运行均默认排除忽略项，按[筛选选项](#命令行语法与参数表)纳入后仍保留原编号和规范名。用上例对照默认、`--ignored`、`--include-ignored` 和精确筛选的结果。再只改配置复用构建代，重命名测试后保留旧键，核对新配置生效及旧键失配。

### arch-quality-ui-cases

**UI 用例交接与隔离** `[DONE]`

外层将[发现结果](#arch-quality-ui-discovery)填入 `TestRunRequest::UiCases`。已完成发现时交付实际列表，包括空列表。未接入发现时保留 `std::nullopt`，请求了 UI 的这部分不能记为通过。每个 `UiCaseInput` 持有独立的描述与驱动请求。用例文件不追加到普通包或集成测试包。

测试器按 `CanonicalTestName` 筛选。列举和执行共用同一批描述，`--list` 不执行诊断验证。执行时每例单独调用[诊断验证](#arch-quality-verify)，组内文件一起检查，期望不能跨用例匹配。`--no-run` 仍完成这项检查。

先向组件注入一项单文件负例和一项双文件负例，交换两项顺序后结果应一致。再用下表中的默认布局运行 `ink-test --ui --list`，核对恰好两项全名。让 `bad.ink` 用 `import pair.helper;` 成功访问 `helper.ink` 中的公开声明后触发预期错误。`ink-test --ui` 应通过，故意改错一项期望后只有该项失败。普通构建两轮均成功。另测 `ink test --list` 不含 UI 用例，`ink-test --ui --exact MyPackage::ui::pair` 只选中双文件用例。

### arch-quality-ui-discovery

**UI 分组与编译请求** `[DONE]`

仅在请求包含 `--ui` 时执行 UI 发现。工作区模型按 [`ui-tests` 配置与文件归属](../workspace/manifest.md#arch-workspace-test-roots)取得 `PackageNode::UiRootDir` 和 `UiSourceFiles`，按相对路径组成 `UiGroups`。根下的每个源码文件独立成组。每个含源码的一级子目录递归合为一组，即使只含一份源码也按目录映射。

| 示例输入 | `UiSourceGroup::PackageName` 与包根 | `CanonicalTestName` |
| --- | --- | --- |
| `ui/invalid_move.ink` | 取文件名去掉扩展名的 `invalid_move`，`RootDir` 记 UI 根 | `MyPackage::ui::invalid_move` |
| `ui/pair/bad.ink`、`ui/pair/helper.ink` | 取一级目录名 `pair`，`RootDir` 为 `ui/pair` | `MyPackage::ui::pair` |

组名采用合法的 NFC 包名段。若组名与该请求的依赖包名冲突，按[同名包冲突](../diagnostics.md#工程与工作区诊断码表-ink-w)处理。非法名称或同一被测包内重名（如同时有 `pair.ink` 和 `pair/` 下的源码）在发现时报 [`INK-W0008`](../diagnostics.md#工程与工作区诊断码表-ink-w)。文件别名交给[物理身份核验](../workspace/manifest.md#arch-workspace-source-identity)。`Descriptor.PackageName` 取被测包名，规范名称由被测包名、`ui` 和组名以 `::` 连接。`SourcePath` 指向单文件或组内按包相对路径排序的首个文件，仅供报告。

将 `UiSourceGroup` 的包名、全部 `SourceFiles` 填入 `Compile.PackageOptions` 的 `PackageName`、`SourceFilePaths`。根下直属文件不指定包根，走[单文件映射](../driver/inkc.md#arch-driver-package-roots)。目录组显式指定 `PackageRootDir = RootDir`。执行所选用例前，按所属包的 [`CompileFailUi` 测试图交接](../workspace/scheduler.md#arch-workspace-test-graphs)填入配置与依赖，置 `Compile.VerifyDiagnostics = true`，不附带发射请求。让两例之间的依赖清单切换到同名新代，验证失效结果不进入[诊断验证](#arch-quality-verify)。

## 命令行语法与参数表

> 公共选项见 [公共 CLI 契约](../diagnostics.md#arch-toolchain-cli-common)；工作区选择参数沿用 [`arch-workspace-cli`](../workspace/scheduler.md#arch-workspace-cli)；目标选项沿用 [`arch-driver-inkc`](../driver/inkc.md#arch-driver-inkc)。

```text
ink-test [OPTIONS] [FILTER...] [-- HARNESS_ARGS...]
```

| 参数 | 说明 |
| --- | --- |
| `<FILTER...>` | 按规范测试路径子串过滤（配合 `--exact` 切换全名精确匹配） |
| `--unit` / `--integration` / `--doc` / `--ui` | 未指定类别时启用 `unit`、`integration` 和 `doc`。指定后仅启用所选类别的并集 |
| `--no-run` | 仅编译测试目标与合成桩，不启动测试进程 |
| `--list` | 输出全部匹配用例的规范名称清单并退出 |
| `--test-threads <N>` | 并行执行测试用例的并发度（独立于构建并发度 `-j`） |
| `--nocapture` | 请求实时透传测试进程两路输出，结合[通道预检](#测试输出与捕获)使用 |
| `--capture-stdout <PATH>` / `--capture-stderr <PATH>` | 显式将对应测试进程流捕获至指定文件，覆盖该路的透传 |
| `--timeout-ms <N>` | 单测试用例强制超时毫秒数（默认 `60000`） |
| `--fail-fast` | 首个用例失败后立即取消其余队列 |
| `--include-ignored` / `--ignored` | 包含或仅运行被忽略的用例 |
| `--runner <CMD>` | 指定交叉测试外部运行器前缀（如 `qemu-aarch64`） |
| `-- HARNESS_ARGS...` | 按[参数透传](../diagnostics.md#响应文件与参数透传)逐项写入 `TestRunRequest::HarnessArgs`。仅在启动测试进程时按原顺序附在测试桩参数末尾，外部运行器前缀置于测试程序路径之前。不得拼接成命令字符串或交给编译器重新解析 |
| `--format <pretty\|terse\|json\|junit>` / `--output-report <PATH>` | 控制终端输出格式及 JUnit XML / JSON 报告落盘路径；任一用例失败报 [`INK-L0005`](../diagnostics.md#质量文档ffi-与生态工具诊断码表-ink-l)，批次结果见[公共退出规则](../diagnostics.md#arch-toolchain-cli-common) |

### arch-quality-verify

**诊断验证协议** `[DONE]`

`--verify-diagnostics` 由[编译器驱动](../driver/inkc.md#arch-driver-inkc)内的 `UiDiagnosticVerifier` 实现。`ink::testing` 通过 `CompilerDriver` 调用，不形成驱动对测试库的反向依赖。执行到足以收集诊断的阶段，最深至 Sema，禁用同包复用、生成代码和发布产物。不能与显式发射请求组合。

1. 驱动按文件收集本轮[词法器交付的行注释范围](../../frontend/tokenizer.md#arch-frontend-line-comments)，即使分词失败也将已收集的范围传给 `parseExpectations`。仅从这些范围读取 `// expected-<error|warning|note> <INK-code> @<行>:<列>..<行>:<列> [消息子串]`，一条注释对应一项，文件取注释所在文件。行和列从 1 开始，列以原文 UTF-8 字节计，范围左闭右开，位置须落在码点边界。行末剩余文本去掉两端空白后为可选的字面消息子串。例如 `// expected-error INK-S0230 @4:8..4:11` 要求第 4 行从第 8 字节起的三个字节。
2. 对最终交付的源码诊断，按同一 `SourceManager` 内的 `SourceId`、主范围、[有效级别](../diagnostics.md#arch-core-diagnostic-severity)、由 `DiagnosticKind` 取得的诊断码及可选消息条件一对一匹配。用完整匹配处理同码重复项，不能让一条实际诊断满足两项期望。附属位置不作为独立诊断。覆盖中文标识符、同一行两处同码、跨行范围和零宽位置。A、B 两文件在相同范围各期望一次同码诊断时，两条实际诊断都来自 B 必须判为不匹配。
3. 所有期望与实际诊断恰好匹配时，即使含预期编译错误也按验证成功返回。标记无效、少报、多报或错位均报 [`INK-D0012`](../diagnostics.md#驱动与链接诊断码表-ink-d)。参数、I/O、[目标能力失败](../driver/inkc.md#arch-driver-emit-plan)、损坏依赖与内部错误不参与匹配，按[公共退出规则](../diagnostics.md#arch-toolchain-cli-common)处理。

回归用第一行 `// expected-error INK-T0005 @2:1..2:3` 和第二行 `0b` 匹配[缺失进制数字](../../frontend/tokenizer.md#诊断与词法规则的对应关系)。把标记挪到 `0b` 后方并保持错误位置不变，应因缺少期望而验证失败。另在字符串和块注释中各放一份相同文本，核对提取结果为空。[全局校验](../../../Ink-Lexical-Rules.md#1-源文本编码与全局校验)的非法字节用词法组件直接验证诊断及范围。

```cpp
namespace ink::toolchain::driver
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
            static std::expected<std::vector<ExpectedDiagnosticSpec>, core::Diagnostic> parseExpectations(core::SourceId Source, std::span<const core::SourceRange> LineComments, const core::SourceManager& Sources);
            static std::expected<void, core::Diagnostic> verify(std::span<const ExpectedDiagnosticSpec> Expected, std::span<const core::Diagnostic> Actual, const core::SourceManager& Sources);
    };
} // namespace ink::toolchain::driver
```

## 文档测试与进程验收

`TestRunner` 通过[直接库依赖](../README.md#工具链模块依赖-dag严格无环)调用 [`DocModelBuilder::buildFromSession`](docgen.md#arch-quality-docgen)，将本次请求的 `Extractor` 传给构建器，无法取得[正文输入](docgen.md#arch-quality-doc-links)时报告提取失败。从 `DocBody::Markdown` 按下述显式模式提取代码。

进程参数回归分别走直启和外部运行器，测试桩须依次读到 `"a b"`、`""`、`"--"` 三个尾部参数。`--list`、`--no-run` 和诊断验证路径不得启动测试桩。

### 独立测试包

- `IntegrationSourceFiles` 中的每个文件都是一个集成根。用被测包名、`integration` 和相对 `IntegrationRootDir` 的规范路径以 `::` 连接，保留子目录、`/` 和扩展名，例如 `P::integration::net/open.ink`。逐根按[单文件输入](../driver/inkc.md#arch-driver-package-roots)组装，不把相邻根加入同一个包。
- 文档片段由 Markdown 围栏的信息串显式选入。`ink program` 将正文作为完整模块。`ink statements` 将语句放入合成的 `func main() -> i32`，在正常落出处返回 `0`。需要模块级前缀时，以围栏内独占一行的行注释 `// ink-body` 分界，此行前的导入与声明保留在模块层，后面的内容进入函数体。只认词法上独立的分界注释，不拆字符串或块注释。重复分界或与所选模式冲突时报片段生成错误，不以试编译失败触发另一种包装。未声明模式的 `ink` 围栏只用于展示，不计作通过的测试。
- 文档用例名以 `::` 连接 `DocItemEntry::CanonicalPath`、`doc`、`StableDeclKeyBytes` 的小写十六进制串和该声明中从 0 开始的测试围栏序号，区分同名重载。为每例建立独立合成根模块，不把注释所在的物理文件重新登记为测试包根。用[提取时的行映射](docgen.md#arch-quality-doc-links)将每段原文及字节范围映回对应注释，保留[调用记号的来源包和文件基准](../../../semantic/08-comptime-and-metaprog.md#ct-limits-io)。执行包身份见[测试图装配](../workspace/scheduler.md#arch-workspace-test-graphs)。合成外壳单独标记，以围栏为关联来源，不把生成的偏移当成原文。
- 两类用例在筛选前分别用规范名派生合法的内部包名，对源码中的名称、依赖名和已分配名做冲突检查，冲突时按规范名排序依次试用数字后缀。其他合成辅助名也避开已有绑定。每项沿用[下游测试图](../workspace/scheduler.md#arch-workspace-test-graphs)，独立请求可执行目标，按[程序入口](../../../semantic/01-basic-concepts.md#basic-program-entry)校验，逐项隔离产物和进程。不能为解决冲突而重命名入口或用户声明。

令 `tests/a.ink` 和 `tests/b.ink` 各提供一个入口，两者均可运行。将两个入口放进同根应失败。令被测包 `P` 公开根函数 `run`，另测 `ink statements` 前缀里的 `import P;` 和正文中的 `P.run();`，改用 `ink program` 并提供入口。对照 `--list` 与 `--exact`，使多字节注释中的调用出错，核对行列和两个重载的归属。

### 测试进程事件

每次启动为本例创建独立的二进制事件管道，父端保留读端，目标运行库通过测试启动环境中的 `INK_TEST_EVENT_FD`（文件描述符）或 `INK_TEST_EVENT_HANDLE`（原生句柄）取得该次启动的写端。按目标平台传递一个十进制值，不继承宿主的旧值。启动后父端关闭写端，其他并行用例不继承它。只有[运行库陷阱入口](../../codegen/emit.md#aot-运行时入口)发送事件，格式为四字节 ASCII `TRAP` 后接四字节小端[陷阱原因码](../../hir/nodes.md#arch-hir-exprs)。`--runner` 应原样转交目标事件和目标终止原因，运行器自身状态另报。通过该通道识别陷阱，不从 stdout、stderr、退出码或信号猜测。运行器无法区分目标结果和自身失败时，不认定预期陷阱。

收集终止状态与本例事件，管道等待受同一超时限制。正常返回零且无陷阱事件时，仅普通用例通过。确认目标因陷阱终止且恰有一条完整、合法、匹配的事件时，仅 `ExpectTrap` 用例通过，在 `TrapReason` 保留原因。超时优先归 `TimedOut`。运行器失败、目标崩溃、非零正常返回、事件残缺、重复或与终止状态矛盾都不能通过。在[只列举或只编译](#命令行语法与参数表)时不作进程结论。分别模拟真实陷阱、输出伪造的 `TRAP` 文本、正常返回、运行器崩溃、超时和两例并发，核对原因与所属用例。

### 测试输出与捕获

按[公共通道契约](../diagnostics.md#arch-toolchain-cli-common)预检。机器报告 `json` 或 `junit` 在未指定 `--output-report` 时占用 stdout，落盘后只释放 stdout。结构化诊断仍占用 stderr。`--nocapture` 请求的每一路若未单独重定向，则检查同名通道能否透传。显式捕获文件与报告、日志及另一路捕获文件须相互独立。未请求透传也未重定向的输出由运行器按用例捕获。并行时按用例分别收集每一路，写入同一捕获文件的各例按发现次序整段写出。

`TestRunner::execute` 将已开始批次的用例结果及取消标志写入 `TestRunResult`，不能用首项用例错误替换整个结果。`TestReporter` 根据 `TestRunResult` 中已提交的用例和取消标志封口。取消时 JSON 用 `cancelled`、`complete` 字段，JUnit 在套件属性中表达同一状态，未运行项不记作通过。`--list` 与 `--no-run` 分别使用 `Listed`（`"listed"`）与 `Compiled`（`"compiled"`）非结论状态，不计入 `passed`/`failed`；JSON 报告同时附带 `kind`、`ignored`、`expect_trap`、源码定位（`source_path`/`byte_begin`/`byte_end`/`line`/`column`，行号基于 `core::computeLineStarts`）以及 `executable`/`args`（若已产出可执行测试桩）。`--fail-fast` 不能遮蔽已提交的失败。验证 `--nocapture --format json --error-format json` 在启动前拒绝，再加 `--output-report report.json` 仍有 stderr 冲突，补 `--capture-stderr test.err` 后可执行。换成 JUnit 和 SARIF，分别捕获两路并发多行文本，核对结构完整。

## 核心类与核心接口

```cpp
namespace ink::toolchain::testing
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
        Listed,
        Compiled,
    };

    struct TestCaseDescriptor
    {
            std::string PackageName;
            std::string CanonicalTestName;
            TestSuiteKind Kind = TestSuiteKind::Unit;
            std::string UnitDeclKeyBytes;
            std::string UnitDispatchSymbol;
            std::uint32_t UnitOrdinal = 0;
            bool ExpectTrap = false;
            bool Ignored = false;
            std::string SourcePath;
            core::SourceRange Span;
            std::vector<core::SourceRange> OriginalLines; // 文档测试的原文范围
    };

    struct UnitDiscovery
    {
            std::array<std::uint8_t, 16> BuildUuid{};
            std::unordered_map<std::string, std::array<std::uint8_t, 16>> DependencyBuilds;
            std::string InputDigest;
            std::string OrderedCasesDigest;
            std::vector<TestCaseDescriptor> Cases;
    };

    struct UiCaseInput
    {
            TestCaseDescriptor Descriptor;
            driver::DriverCompileRequest Compile;
    };

    struct TestCaseOutcome
    {
            TestCaseDescriptor Descriptor;
            TestStatus Status = TestStatus::Passed;
            std::uint64_t DurationMicros = 0;
            std::string CapturedStdout;
            std::string CapturedStderr;
            std::optional<std::string> FailureSummary;
            std::optional<std::uint32_t> TrapReason;
            std::optional<std::string> ExecutablePath;
            std::vector<std::string> ExecutionArgs;
    };

    struct TestRunResult
    {
            std::vector<TestCaseOutcome> Outcomes;
            bool Cancelled = false;
    };

    enum class TestReportFormat : std::uint8_t
    {
        Pretty,
        Terse,
        Json,
        JUnit,
    };

    struct TestRunRequest
    {
            workspace::BuildPlanOptions BuildOptions;
            std::optional<std::vector<UiCaseInput>> UiCases;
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
            std::optional<std::string> StdoutCapturePath;
            std::optional<std::string> StderrCapturePath;
            TestReportFormat ReportFormat = TestReportFormat::Pretty;
            core::DiagnosticOutputStyle ErrorStyle = core::DiagnosticOutputStyle::Human;
    };

    class TestDiscoveryHook
    {
        public:
            virtual ~TestDiscoveryHook() = default;
            virtual std::vector<TestCaseDescriptor> discoverUnitTests(const sema::SemaSession& Session, std::span<const sema::ModuleId> Modules) const;
    };

    class TestReporter
    {
        public:
            virtual ~TestReporter() = default;
            virtual std::string formatSummary(const TestRunResult& Result) const = 0;
    };

    class TestRunner final
    {
        public:
            TestRunner(const workspace::WorkspaceGraph& Graph, workspace::ArtifactCacheStore& Cache, core::DiagnosticEngine& Diagnostics, const TestDiscoveryHook& Discovery, const docgen::DocCommentExtractor* Extractor = nullptr);

            std::expected<TestRunResult, core::Diagnostic> execute(const TestRunRequest& Request);

        private:
            const workspace::WorkspaceGraph& Graph;
            workspace::ArtifactCacheStore& Cache;
            core::DiagnosticEngine& Diagnostics;
            const TestDiscoveryHook& Discovery;
            const docgen::DocCommentExtractor* Extractor = nullptr;
    };
} // namespace ink::toolchain::testing
```
