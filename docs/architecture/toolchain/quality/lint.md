# `ink-lint` 扩展静态分析与自动修复

- **源码路径**：`src/include/ink/toolchain/lint/`（`lint_pass.h`、`lint_pass_manager.h`、`fixit_engine.h`）、`src/lib/toolchain/lint/`、`src/tools/ink-lint/`

---

### arch-quality-lint

**高阶静态分析规则引擎与 `FixIt` 自动修复** `[PARTIAL]`

## 与 `ink::sema` 内建 Lint 的职责划分

- **核心语义告警**（`INK-S9001`–`INK-S9016`）、词法抑制栈 `LintScopeStack` 及 `#[allow(...)]` 传播规则以 [`arch-sema-lint-allow`](../../sema/diagnostics.md#arch-sema-lint-allow) 为唯一事实来源（SSOT）。
- **`ink::lint`** 在 Sema 完成并产出只读 `HirModule` 后运行，专注高阶工程检查与代码改进建议，不增加常规编译热路径开销；读取 [`HirFuncBody::InheritedAllowLintMask`](../../sema/diagnostics.md#arch-sema-lint-allow)（识别 `#[allow(all)]`）与 [`AppliedAttrRecord::RawLintNameStrs`](../../inkmeta/schema.md#arch-inkmeta-container) 进行规则过滤。外部规则名如何在不触发 [`INK-S9014`](../../sema/diagnostics.md#语义告警与-lint-表-ink-s9000)（`unknown_lint`）的前提下向 `#[allow(...)]` 声明属 [工具链未决议题](../README.md#arch-toolchain-prereqs)（`[OPEN]`），未定稿前外部规则统一通过 CLI `-A`/`-W`/`-D` 及配置文件控制。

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
| `-A <RULE>` / `-W <RULE>` / `-D <RULE>` | 允许、告警或升格为错误（退出码 `1`），覆盖规则默认级别 |
| `--fix` | 应用标记为 `MachineApplicable == true` 的自动修复建议 |
| `--fix-dry-run` | 计算并打印将应用的修复 Diff，不改写磁盘 |
| `--allow-dirty` | 允许在存在未提交 VCS 改动的工作区执行 `--fix` |
| `--list-rules` | 以文本或 JSON 列出全部已注册扩展 Lint 规则与默认级别 |

## 自动修复安全不变量（`FixItEngine`）

1. 所有 `core::TextEdit` 在应用前按 `(FilePath, Span.Begin)` 排序并执行重叠检测；若同文件存在区间重叠且不可合并，立即放弃写盘并报 [`INK-L0004`](../diagnostics.md#质量文档ffi-与生态工具诊断码表-ink-l)。
2. 跳过来源位于 `DeclOrigin::ExpansionChain`（宏/`@decorator`/拼接生成代码）内部的自动改写，避免损坏手写调用点。
3. 原子写回文件后可选执行一次重验证（重新解析/检查受改写包），验证失败自动回滚临时快照。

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

    class LintPass
    {
        public:
            virtual ~LintPass() = default;
            virtual std::span<const LintRuleMetadata> declaredRules() const noexcept = 0;
            virtual void analyze(const sema::SemaSession& Session, const hir::HirModule& Module, std::vector<LintFinding>& OutFindings) = 0;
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

    class FixItEngine final
    {
        public:
            static std::expected<std::size_t, core::Diagnostic> applyFixes(std::span<const LintFinding> Findings, bool DryRun, bool AllowDirtyWorkspace);
    };
} // namespace ink::lint
```
