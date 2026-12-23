# `ink-lint` 扩展静态分析与自动修复

- **源码路径**：`src/include/ink/toolchain/lint/`（`lint_pass.h`、`lint_pass_manager.h`、`fixit_engine.h`）、`src/lib/toolchain/lint/`、`src/tools/ink-lint/`

---

### arch-quality-lint

**高阶静态分析规则引擎与 `FixIt` 自动修复** `[DONE]`

## 与 `ink::sema` 内建 Lint 的职责划分

- **核心语义告警**（[告警注册表](../../sema/diagnostics.md#语义告警与-lint-表-ink-s9000)）、词法抑制栈 `LintScopeStack` 及 `#[allow(...)]` 传播规则以 [`arch-sema-lint-allow`](../../sema/diagnostics.md#arch-sema-lint-allow) 为唯一事实来源（SSOT）。
- **扩展清单**。普通编译、IDE 和 `ink-lint` 从同一工具链及工程配置读取可用扩展的前缀与规则名清单。在创建 [`SemaContext`](../../sema/session.md#arch-sema-session) 前调用 [`registerExtensions`](../../sema/diagnostics.md#arch-sema-lint-allow)，失败报 [`INK-D0008`](../diagnostics.md#驱动与链接诊断码表-ink-d) 并拒绝该配置。无扩展时使用空清单。普通编译只需要清单，不执行检查插件。`--lint-profile` 选择运行哪些检查，不改写已登记名称。
- **执行与过滤**。`LintPassManager` 核对 `declaredRules()` 与清单一致，在 Sema 交付只读 `HirModule` 后运行检查。按 `PendingLintFinding::Site` 查询[词法抑制记录](../../sema/diagnostics.md#arch-sema-lint-allow)，仅对未抑制项应用预设和有序覆盖。跨包恢复可从 [`AppliedAttrRecord.RawLintNameStrs`](../../inkmeta/schema.md#arch-inkmeta-container) 读取原名。仅有包级告警或零散属性无法还原整条词法链时，必须从受检包源码重建分析会话。无源码依赖不作为新的扩展检查目标。

回归在同一源码上切换空清单与含 `acme_slow_path` 的清单，检查[缓存复验](../../inkmeta/schema.md#arch-inkmeta-warnings)、编辑器未知名称诊断及嵌套 `#[allow]` 对检查结果的过滤。另测两个扩展申请同一前缀时创建配置失败。

`LintPassManager` 在过滤后将最终级别交给 [Core 诊断](../diagnostics.md#arch-core-diagnostic-severity)。`LintFinding` 只保存交付后的 `Diag`，修复和报告阶段从中读取级别。

| 规则类别（`LintCategory`） | 典型检查示例 |
| --- | --- |
| `Correctness` | 疑似误用裸指针算术、无条件自赋值、可疑 `union` 读写模式 |
| `OwnershipAndPerf` | 大型结构体冗余按值拷贝（建议改为 `&const T`）、循环内重复堆分配、`move` 后无意义重绑定 |
| `FfiBoundary` | `#[repr("C")]` 结构体隐式尾填/中部空洞告警、跨 C ABI 传递过大聚合体 |
| `StyleAndComplexity` | 过深嵌套、未精简布尔表达式、可合并的 `if`/`switch`、冗余 `comptime(...)` |

## 命令行语法与参数表

> 公共选项见 [公共 CLI 契约](../diagnostics.md#arch-toolchain-cli-common)；工作区选择参数（`-p`、`--workspace`、`--features`、`-j` 等）沿用 [`arch-workspace-cli`](../workspace/scheduler.md#arch-workspace-cli)；目标选项沿用 [`arch-driver-inkc`](../driver/inkc.md#arch-driver-inkc)。

```text
ink-lint [OPTIONS]
```

| 参数 | 说明 |
| --- | --- |
| `--lint-profile <default\|pedantic\|perf\|ffi\|all>` | 启用的扩展规则集预设（默认 `default`）。解析预设后以对应规则初始化 `LintPassManager`，再应用有序规则覆盖。`--profile` 仍按[工作区选项](../workspace/scheduler.md#arch-workspace-cli)解析，例如 `ink lint --profile release --lint-profile perf` |
| `-A <RULE>` / `-W <RULE>` / `-D <RULE>` | 允许、告警或升格为[错误](../diagnostics.md#arch-core-diagnostic-severity)，覆盖规则默认级别 |
| `--migrate-member-access <SNAPSHOT>` | 进入[成员访问迁移](#arch-quality-member-migration)，读取旧分析器导出的绑定快照。默认只给出建议，可配合 `--fix-dry-run` 或 `--fix` |
| `--fix` | 应用标记为 `MachineApplicable == true` 的自动修复建议 |
| `--fix-dry-run` | 计算并打印将应用的修复 Diff，不改写磁盘 |
| `--allow-dirty` | 允许在存在未提交 VCS 改动的工作区执行 `--fix` |
| `--list-rules` | 以文本或 JSON 列出全部已注册扩展 Lint 规则与默认级别 |

### arch-quality-member-migration

**成员访问迁移入口** `[DONE]`

`ink-lint --migrate-member-access <SNAPSHOT>` 在常规 `LintPassManager` 之前分流。旧源码可能无法通过新版检查，迁移入口可以直接从原文和[旧版绑定快照](../../sema/check.md#arch-sema-migration-input)开始。旧分析器由迁移方单独运行，当前工具不执行快照指定的程序。

1. 调用方固定本次源码、依赖和配置，向 `MemberMigration::plan` 提供当前输入摘要和 `Recheck` 回调。导入时先核对版本、输入和原文访问符。只在本次选中的可编辑源码上构造候选。无法验证的项保留原因和定位，生成代码指回展开位置，均不生成可自动应用的编辑。
2. 将[成员访问检查](../../sema/check.md#arch-sema-member-migration)给出的候选合并为一组。`Recheck` 按原文区间将试改写入内存副本，从新会话重新检查受影响包和调用方，向传入的观察器交付新版绑定。对只有判空链、没有可替换点号的输入也用空编辑复核，以提示绑定变化。回调不得写入源码或发布产物。语义检查失败时只给出提示。剔除绑定不一致的访问链后，须对余下的整组编辑重新验证，直至没有编辑或全部通过。
3. 仅把最终通过的整组编辑作为一份 `MachineApplicable` 建议提交给 [`FixItEngine`](#自动修复安全不变量fixitengine)。将 `MigrationInputs` 与原始文件版本绑定到本次 `FixBatch`，预览和应用共用这份批次。不得拆开应用。

先用两份记录区分 `p.add(1)` 的指针方法与所指对象方法。再用固定旧分析器产生真实快照。对一个在新版中必须写成 `p->m()` 的旧调用，核对原文不能通过新版检查，迁移预览只改访问符且不写盘，应用后仍调用原方法。覆盖同名扩展、嵌套判空、双重指针、接口指针、智能指针、泛型实例和动态成员名。分别测试缺记录、改配置、替换依赖、实例冲突、生成代码和预览后改源文件，确认不自动改写。仅有夹具时保留真实迁移验收。

## 自动修复安全不变量（`FixItEngine`）

1. 调用方将已验证的建议及其原始输入封装为 `FixBatch`。`FileDigests` 按规范路径保存编辑前完整字节的摘要，`Inputs` 固定用于生成建议的源码、依赖代及配置。试改时以本次原文为基准，按文件和 `Span.getBegin()` 排序，检查区间有效且能够无冲突合并。不可合并的重叠、输入失效或不符合[工作区写入条件](#命令行语法与参数表)时放弃写盘，按[不安全编辑](../diagnostics.md#质量文档ffi-与生态工具诊断码表-ink-l)报告。`--allow-dirty` 只豁免 VCS 状态检查。
2. 仅应用 `MachineApplicable` 建议。跳过[展开来源](../../sema/session.md#arch-sema-session)中的生成代码，涉及它的整组编辑不得只提交可定位部分。预览与写入使用同一基线校验，预览不创建写入临时文件。
3. 在写入前为所有目标暂存新内容与恢复副本。通过 `ValidateInputs` 复核整批输入，按各文件的原始版本做条件替换，每次提交记录原版本、新版本、恢复副本及完成状态。替换中检查后续输入时将本批已提交的文件与新版本核对。不能保证针对原版本提交时，停止自动应用。
4. 整组写完后可由 `Recheck` 复验。任一替换或复验失败时按日志逆序恢复，仅恢复仍为本批写入版本的文件。已被其他写入者更改或恢复失败的文件保留现场和恢复副本，在诊断中列出路径与未完成状态。全部提交或恢复完毕才清理对应日志和暂存。单文件的原子替换不保证多文件同时可见。

验收在两文件迁移预览后修改未编辑的依赖，在第二个文件替换时注入失败，在可选复验失败前让外部编辑器改写第一个文件，分别检查写入数、恢复内容及未完成清单。

## 核心类与核心接口

```cpp
namespace ink::lint
{
    enum class LintCategory : std::uint8_t
    {
        Correctness,
        OwnershipAndPerf,
        FfiBoundary,
        StyleAndComplexity,
    };

    enum class LintLevel : std::uint8_t
    {
        Allow,
        Warn,
        Deny,
    };

    struct LintRuleMetadata
    {
            std::string_view RuleName;
            LintCategory Category = LintCategory::Correctness;
            LintLevel DefaultLevel = LintLevel::Warn;
            std::string_view Summary;
    };

    struct FixSuggestion
    {
            std::string Message;
            bool MachineApplicable = false;
            std::unordered_map<std::string, std::vector<core::TextEdit>> FileEdits;
    };

    struct LintFinding
    {
            std::string RuleName;
            core::Diagnostic Diag; // 诊断码使用 INK-L0003
            std::vector<FixSuggestion> Fixes;
    };

    struct PendingLintFinding
    {
            sema::ExtensionLintSite Site;
            std::string RuleName;
            core::Diagnostic Diag;
            std::vector<FixSuggestion> Fixes;
    };

    class LintPass
    {
        public:
            virtual ~LintPass() = default;
            virtual std::span<const LintRuleMetadata> declaredRules() const noexcept = 0;
            virtual void analyze(const sema::SemaSession& Session, const hir::HirModule& Module, std::vector<PendingLintFinding>& OutFindings) = 0;
    };

    class LintPassManager final
    {
        public:
            void registerPass(std::unique_ptr<LintPass> Pass);
            void setRuleLevel(std::string_view RuleName, LintLevel Level);
            std::vector<LintFinding> runOnPackage(const sema::SemaSession& Session, std::span<const std::unique_ptr<hir::HirModule>> Modules);

        private:
            std::vector<std::unique_ptr<LintPass>> Passes;
            std::unordered_map<std::string, LintLevel> LevelOverrides;
    };

    struct MigrationInputs
    {
            std::string PackageName;
            std::string SourceDigest;
            std::string DependencyDigest;
            std::string ConfigDigest;
    };

    class MemberMigration final
    {
        public:
            // 返回本轮语义检查是否通过。请求本身失败时保留原始诊断。
            using RecheckFn = std::function<std::expected<bool, core::Diagnostic>(const FixSuggestion& Trial, sema::MemberBindingObserver& Observer)>;
            static std::expected<std::vector<LintFinding>, core::Diagnostic> plan(std::string_view SnapshotJson, const MigrationInputs& Inputs, const RecheckFn& Recheck);
    };

    struct FixBatch
    {
            MigrationInputs Inputs;
            std::unordered_map<std::string, std::string> FileDigests;
            std::vector<FixSuggestion> Suggestions;
            std::function<std::expected<bool, core::Diagnostic>(const MigrationInputs&, const std::unordered_map<std::string, std::string>&)> ValidateInputs;
            std::function<std::expected<bool, core::Diagnostic>()> Recheck; // 可为空
    };

    class FixItEngine final
    {
        public:
            static std::expected<std::size_t, core::Diagnostic> applyFixes(const FixBatch& Batch, bool DryRun, bool AllowDirtyWorkspace);
    };
} // namespace ink::lint
```
