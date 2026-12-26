# `ink::sema::diagnostics` 语义诊断码表、SFINAE 分类与 Lint 抑制机制

- **源码路径**：`src/include/ink/sema/diagnostics/`（`sema_diag_emitter.h`、`sfinae_trap.h`、`lint_registry.h`）、`src/include/ink/core/diagnostic/`（`diagnostic.h`、`diagnostic_user.def`、`diagnostic_ice.def`）、`src/lib/sema/diagnostics/`
- **关联规范**：[`gen-two-phase`](../../semantic/07-generics.md#gen-two-phase)、[`attr-model`](../../semantic/08-comptime-and-metaprog.md#attr-model)、[`ct-limits-io`](../../semantic/08-comptime-and-metaprog.md#ct-limits-io)、[`basic-decl-context`](../../semantic/01-basic-concepts.md#basic-decl-context)

---

### arch-sema-diagnostics

**语义诊断域注册（`INK-S`）、参数契约、SFINAE 拦截与完整诊断码表** `[DONE]`

本节是 `ink::sema` 全部诊断码的**唯一事实来源（SSOT）**。所有语义错误、语义告警与语义内部编译器错误（ICE）均复用 [`core::DiagnosticEngine`](../../../src/include/ink/core/diagnostic/diagnostic_engine.h) 与 [`diagnostic.h`](../../../src/include/ink/core/diagnostic/diagnostic.h) 定义的统一诊断管线，严禁在语义阶段使用异常或绕过 `DiagnosticEngine` 直接输出文本。

## 1. `core::DiagnosticDomain` 扩展与编号编码规则

1. **域注册**：在 [`src/include/ink/core/diagnostic/diagnostic.h`](../../../src/include/ink/core/diagnostic/diagnostic.h) 的 `DiagnosticDomain` 中启用预留槽 `Semantic = 0x03`（文本前缀 `"INK-S"`；同步预留 `InkMeta = 0x06` 与 `CodeGen = 0x07`；并同步更新该头文件顶部有关域规划的注释）。
2. **32 位数值编码**：严格沿用现行 `Tokenizer`/`Parser` 约定 `Number = (0x03U << 24) | DecimalCode`：
   - 错误段 `INK-S0001`–`INK-S0970`：`0x03000001U`–`0x030003CAU`（`DiagnosticClass::User`，`DiagnosticSeverity::Error`）；
   - 告警段 `INK-S9001`–`INK-S9023`：`0x03002329U`–`0x0300233FU`（`DiagnosticClass::User`，默认 `DiagnosticSeverity::Warning`，交付见[语义告警策略](#arch-sema-lint-policy)）；
   - ICE 段 `INK-S9901`–`INK-S9905`：`0x030026ADU`–`0x030026B1U`（`DiagnosticClass::InternalCompilerError`，`DiagnosticSeverity::Error`）。磁盘 `.inkmeta` 容器或记录损坏属外部输入错误，归入 `DiagnosticDomain::InkMeta`（[`INK-M0001`–`INK-M0003`](../inkmeta/format.md#arch-inkmeta-diagnostics)，`DiagnosticClass::User`、`HardError`），不作为致命 ICE，以支持丢弃受损会话并从源码重建新 `SemaSession`。
3. **计划补充的 `DiagnosticArgumentName`、`DiagnosticRelatedKind`、无源码行号表与跨文件溯源 `SourceId`**：
   - 在现有 13 个 `DiagnosticArgumentName`（`Character`、`Context`、`Expected`、`Actual`、`Description`、`TypeName`、`SymbolName`、`FunctionName`、`ModuleName`、`ExpectedCount`、`ActualCount`、`Size`、`ActualValue`）基础上，补充 `AttrName`、`LintName`、`FieldName`、`Path`、`AbiName`、`CyclePath`、`LimitValue` 共 7 项（均取 `DiagnosticArgumentType::String` 或 `UnsignedInteger`）。按 `DiagnosticTraits` 逐条注册原则，需要同时承载负值、`u64` 或 256 位宽整数的 `{ActualValue}`（`INK-S0423`、`INK-S0632`、`INK-S0708`、`INK-S0715`、`INK-S0907`、`INK-S9009`、`INK-S9011`）以及可能溢出 64 位整型的 `{Size}`（`INK-S0441`）统一注册为 `DiagnosticArgumentType::String`，`INK-S0465` 的对齐字节数 `{Size}`、`INK-S0908` 与 `{LimitValue}` 注册为 `UnsignedInteger`，`INK-S0965` 的优先级组号注册为 `SignedInteger`。
   - 在现有 `DiagnosticRelatedKind` 基础上，补充 `PreviousDeclaration`、`ConflictCandidate`、`FirstMovedHere`、`DeferBoundHere`、`InstantiationSite`、`ExpansionOrigin`、`AllocationSite`、`BorrowedHere`、`CycleEdge`、`InheritedFrom` 共 10 项，用于附带多点溯源笔记。
   - 在 [`core::SourceManager`](../../../src/include/ink/core/source/source_manager.h) 中计划补充无源码虚拟缓冲区接口 `addSourcelessLineTableBuffer(std::string DisplayPath, std::size_t ByteLength, std::vector<std::size_t> LineStartByteOffsets)`（对应 `SourceBuffer::hasSourceText() == false`，与 `SourceBuffer::lineStarts()` 的 `std::size_t` 契约及 `.inkmeta` [`SourceFileLineTable::ByteLength`](../inkmeta/schema.md#arch-inkmeta-fragments) 对齐，同时在 `SourceBuffer` 暴露 `byteLength()` 并修正 `SourceBuffer::lineNumber(std::size_t ByteOffset)` 改按 `ByteLength` 夹紧而非 `Text.size()`，供 [`StructuredDiagnosticFormatter`](../../../src/include/ink/core/diagnostic/structured_diagnostic_formatter.h) 替代 `text().size()` 做范围校验）；并在 [`core::DiagnosticRelatedInformation`](../../../src/include/ink/core/diagnostic/diagnostic.h) 与 [`core::FormattedDiagnosticNote`](../../../src/include/ink/core/diagnostic/diagnostic_formatter.h) 补充 `core::SourceId Source;` 字段、同步更新 `DiagnosticRelatedInformation::operator==` 与 `FormattedDiagnosticNote::operator==`（`Note.Source` 无效时回退至主诊断的 `DiagnosticEntry.Source`），同步扩展 `DiagnosticBuilder::related(...)` 与 `formatDiagnosticMessage(...)` / `StructuredDiagnosticFormatter`（含将 `formatRelatedMessage` 扩展为按 `Related.Arguments` 格式化上述 10 种新增 `DiagnosticRelatedKind`，且对无源码缓冲区仅输出精确行列号并跳过源码行回显），支持跨文件及 `.inkmeta` 的统一诊断定位。

## SFINAE 可捕获分类与抑制机制

依据 [`gen-two-phase`](../../semantic/07-generics.md#gen-two-phase)，下表每条错误码均标注其 `SFINAE` 策略（`SfinaePolicy` 枚举）：

| 策略值 | 含义与运行机制 |
| --- | --- |
| **`SfinaeEligible`** | 当且仅当在 [`gen-two-phase`](../../semantic/07-generics.md#gen-two-phase) 所列候选的直接代换环境中（已激活 `SfinaeDiagTrap` 栈帧）触发时，由 `SemaDiagEmitter` 拦截并记为候选淘汰原因，不向 `DiagnosticEngine` 提交。一旦离开该环境（包括名义类型 `where` 通过后经 `SfinaeSuspendGuard` 挂起陷阱进入定义体检查），仍作为普通编译错误报告。 |
| **`HardError`** | 绝不可被 SFINAE 吞没：即使发生在 `SfinaeDiagTrap` 窗口内（例如 `TemplateMaxInstantiationDepth` 超限、`ComptimeEvaluator` 资源超限、编译期指针/外部符号禁令、参数包越界、纯未定型浮点非法运算、沙箱 I/O 违约、`compileError`、属性/声明语法上下文违规、模块/布局环等），也立即送往[当前诊断出口](#arch-sema-diagnostic-output)，并沿 `PreviousTrap` 链向上传播 `HasHardError = true` 以中止全部外层候选探测 |

[操作可用性检查](query.md#4-协议能力查询缓存protocolquerycache)返回的不可用原因尚未形成已发出的诊断。只有需要报告时才交给 `SemaDiagEmitter`，不得为能力查询扩大上述拦截窗口。

### arch-sema-candidate-effects

**候选副作用的归属** `[DONE]`

- 每个候选持有独立的 `CandidateDiagnostics`。检查该候选的每一阶段都用 `CandidateEffectScope` 压入同一结果，离开时恢复父候选。仅在可拦截的代入窗口另建 `SfinaeDiagTrap`，结束前用 `takeDiagnostics()` 依次追加失败原因。挂起或恢复陷阱不能改变 `currentCandidate()`。
- `emitWarning` 在[词法过滤](#arch-sema-lint-policy)通过后按 `Kind` 分流。对 [`ct-limits-io`](../../semantic/08-comptime-and-metaprog.md#ct-limits-io) 的 `SemaUserCompileWarning`，直接进入正式告警处理，绕过所有层的 `CandidateDiagnostics::Warnings` 和 `SfinaeDiagTrap`。其余告警在没有当前候选时也直接进入正式处理。有当前候选时，将其余告警写入该候选的 `Warnings`。这些候选私有告警的消息及关联信息须在整次决议中有效。
- [名义类型定义体验证](generics.md#arch-sema-generics-instantiate)使用[仅验证任务](driver.md#arch-sema-candidate-commit)，独立于候选的提交和回滚。其余[实例产物计划](expand.md#arch-sema-decorators)和[实例化待办任务](generics.md#arch-sema-generics-instantiate)按当前候选暂存，连同待去重的键一起隔离，不写正式登记表、声明队列或启动计划。缓存命中须向本次归属重放所需计划和任务，不能因其他候选曾经生成过就跳过。
- 唯一胜者离开本层作用域后，`commitCandidateWarnings` 将缓冲的告警并入父候选或交给[正式告警处理](#arch-sema-lint-policy)，不在调用方重新检查词法掩码。登记器按同一归属合并产物，仅最外层胜出后才按正式键去重并入队。淘汰、歧义、无解或硬错误时只丢弃候选暂存项。失败原因可用于解释决议，[查询读依赖](query.md#arch-sema-query-dependencies)另行保留。

带候选私有告警的查询见[候选查询的提交与回滚](query.md#arch-sema-candidate-results)。展开工作项的诊断接收器见[展开等待与复核](expand.md#arch-sema-expansion-recheck)。

回归时，让候选求值 `Probe[T].Ready` 触发一次 `compileWarning`，再由另一项约束淘汰外层候选。默认策略下当次交付一条 `INK-S9015`。随后命中已完成的同一查询时不追加告警。另测两次独立执行同一调用，保留两条同文告警。将探针改为候选私有告警，验证落选时丢弃，随后普通请求重算时才交付。

另测名义类型通过 `where` 后挂起陷阱，成员装饰器生成 `#[init]`，外层候选却因另一实参淘汰。钩子不能进入启动计划，定义体硬错误仍须报告。

取值回归使用两个模板重载，签名简记为 `inspect[T]() -> T.Item` 和 `inspect[T](x: T) -> T`。对 `const fp = inspect[i32];`，首个候选因缺少 `Item` 被淘汰，第二个可独立定型。再把同一依赖成员错误放到已选重载的函数体内，实例化该体时必须交付硬错误。

### arch-sema-diagnostic-output

**展开尝试与包级诊断交付** `[DONE]`

`SemaDiagEmitter::deliver` 是普通错误与[处理完成的告警](#arch-sema-lint-policy)通往 `DiagnosticEngine::report` 的唯一出口。无活动尝试时直接交付。进入[展开尝试](expand.md#arch-sema-expansion-recheck)时用作用域守卫切换到当前工作项的 `AttemptDiagnostics`，离开时恢复原出口。接收器独占诊断及其参数、位置和关联信息的有效存储，不向包引擎注册额外消费者。ICE 始终直达 `reportICE`。

- `AttemptDiagnostics` 按可重算片段保存有序批次，嵌套尝试在父批次的触发位置留槽。`finishAttempt` 退出守卫后按展开器给出的保留、撤销或提交结果处理各片段。提交时将批次移入父槽或送往包引擎，清空其所有权，不重做候选过滤、级别转换或硬错误登记。
- 只有到达包引擎的记录才参与[整包计数和告警保存](../codegen/driver.md#arch-codegen-driver)。当前查询仍即时观察本尝试的硬错误，隔离试算保存并恢复自己的计数及陷阱状态。重载候选栈不改变诊断出口。

回归让已完成前缀和待重算后缀各执行一次同文 `compileWarning`，后缀暂挂后再成功执行。核对包消费者只收到两条，改用 `-D compile_warning` 时错误数为二。再让最终检查失败，核对该次诊断仍可见。

```cpp
namespace ink::sema
{
    enum class SfinaePolicy : std::uint8_t
    {
        HardError,
        SfinaeEligible,
    };

    struct SuppressedCandidateFailure
    {
            core::DiagnosticKind Kind = core::DiagnosticKind::Unknown;
            core::SourceId Source;
            core::SourceRange Span;
            std::string Summary;
    };

    struct BufferedSfinaeWarning
    {
            core::Diagnostic Diag;
    };

    struct CandidateDiagnostics
    {
            std::vector<SuppressedCandidateFailure> Failures;
            std::vector<BufferedSfinaeWarning> Warnings;
    };

    class CandidateEffectScope final
    {
        public:
            CandidateEffectScope(class SemaDiagEmitter& Emitter, CandidateDiagnostics& Result) noexcept;
            ~CandidateEffectScope() noexcept;
            CandidateEffectScope(const CandidateEffectScope&) = delete;
            CandidateEffectScope& operator=(const CandidateEffectScope&) = delete;

        private:
            class SemaDiagEmitter& Emitter;
            CandidateDiagnostics* PreviousCandidate = nullptr;
    };

    // RAII 作用域守卫，仅在 gen-two-phase 的候选直接代换环境中开启 SFINAE 拦截。
    // 析构时若本帧记录了 HasHardError == true，将其向上传播至 PreviousTrap。
    class SfinaeDiagTrap final
    {
        public:
            explicit SfinaeDiagTrap(class SemaDiagEmitter& Emitter) noexcept;
            ~SfinaeDiagTrap() noexcept;

            SfinaeDiagTrap(const SfinaeDiagTrap&) = delete;
            SfinaeDiagTrap& operator=(const SfinaeDiagTrap&) = delete;

            bool trappedSfinaeFailure() const noexcept;
            bool encounteredHardError() const noexcept;
            std::vector<SuppressedCandidateFailure> takeDiagnostics() noexcept;

        private:
            friend class SemaDiagEmitter;
            friend class SfinaeSuspendGuard;
            class SemaDiagEmitter& Emitter;
            SfinaeDiagTrap* PreviousTrap = nullptr;
            bool HasHardError = false;
            std::vector<SuppressedCandidateFailure> Suppressed;
    };

    // RAII 挂起守卫：在名义类型实例化 where 通过后挂起当前 SFINAE 陷阱（暂置 TopTrap = nullptr），
    // 确保名义类型定义体中的任何错误按 gen-two-phase 升格为不可被外层候选吞没的硬错误；
    // 析构恢复 SavedTrap 时，若挂起期间发射了任何错误，立即置 SavedTrap->HasHardError = true。
    class SfinaeSuspendGuard final
    {
        public:
            explicit SfinaeSuspendGuard(class SemaDiagEmitter& Emitter) noexcept;
            ~SfinaeSuspendGuard() noexcept;

            SfinaeSuspendGuard(const SfinaeSuspendGuard&) = delete;
            SfinaeSuspendGuard& operator=(const SfinaeSuspendGuard&) = delete;

        private:
            class SemaDiagEmitter& Emitter;
            SfinaeDiagTrap* SavedTrap = nullptr;
            std::uint64_t HardErrorsBeforeSuspend = 0;
    };

    struct AttemptDiagnostics;
    enum class AttemptDisposition : std::uint8_t { Retain, Discard, Commit };

    class SemaDiagEmitter final
    {
        public:
            SemaDiagEmitter(core::DiagnosticEngine& Engine, const class LintRegistry& Lints, const class LintScopeStack& ActiveLintScopes, const struct SemaSessionOptions& Options);

            static SfinaePolicy sfinaePolicyOf(core::DiagnosticKind Kind) noexcept;

            // 编译期经 DiagnosticTraits 校验参数个数与类型；若处于 SfinaeDiagTrap 且策略为 SfinaeEligible 则拦截记录而不报出。
            template <core::DiagnosticKind Kind, typename... ArgumentTypes>
            bool emitError(core::SourceId Source, core::SourceRange Span, std::span<const core::DiagnosticRelatedInformation> Related, ArgumentTypes&&... Args);

            // 分流见 arch-sema-candidate-effects。
            template <core::DiagnosticKind Kind, typename... ArgumentTypes>
            bool emitWarning(core::SourceId Source, core::SourceRange Span, std::span<const core::DiagnosticRelatedInformation> Related, ArgumentTypes&&... Args);

            void commitCandidateWarnings(CandidateDiagnostics& Result);
            AttemptDiagnostics* exchangeAttempt(AttemptDiagnostics* Sink) noexcept;
            void finishAttempt(AttemptDiagnostics& Segment, AttemptDisposition Disposition);

            // 变参直接转发至 core::DiagnosticEngine::reportICE<Kind>，满足 DiagnosticTraits 与 [[noreturn]] 契约。
            template <core::DiagnosticKind Kind, typename... ArgumentTypes>
            [[noreturn]] void emitIce(core::SourceId Source, core::SourceRange Span, ArgumentTypes&&... Args);

            CandidateDiagnostics* currentCandidate() const noexcept;
            bool inSfinaeTrap() const noexcept;
            std::uint64_t hardErrorCount() const noexcept; // 供 QueryEngine 在入栈和 finishQuery 时比较硬错误计数

        private:
            friend class CandidateEffectScope;
            friend class SfinaeDiagTrap;
            friend class SfinaeSuspendGuard;
            core::DiagnosticEngine& Engine;
            AttemptDiagnostics* ActiveAttempt = nullptr;
            void deliver(const core::Diagnostic& Entry);
            const LintRegistry& Lints;
            const LintScopeStack& ActiveLintScopes;
            const SemaSessionOptions& Options;
            CandidateDiagnostics* CurrentCandidate = nullptr;
            SfinaeDiagTrap* TopTrap = nullptr;
            std::uint64_t HardErrorCount = 0;
    };
} // namespace ink::sema
```

---

## 自举、会话与目标平台 INK-S0001

| 诊断码 | Hex 编号 | 枚举名（`DiagnosticKind`） | SFINAE | 格式模板与参数 | 对应规范 |
| --- | --- | --- | --- | --- | --- |
| `INK-S0001` | `0x03000001U` | `SemaBootstrapItemMissing` | `HardError` | `required bootstrap item '{SymbolName}' is missing from module '{ModuleName}'` | [`type-builtin-representation`](../../semantic/02-types-and-conversions.md#type-builtin-representation) |
| `INK-S0002` | `0x03000002U` | `SemaBootstrapItemDuplicate` | `HardError` | `duplicate bootstrap item '{SymbolName}' in module '{ModuleName}'` | [`type-builtin-representation`](../../semantic/02-types-and-conversions.md#type-builtin-representation) |
| `INK-S0003` | `0x03000003U` | `SemaBootstrapLayoutMismatch` | `HardError` | `bootstrap type '{TypeName}' does not match expected fields or template shape: {Description}` | [`type-builtin-representation`](../../semantic/02-types-and-conversions.md#type-builtin-representation) |
| `INK-S0004` | `0x03000004U` | `SemaBootstrapMethodSignatureMismatch` | `HardError` | `bootstrap method '{FunctionName}' on '{TypeName}' does not match expected signature: {Description}` | [`basic-prelude-builtin`](../../semantic/01-basic-concepts.md#basic-prelude-builtin) |

---

## 模块、导入与查询环 INK-S0100

| 诊断码 | Hex 编号 | 枚举名（`DiagnosticKind`） | SFINAE | 格式模板与参数 | 对应规范 |
| --- | --- | --- | --- | --- | --- |
| `INK-S0101` | `0x03000065U` | `SemaReservedModSegment` | `HardError` | `module path '{ModuleName}' must not contain reserved segment 'mod'` | [`basic-module-path`](../../semantic/01-basic-concepts.md#basic-module-path) |
| `INK-S0102` | `0x03000066U` | `SemaUnknownPackageRoot` | `HardError` | `unknown package root '{ModuleName}' in import path` | [`basic-module-path`](../../semantic/01-basic-concepts.md#basic-module-path) |
| `INK-S0103` | `0x03000067U` | `SemaModulePathCaseOrNfcMismatch` | `HardError` | `module path '{ModuleName}' does not match on-disk NFC or exact casing of '{Path}'` | [`basic-module-path`](../../semantic/01-basic-concepts.md#basic-module-path) |
| `INK-S0104` | `0x03000068U` | `SemaModulePhysicalFileAlias` | `HardError` | `module '{ModuleName}' maps to the same physical file '{Path}' as another module` | [`basic-module-path`](../../semantic/01-basic-concepts.md#basic-module-path) |
| `INK-S0105` | `0x03000069U` | `SemaModuleLeafDirConflict` | `HardError` | `ambiguous module '{ModuleName}': both leaf file and directory 'mod.ink' exist` | [`basic-module-path`](../../semantic/01-basic-concepts.md#basic-module-path) |
| `INK-S0106` | `0x0300006AU` | `SemaSubmoduleUnderLeafModule` | `HardError` | `cannot resolve submodule under leaf module '{ModuleName}'` | [`basic-module-path`](../../semantic/01-basic-concepts.md#basic-module-path) |
| `INK-S0107` | `0x0300006BU` | `SemaRelativeImportEscapesPackage` | `HardError` | `relative import '{Path}' escapes the current package root` | [`basic-module-path`](../../semantic/01-basic-concepts.md#basic-module-path) |
| `INK-S0108` | `0x0300006CU` | `SemaSelfModuleImport` | `HardError` | `module '{ModuleName}' cannot import itself` | [`basic-module-path`](../../semantic/01-basic-concepts.md#basic-module-path) |
| `INK-S0109` | `0x0300006DU` | `SemaUnimportedSubmoduleAccess` | `HardError` | `module '{ModuleName}' is not explicitly imported in this scope` | [`basic-module-path`](../../semantic/01-basic-concepts.md#basic-module-path) |
| `INK-S0110` | `0x0300006EU` | `SemaCrossPackageCycle` | `HardError` | `cyclic dependency across packages: {CyclePath}` | [`basic-module-cycle`](../../semantic/01-basic-concepts.md#basic-module-cycle) |
| `INK-S0111` | `0x0300006FU` | `SemaModuleNotFound` | `HardError` | `module '{ModuleName}' does not exist or is an empty directory without 'mod.ink'` | [`basic-module-path`](../../semantic/01-basic-concepts.md#basic-module-path) |
| `INK-S0112` | `0x03000070U` | `SemaImportAmbiguousModuleOrSymbol` | `HardError` | `import name '{SymbolName}' is ambiguous between module and symbol in '{ModuleName}'` | [`basic-module-path`](../../semantic/01-basic-concepts.md#basic-module-path) |
| `INK-S0113` | `0x03000071U` | `SemaFromImportSubmoduleDeclConflict` | `HardError` | `member '{SymbolName}' in '{ModuleName}' refers to both a submodule and an exported declaration` | [`basic-module-path`](../../semantic/01-basic-concepts.md#basic-module-path) |
| `INK-S0114` | `0x03000072U` | `SemaImportInitHookForbidden` | `HardError` | `cannot import '#[init]' hook '{SymbolName}' from module '{ModuleName}'` | [`basic-init-hook`](../../semantic/01-basic-concepts.md#basic-init-hook) |
| `INK-S0115` | `0x03000073U` | `SemaWildcardImportNonModule` | `HardError` | `wildcard import target '{SymbolName}' is not a module` | [`basic-module-path`](../../semantic/01-basic-concepts.md#basic-module-path) |
| `INK-S0116` | `0x03000074U` | `SemaInitHookDirectReferenceForbidden` | `HardError` | `cannot call, take address of, or reference '#[init]' hook '{SymbolName}'` | [`basic-init-hook`](../../semantic/01-basic-concepts.md#basic-init-hook) |
| `INK-S0117` | `0x03000075U` | `SemaInvalidProgramEntry` | `HardError` | `invalid program entry in root module '{ModuleName}': {Description}` | [`basic-program-entry`](../../semantic/01-basic-concepts.md#basic-program-entry) |
| `INK-S0150` | `0x03000096U` | `SemaDependencyCycle` | `HardError` | `cyclic semantic dependency detected: {CyclePath}` | [查询环分类](query.md#查询种类与键定义)、[`basic-module-cycle`](../../semantic/01-basic-concepts.md#basic-module-cycle) |
| `INK-S0151` | `0x03000097U` | `SemaGlobalInitCycle` | `HardError` | `cyclic static global initializer dependency: {CyclePath}` | [`basic-global-init`](../../semantic/01-basic-concepts.md#basic-global-init) |
| `INK-S0152` | `0x03000098U` | `SemaExpansionOrderCycle` | `HardError` | `cyclic compile-time expansion or 'declShape' dependency: {CyclePath}` | [查询环分类](query.md#查询种类与键定义)、[`meta-expand-order`](../../semantic/08-comptime-and-metaprog.md#meta-expand-order) |
| `INK-S0153` | `0x03000099U` | `SemaProtocolQueryCycle` | `HardError` | `cyclic operator or conversion protocol resolution: {CyclePath}` | [`op-protocol-table`](../../semantic/05-expressions-and-flow.md#op-protocol-table) |

---

## 名称解析、作用域与可见性 INK-S0200

| 诊断码 | Hex 编号 | 枚举名（`DiagnosticKind`） | SFINAE | 格式模板与参数 | 对应规范 |
| --- | --- | --- | --- | --- | --- |
| `INK-S0201` | `0x030000C9U` | `SemaUndefinedSymbol` | `SfinaeEligible` | `use of undeclared identifier '{SymbolName}'` | [`basic-scope-shadow`](../../semantic/01-basic-concepts.md#basic-scope-shadow) |
| `INK-S0203` | `0x030000CBU` | `SemaInstanceMemberRequiresSelf` | `HardError` | `instance member '{SymbolName}' must be accessed through 'self.{SymbolName}'` | [`basic-scope-shadow`](../../semantic/01-basic-concepts.md#basic-scope-shadow) |
| `INK-S0210` | `0x030000D2U` | `SemaDuplicateDeclaration` | `HardError` | `redeclaration of '{SymbolName}' in the same scope` | [`basic-namespace-single`](../../semantic/01-basic-concepts.md#basic-namespace-single)、[`basic-overload-dims`](../../semantic/01-basic-concepts.md#basic-overload-dims) |
| `INK-S0211` | `0x030000D3U` | `SemaDuplicateFieldName` | `HardError` | `duplicate direct field '{FieldName}' in type '{TypeName}'` | [`basic-namespace-single`](../../semantic/01-basic-concepts.md#basic-namespace-single) |
| `INK-S0212` | `0x030000D4U` | `SemaHardReservedTopLevelName` | `HardError` | `cannot declare top-level symbol with hard-reserved builtin name '{SymbolName}'` | [`basic-prelude-reserved`](../../semantic/01-basic-concepts.md#basic-prelude-reserved) |
| `INK-S0215` | `0x030000D7U` | `SemaTemplateParamShadowed` | `HardError` | `declaration '{SymbolName}' shadows an enclosing template parameter` | [`gen-two-phase`](../../semantic/07-generics.md#gen-two-phase) |
| `INK-S0220` | `0x030000DCU` | `SemaInvalidSelfTypeUse` | `HardError` | `'Self' cannot be used or redeclared in {Context}` | [`basic-contextual-self`](../../semantic/01-basic-concepts.md#basic-contextual-self) |
| `INK-S0225` | `0x030000E1U` | `SemaBlockedOuterLocalCapture` | `HardError` | `{Context} cannot access enclosing binding '{SymbolName}'. {Description}` | [`basic-prelude-builtin`](../../semantic/01-basic-concepts.md#basic-prelude-builtin) |
| `INK-S0230` | `0x030000E6U` | `SemaPrivateAccessViolation` | `SfinaeEligible` | `'{SymbolName}' is private to module '{ModuleName}' and inaccessible here` | [`basic-vis-default`](../../semantic/01-basic-concepts.md#basic-vis-default) |
| `INK-S0231` | `0x030000E7U` | `SemaPrivateTypeInPublicSignature` | `HardError` | `public signature of '{SymbolName}' exposes private type '{TypeName}'` | [`basic-vis-consistency`](../../semantic/01-basic-concepts.md#basic-vis-consistency) |
| `INK-S0240` | `0x030000F0U` | `SemaDuplicateLoopLabel` | `HardError` | `duplicate active label '{SymbolName}' in enclosing control-flow scope` | [`basic-namespace-single`](../../semantic/01-basic-concepts.md#basic-namespace-single) |

---

## 展开、属性、装饰器与片段 INK-S0300

| 诊断码 | Hex 编号 | 枚举名（`DiagnosticKind`） | SFINAE | 格式模板与参数 | 对应规范 |
| --- | --- | --- | --- | --- | --- |
| `INK-S0301` | `0x0300012DU` | `SemaEnumCaseOutsideEnum` | `HardError` | `'case' declaration is only allowed directly inside an 'enum'` | [`basic-decl-context`](../../semantic/01-basic-concepts.md#basic-decl-context) |
| `INK-S0302` | `0x0300012EU` | `SemaEnumInstanceFieldForbidden` | `HardError` | `'enum' cannot declare instance field '{FieldName}'` | [`basic-decl-context`](../../semantic/01-basic-concepts.md#basic-decl-context) |
| `INK-S0303` | `0x0300012FU` | `SemaLocalStaticOrVisForbidden` | `HardError` | `declaration '{SymbolName}' cannot carry 'static' or visibility modifiers in {Context}` | [`basic-decl-context`](../../semantic/01-basic-concepts.md#basic-decl-context) |
| `INK-S0304` | `0x03000130U` | `SemaComptimeConstMissingInit` | `HardError` | `'comptime const' declaration '{SymbolName}' requires a compile-time initializer` | [`basic-decl-context`](../../semantic/01-basic-concepts.md#basic-decl-context) |
| `INK-S0305` | `0x03000131U` | `SemaComptimeVarInvalidScope` | `HardError` | `'comptime var' is only allowed in local block scopes or 'comptime for' headers` | [`ct-var-scope`](../../semantic/08-comptime-and-metaprog.md#ct-var-scope) |
| `INK-S0306` | `0x03000132U` | `SemaUnknownReservedDunderName` | `HardError` | `reserved double-underscore identifier '{SymbolName}' is not a valid Ink protocol or lifecycle name` | [`basic-decl-context`](../../semantic/01-basic-concepts.md#basic-decl-context) |
| `INK-S0307` | `0x03000133U` | `SemaRuntimeGlobalMissingInit` | `HardError` | `non-'#[linkImport]' runtime global or static variable '{SymbolName}' requires an initializer` | [`basic-global-init`](../../semantic/01-basic-concepts.md#basic-global-init) |
| `INK-S0310` | `0x03000136U` | `SemaMetaOptionInvalid` | `HardError` | `invalid or duplicate meta option '{SymbolName}' on '{Context}': {Description}` | [`attr-meta-enums`](../../semantic/08-comptime-and-metaprog.md#attr-meta-enums) |
| `INK-S0314` | `0x0300013AU` | `SemaAttributeParamInvalid` | `HardError` | `invalid parameter '{SymbolName}' in attribute '{AttrName}': {Description}` | [`attr-runtime-tag`](../../semantic/08-comptime-and-metaprog.md#attr-runtime-tag) |
| `INK-S0315` | `0x0300013BU` | `SemaAttributeDeclInvalidContext` | `HardError` | `attribute declaration '{AttrName}' is invalid: {Description}` | [`attr-model`](../../semantic/08-comptime-and-metaprog.md#attr-model) |
| `INK-S0320` | `0x03000140U` | `SemaMetaPathNotCanonical` | `HardError` | `attribute or decorator path '{SymbolName}' must not refer through a 'using' type alias` | [`attr-model`](../../semantic/08-comptime-and-metaprog.md#attr-model) |
| `INK-S0321` | `0x03000141U` | `SemaAttributeTargetOrScopeMismatch` | `HardError` | `attribute '#[{AttrName}]' is not allowed on {Context}` | [`attr-model`](../../semantic/08-comptime-and-metaprog.md#attr-model) |
| `INK-S0322` | `0x03000142U` | `SemaAttributeNotRepeatable` | `HardError` | `attribute '#[{AttrName}]' is not repeatable on the same declaration` | [`attr-model`](../../semantic/08-comptime-and-metaprog.md#attr-model) |
| `INK-S0323` | `0x03000143U` | `SemaBuiltinAttrInvalidArgOrConflict` | `HardError` | `invalid argument or conflicting builtin attribute '#[{AttrName}]': {Description}` | [`attr-model`](../../semantic/08-comptime-and-metaprog.md#attr-model) |
| `INK-S0330` | `0x0300014AU` | `SemaDecoratorSignatureInvalid` | `HardError` | `decorator '{SymbolName}' signature or meta options do not match role '{Context}': {Description}` | [`meta-decorator-slots`](../../semantic/08-comptime-and-metaprog.md#meta-decorator-slots) |
| `INK-S0331` | `0x0300014BU` | `SemaTemplateDefDecoratorDependentArg` | `HardError` | `definition-site decorator '@{SymbolName}' cannot depend on template parameters` | [`meta-decorator-slots`](../../semantic/08-comptime-and-metaprog.md#meta-decorator-slots) |
| `INK-S0332` | `0x0300014CU` | `SemaDecoratorTopLevelBoundary` | `HardError` | `decorator '{SymbolName}' emitted disallowed top-level or nested declaration: {Description}` | [`meta-decorator-slots`](../../semantic/08-comptime-and-metaprog.md#meta-decorator-slots) |
| `INK-S0334` | `0x0300014EU` | `SemaVisibleInstantiationOutput` | `HardError` | `decorator '{SymbolName}' introduced a top-level declaration visible to ordinary lookup during instantiation` | [`meta-instantiation-output`](../../semantic/08-comptime-and-metaprog.md#meta-instantiation-output) |
| `INK-S0335` | `0x0300014FU` | `SemaWrapDecoratorInvalidTarget` | `HardError` | `'Wrap' decorator '@{SymbolName}' cannot wrap {Context}` | [`meta-decorator-slots`](../../semantic/08-comptime-and-metaprog.md#meta-decorator-slots) |
| `INK-S0336` | `0x03000150U` | `SemaWrapOriginalInvalidUse` | `HardError` | `invalid use of 'wrap.original' in wrapper '{SymbolName}': {Description}` | [`meta-decorator-slots`](../../semantic/08-comptime-and-metaprog.md#meta-decorator-slots) |
| `INK-S0337` | `0x03000151U` | `SemaDecoratorTargetOrScopeMismatch` | `HardError` | `decorator '@{SymbolName}' is not allowed on {Context}` | [`meta-decorator-slots`](../../semantic/08-comptime-and-metaprog.md#meta-decorator-slots) |
| `INK-S0350` | `0x0300015EU` | `SemaQuoteMissingKind` | `HardError` | `cannot infer 'CodeKind' for 'quote {{ ... }}'; specify an explicit 'Code[Kind]' expected type` | [`meta-quote-splice`](../../semantic/08-comptime-and-metaprog.md#meta-quote-splice) |
| `INK-S0351` | `0x0300015FU` | `SemaSpliceKindMismatch` | `HardError` | `splice expects 'Code[{Expected}]', found '{Actual}'` | [`meta-quote-splice`](../../semantic/08-comptime-and-metaprog.md#meta-quote-splice) |
| `INK-S0352` | `0x03000160U` | `SemaSpliceInvalidFragment` | `HardError` | `spliced code fragment failed to parse or validate as '{Expected}': {Description}` | [`meta-quote-splice`](../../semantic/08-comptime-and-metaprog.md#meta-quote-splice) |
| `INK-S0355` | `0x03000163U` | `SemaDynamicIdentInvalid` | `HardError` | `dynamic identifier '$#(...)' evaluated to invalid or reserved identifier '{Actual}'` | [`meta-quote-hygiene`](../../semantic/08-comptime-and-metaprog.md#meta-quote-hygiene) |
| `INK-S0356` | `0x03000164U` | `SemaDynamicMemberIdentityMismatch` | `SfinaeEligible` | `reflected declaration '{SymbolName}' does not identify a member of '{TypeName}'` | [`meta-quote-hygiene`](../../semantic/08-comptime-and-metaprog.md#meta-quote-hygiene) |

---

## 类型、布局与 FFI INK-S0400

| 诊断码 | Hex 编号 | 枚举名（`DiagnosticKind`） | SFINAE | 格式模板与参数 | 对应规范 |
| --- | --- | --- | --- | --- | --- |
| `INK-S0401` | `0x03000191U` | `SemaInvalidVoidTypePosition` | `SfinaeEligible` | `'void' is not permitted in {Context}` | [`type-void`](../../semantic/02-types-and-conversions.md#type-void) |
| `INK-S0402` | `0x03000192U` | `SemaBareInterfaceByValue` | `SfinaeEligible` | `interface '{TypeName}' cannot be used by value in {Context}` | [`iface-polymorphism`](../../semantic/06-oop-and-interfaces.md#iface-polymorphism) |
| `INK-S0403` | `0x03000193U` | `SemaInvalidReferenceTypePosition` | `SfinaeEligible` | `reference type '{TypeName}' is not permitted in {Context}` | [`type-builtin-compound`](../../semantic/02-types-and-conversions.md#type-builtin-compound)、[`basic-scope-shadow`](../../semantic/01-basic-concepts.md#basic-scope-shadow)、[`call-param-forward`](../../semantic/04-calls-and-lifecycle.md#call-param-forward) |
| `INK-S0404` | `0x03000194U` | `SemaOpaqueTypeByValue` | `SfinaeEligible` | `opaque FFI type '{TypeName}' cannot be used by value or referenced in {Context}` | [`ffi-link-symbol`](../../semantic/09-layout-and-ffi.md#ffi-link-symbol) |
| `INK-S0405` | `0x03000195U` | `SemaComptimeOnlyTypeInRuntime` | `SfinaeEligible` | `comptime-only type '{TypeName}' cannot appear in runtime {Context}` | [`ct-only-types`](../../semantic/08-comptime-and-metaprog.md#ct-only-types) |
| `INK-S0406` | `0x03000196U` | `SemaNamedArgOnBuiltinType` | `SfinaeEligible` | `builtin compound type constructor '{TypeName}' does not accept named generic arguments` | [`type-builtin-compound`](../../semantic/02-types-and-conversions.md#type-builtin-compound) |
| `INK-S0410` | `0x0300019AU` | `SemaTypeAliasCycle` | `HardError` | `cyclic transparent 'using' alias dependency: {CyclePath}` | [`type-alias-using`](../../semantic/02-types-and-conversions.md#type-alias-using) |
| `INK-S0411` | `0x0300019BU` | `SemaTypeAliasNotAType` | `SfinaeEligible` | `right-hand side of 'using {SymbolName}' must evaluate to a 'type', found '{Actual}'` | [`type-alias-using`](../../semantic/02-types-and-conversions.md#type-alias-using) |
| `INK-S0421` | `0x030001A5U` | `SemaEnumDiscriminantCycle` | `HardError` | `cyclic enum discriminant dependency: {CyclePath}` | [`type-enum-discriminant`](../../semantic/02-types-and-conversions.md#type-enum-discriminant) |
| `INK-S0422` | `0x030001A6U` | `SemaEnumDiscriminantOverflow` | `HardError` | `enum discriminant for '{SymbolName}' overflows tag type '{TypeName}'` | [`type-enum-discriminant`](../../semantic/02-types-and-conversions.md#type-enum-discriminant) |
| `INK-S0423` | `0x030001A7U` | `SemaEnumDiscriminantDuplicate` | `HardError` | `duplicate enum discriminant value {ActualValue} on variant '{SymbolName}'` | [`type-enum-discriminant`](../../semantic/02-types-and-conversions.md#type-enum-discriminant) |
| `INK-S0424` | `0x030001A8U` | `SemaReprCEnumOutOfCIntRange` | `HardError` | `'#[repr("C")]' enum '{TypeName}' has discriminant outside target C 'int' range` | [`layout-enum-tag`](../../semantic/09-layout-and-ffi.md#layout-enum-tag) |
| `INK-S0430` | `0x030001AEU` | `SemaEmptyUnionBody` | `HardError` | `non-opaque 'union' '{TypeName}' must declare at least one instance field` | [`mem-union-pod`](../../semantic/03-memory-and-ownership.md#mem-union-pod) |
| `INK-S0431` | `0x030001AFU` | `SemaUnionConstFieldForbidden` | `HardError` | `'union' instance field '{FieldName}' must be declared with 'var', not 'const'` | [`mem-union-pod`](../../semantic/03-memory-and-ownership.md#mem-union-pod) |
| `INK-S0432` | `0x030001B0U` | `SemaUnionMultipleDefaultFields` | `HardError` | `'union' '{TypeName}' may specify an inline default value on at most one field` | [`mem-union-pod`](../../semantic/03-memory-and-ownership.md#mem-union-pod) |
| `INK-S0440` | `0x030001B8U` | `SemaRecursiveValueLayoutCycle` | `HardError` | `recursive value layout cycle has infinite size: {CyclePath}` | [`layout-struct-default`](../../semantic/09-layout-and-ffi.md#layout-struct-default) |
| `INK-S0441` | `0x030001B9U` | `SemaObjectSizeExceedsIsizeMax` | `SfinaeEligible` | `layout size {Size} bytes of type '{TypeName}' exceeds target 'isize.MAX'` | [`type-builtin-compound`](../../semantic/02-types-and-conversions.md#type-builtin-compound) |
| `INK-S0445` | `0x030001BDU` | `SemaPackedForbiddenField` | `HardError` | `'#[packed]' type '{TypeName}' cannot contain field '{FieldName}' of type '{Actual}': {Description}` | [`layout-packed`](../../semantic/09-layout-and-ffi.md#layout-packed) |
| `INK-S0446` | `0x030001BEU` | `SemaPackedUnalignedAccessForbidden` | `SfinaeEligible` | `disallowed operation on unaligned '#[packed]' field '{FieldName}': {Description}` | [`layout-packed`](../../semantic/09-layout-and-ffi.md#layout-packed) |
| `INK-S0452` | `0x030001C4U` | `SemaReprCUnionNotPlain` | `HardError` | `'#[repr("C")]' union '{TypeName}' must satisfy plain copyable union requirements` | [`mem-union-plain`](../../semantic/03-memory-and-ownership.md#mem-union-plain) |
| `INK-S0460` | `0x030001CCU` | `SemaFfiUnsafeType` | `HardError` | `type '{TypeName}' is not FFI-safe for ABI '{AbiName}': {Description}` | [`layout-repr-c`](../../semantic/09-layout-and-ffi.md#layout-repr-c) |
| `INK-S0461` | `0x030001CDU` | `SemaUnsupportedAbi` | `HardError` | `calling convention '{AbiName}' is not supported on current target or backend` | [`ffi-abi`](../../semantic/09-layout-and-ffi.md#ffi-abi) |
| `INK-S0462` | `0x030001CEU` | `SemaInvalidFfiLinkTarget` | `HardError` | `invalid FFI link attribute on '{SymbolName}': {Description}` | [`ffi-link-symbol`](../../semantic/09-layout-and-ffi.md#ffi-link-symbol) |
| `INK-S0463` | `0x030001CFU` | `SemaUnsupportedCVariadic` | `HardError` | `C variadic signature is not supported for ABI '{AbiName}' on current target` | [`ffi-c-variadic`](../../semantic/09-layout-and-ffi.md#ffi-c-variadic) |
| `INK-S0464` | `0x030001D0U` | `SemaInvalidCVariadicArg` | `SfinaeEligible` | `argument of type '{TypeName}' cannot be passed through C variadic '...'` | [`ffi-c-variadic`](../../semantic/09-layout-and-ffi.md#ffi-c-variadic) |
| `INK-S0465` | `0x030001D1U` | `SemaOverAlignedByValCAbiUnsupported` | `HardError` | `over-aligned aggregate '{TypeName}' (align {Size}) cannot be passed by value under ABI '{AbiName}' on this target` | [`layout-repr-c`](../../semantic/09-layout-and-ffi.md#layout-repr-c) |
| `INK-S0466` | `0x030001D2U` | `SemaInvalidExternalSymbolName` | `HardError` | `external link symbol name '{SymbolName}' must be non-empty and must not contain NUL bytes` | [`ffi-link-symbol`](../../semantic/09-layout-and-ffi.md#ffi-link-symbol) |

---

## 类继承、接口与扩展 INK-S0500

| 诊断码 | Hex 编号 | 枚举名（`DiagnosticKind`） | SFINAE | 格式模板与参数 | 对应规范 |
| --- | --- | --- | --- | --- | --- |
| `INK-S0500` | `0x030001F4U` | `SemaValueTypeBaseNotInterface` | `HardError` | `value type '{TypeName}' can only inherit from interfaces, found '{Actual}'` | [`class-inherit-vdispatch`](../../semantic/06-oop-and-interfaces.md#class-inherit-vdispatch) |
| `INK-S0501` | `0x030001F5U` | `SemaClassInheritanceCycle` | `HardError` | `cyclic class inheritance hierarchy: {CyclePath}` | [`class-inherit-vdispatch`](../../semantic/06-oop-and-interfaces.md#class-inherit-vdispatch) |
| `INK-S0502` | `0x030001F6U` | `SemaInheritFinalClass` | `HardError` | `class '{TypeName}' cannot inherit from '#[final]' class '{Actual}'` | [`class-inherit-vdispatch`](../../semantic/06-oop-and-interfaces.md#class-inherit-vdispatch) |
| `INK-S0503` | `0x030001F7U` | `SemaMultipleBaseClasses` | `HardError` | `class '{TypeName}' cannot inherit from more than one base class` | [`class-inherit-vdispatch`](../../semantic/06-oop-and-interfaces.md#class-inherit-vdispatch) |
| `INK-S0510` | `0x030001FEU` | `SemaMissingOverrideAttr` | `HardError` | `method '{FunctionName}' overrides a virtual or interface default method and must be marked '#[override]'` | [`class-inherit-vdispatch`](../../semantic/06-oop-and-interfaces.md#class-inherit-vdispatch) |
| `INK-S0511` | `0x030001FFU` | `SemaSpuriousOverrideAttr` | `HardError` | `method '{FunctionName}' marked '#[override]' does not override any base virtual or interface default method` | [`class-inherit-vdispatch`](../../semantic/06-oop-and-interfaces.md#class-inherit-vdispatch) |
| `INK-S0512` | `0x03000200U` | `SemaOverrideFinalMethod` | `HardError` | `method '{FunctionName}' cannot override '#[final]' method from '{TypeName}'` | [`class-inherit-vdispatch`](../../semantic/06-oop-and-interfaces.md#class-inherit-vdispatch) |
| `INK-S0513` | `0x03000201U` | `SemaOverrideSignatureMismatch` | `HardError` | `override method '{FunctionName}' signature does not match base declaration: {Description}` | [`class-inherit-vdispatch`](../../semantic/06-oop-and-interfaces.md#class-inherit-vdispatch) |
| `INK-S0514` | `0x03000202U` | `SemaOverrideReturnNotCovariant` | `HardError` | `override method '{FunctionName}' return type '{Actual}' is not covariant with '{Expected}'` | [`class-inherit-vdispatch`](../../semantic/06-oop-and-interfaces.md#class-inherit-vdispatch) |
| `INK-S0515` | `0x03000203U` | `SemaOverrideDefaultArgForbidden` | `HardError` | `override method '{FunctionName}' parameter '{SymbolName}' cannot declare a default argument` | [`class-inherit-vdispatch`](../../semantic/06-oop-and-interfaces.md#class-inherit-vdispatch) |
| `INK-S0516` | `0x03000204U` | `SemaOverrideNoreturnViolation` | `HardError` | `override method '{FunctionName}' must preserve '#[noreturn]' from base declaration` | [`class-inherit-vdispatch`](../../semantic/06-oop-and-interfaces.md#class-inherit-vdispatch) |
| `INK-S0517` | `0x03000205U` | `SemaBaseMemberSignatureConflict` | `HardError` | `method '{FunctionName}' conflicts with visible non-virtual or static member in base class '{TypeName}'` | [`class-inherit-vdispatch`](../../semantic/06-oop-and-interfaces.md#class-inherit-vdispatch) |
| `INK-S0518` | `0x03000206U` | `SemaNonFinalClassByValueSelf` | `HardError` | `non-'#[final]' class '{TypeName}' method '{FunctionName}' cannot take 'self' by value` | [`call-param-class-self`](../../semantic/04-calls-and-lifecycle.md#call-param-class-self) |
| `INK-S0519` | `0x03000207U` | `SemaMutRefParamDefaultForbidden` | `HardError` | `mutable reference parameter '{SymbolName}' cannot declare a default argument` | [`call-param-ref`](../../semantic/04-calls-and-lifecycle.md#call-param-ref) |
| `INK-S0520` | `0x03000208U` | `SemaComptimeOnlyOverride` | `HardError` | `compile-time-only method '{FunctionName}' cannot override a runtime virtual method from '{TypeName}'` | [`class-inherit-vdispatch`](../../semantic/06-oop-and-interfaces.md#class-inherit-vdispatch) |
| `INK-S0530` | `0x03000212U` | `SemaInterfaceInheritanceCycle` | `HardError` | `cyclic interface inheritance hierarchy: {CyclePath}` | [`iface-polymorphism`](../../semantic/06-oop-and-interfaces.md#iface-polymorphism) |
| `INK-S0531` | `0x03000213U` | `SemaComptimeOnlyInterfaceImpl` | `HardError` | `comptime-only type '{TypeName}' cannot implement or inherit interface '{Actual}'` | [`ct-only-types`](../../semantic/08-comptime-and-metaprog.md#ct-only-types) |
| `INK-S0532` | `0x03000214U` | `SemaDuplicateDirectInterface` | `HardError` | `interface '{TypeName}' appears more than once in the same base clause` | [`iface-polymorphism`](../../semantic/06-oop-and-interfaces.md#iface-polymorphism) |
| `INK-S0533` | `0x03000215U` | `SemaInterfaceMethodInvalidDecl` | `HardError` | `interface '{TypeName}' method '{FunctionName}' has disallowed declaration form: {Description}` | [`iface-class-ref-self`](../../semantic/06-oop-and-interfaces.md#iface-class-ref-self) |
| `INK-S0534` | `0x03000216U` | `SemaInterfaceNonInterfaceBase` | `HardError` | `interface '{TypeName}' can only inherit from interfaces, found '{Actual}'` | [`iface-polymorphism`](../../semantic/06-oop-and-interfaces.md#iface-polymorphism) |
| `INK-S0535` | `0x03000217U` | `SemaInterfaceMethodUnimplemented` | `HardError` | `type '{TypeName}' does not implement required method '{FunctionName}' of interface '{Actual}'` | [`iface-disambig`](../../semantic/06-oop-and-interfaces.md#iface-disambig) |
| `INK-S0536` | `0x03000218U` | `SemaInterfaceDefaultAmbiguous` | `HardError` | `ambiguous interface method '{FunctionName}' on type '{TypeName}'; provide an explicit override or implementation` | [`iface-disambig`](../../semantic/06-oop-and-interfaces.md#iface-disambig) |
| `INK-S0540` | `0x0300021CU` | `SemaExplicitIfaceImplInvalidHost` | `HardError` | `explicit interface implementation '{FunctionName}' is invalid: {Description}` | [`iface-class-ref-self`](../../semantic/06-oop-and-interfaces.md#iface-class-ref-self) |
| `INK-S0541` | `0x0300021DU` | `SemaDuplicateExplicitIfaceImpl` | `HardError` | `duplicate explicit interface implementation for '{FunctionName}' on interface equivalence class '{TypeName}'` | [`iface-disambig`](../../semantic/06-oop-and-interfaces.md#iface-disambig) |
| `INK-S0542` | `0x0300021EU` | `SemaExplicitIfaceImplDirectCall` | `HardError` | `explicit interface implementation '{FunctionName}' cannot be called directly on concrete type '{TypeName}'` | [`iface-class-ref-self`](../../semantic/06-oop-and-interfaces.md#iface-class-ref-self) |
| `INK-S0560` | `0x03000230U` | `SemaProtocolSignatureInvalid` | `HardError` | `protocol method '{FunctionName}' has invalid signature: {Description}` | [`mem-copy-protocol`](../../semantic/03-memory-and-ownership.md#mem-copy-protocol)、[`op-protocol-table`](../../semantic/05-expressions-and-flow.md#op-protocol-table) |
| `INK-S0561` | `0x03000231U` | `SemaNonCopyableWithCopyProtocol` | `HardError` | `'#[noncopyable]' type '{TypeName}' cannot declare '__copy__' or '__assign__'` | [`mem-copy-protocol`](../../semantic/03-memory-and-ownership.md#mem-copy-protocol) |
| `INK-S0562` | `0x03000232U` | `SemaCastProtocolInvalid` | `HardError` | `conversion protocol '{FunctionName}' has invalid signature or target: {Description}` | [`op-cast-protocol`](../../semantic/05-expressions-and-flow.md#op-cast-protocol) |
| `INK-S0563` | `0x03000233U` | `SemaIterOrCollectionProtocolInvalid` | `HardError` | `collection or iterator protocol '{FunctionName}' has invalid signature: {Description}` | [`iter-for-in`](../../semantic/05-expressions-and-flow.md#iter-for-in) |
| `INK-S0564` | `0x03000234U` | `SemaBuiltinProtocolExtendForbidden` | `HardError` | `cannot declare user protocol method '{FunctionName}' in 'extend' of builtin type '{TypeName}'` | [`extend-methods`](../../semantic/06-oop-and-interfaces.md#extend-methods) |
| `INK-S0565` | `0x03000235U` | `SemaEnumEqProtocolForbidden` | `HardError` | `'enum' '{TypeName}' cannot override builtin equality via '__eq__'` | [`op-protocol-table`](../../semantic/05-expressions-and-flow.md#op-protocol-table) |
| `INK-S0566` | `0x03000236U` | `SemaSameTypeConstructor` | `HardError` | `ordinary constructor for '{TypeName}' has a single self-type parameter. Use '__copy__' or a named factory` | [`init-syntax-scope`](../../semantic/04-calls-and-lifecycle.md#init-syntax-scope) |
| `INK-S0567` | `0x03000237U` | `SemaExplicitMoveAssignCall` | `HardError` | `'__move_assign__' requires the compiler-bound source borrow` | [`mem-move-assign`](../../semantic/03-memory-and-ownership.md#mem-move-assign) |
| `INK-S0570` | `0x0300023AU` | `SemaExtendDefaultTemplateParam` | `HardError` | `'extend' declaration cannot specify default template arguments` | [`extend-template-params`](../../semantic/06-oop-and-interfaces.md#extend-template-params) |
| `INK-S0571` | `0x0300023BU` | `SemaExtendInvalidTarget` | `HardError` | `'extend' target type '{TypeName}' is not permitted: {Description}` | [`extend-template-params`](../../semantic/06-oop-and-interfaces.md#extend-template-params) |
| `INK-S0572` | `0x0300023CU` | `SemaExtendDependentTargetExpr` | `HardError` | `'extend' target type contains non-deducible dependent computation: {Description}` | [`extend-template-params`](../../semantic/06-oop-and-interfaces.md#extend-template-params) |
| `INK-S0573` | `0x0300023DU` | `SemaExtendParamNotDeducible` | `HardError` | `'extend' template parameter '{SymbolName}' cannot be uniquely deduced from the target type` | [`extend-template-params`](../../semantic/06-oop-and-interfaces.md#extend-template-params) |
| `INK-S0574` | `0x0300023EU` | `SemaExtendForbiddenMember` | `HardError` | `'extend' block cannot declare {Context} '{SymbolName}'` | [`extend-methods`](../../semantic/06-oop-and-interfaces.md#extend-methods) |
| `INK-S0575` | `0x0300023FU` | `SemaExtendMemberConflict` | `HardError` | `'extend' member '{SymbolName}' conflicts with visible member on '{TypeName}'` | [`extend-methods`](../../semantic/06-oop-and-interfaces.md#extend-methods) |

---

## 泛型与单态化 INK-S0600

| 诊断码 | Hex 编号 | 枚举名（`DiagnosticKind`） | SFINAE | 格式模板与参数 | 对应规范 |
| --- | --- | --- | --- | --- | --- |
| `INK-S0601` | `0x03000259U` | `SemaEmptyTemplateParams` | `HardError` | `template parameter list cannot be empty` | [`gen-two-phase`](../../semantic/07-generics.md#gen-two-phase) |
| `INK-S0602` | `0x0300025AU` | `SemaTemplatePackConstraint` | `HardError` | `invalid template parameter pack '{SymbolName}': {Description}` | [`gen-two-phase`](../../semantic/07-generics.md#gen-two-phase) |
| `INK-S0603` | `0x0300025BU` | `SemaMultipleFunctionParamPacks` | `HardError` | `parameter list may contain at most one parameter pack` | [`gen-two-phase`](../../semantic/07-generics.md#gen-two-phase) |
| `INK-S0604` | `0x0300025CU` | `SemaInvalidForwardParam` | `HardError` | `'forward' parameter '{SymbolName}' requires a non-reference type inside a generic function` | [`call-param-forward`](../../semantic/04-calls-and-lifecycle.md#call-param-forward) |
| `INK-S0605` | `0x0300025DU` | `SemaInvalidValueGenericType` | `SfinaeEligible` | `type '{TypeName}' is not permitted as a value generic parameter type` | [`gen-packs-and-value-params`](../../semantic/07-generics.md#gen-packs-and-value-params) |
| `INK-S0606` | `0x0300025EU` | `SemaCtorTemplateParamNotDeducible` | `HardError` | `constructor template parameter '{SymbolName}' must be deducible from parameter types` | [`init-syntax-scope`](../../semantic/04-calls-and-lifecycle.md#init-syntax-scope) |
| `INK-S0607` | `0x0300025FU` | `SemaInvalidForwardExpr` | `HardError` | `'forward(...)' can only be applied directly to a 'forward' parameter of the enclosing generic function` | [`call-param-forward`](../../semantic/04-calls-and-lifecycle.md#call-param-forward) |
| `INK-S0608` | `0x03000260U` | `SemaRequiredAnonymousParamAfterPack` | `HardError` | `anonymous parameter following a parameter pack requires a default value` | [`gen-two-phase`](../../semantic/07-generics.md#gen-two-phase) |
| `INK-S0609` | `0x03000261U` | `SemaSelfDependentTemplateHeader` | `HardError` | `template parameter list depends on an argument of the same template` | [`gen-two-phase`](../../semantic/07-generics.md#gen-two-phase) |
| `INK-S0610` | `0x03000262U` | `SemaGenericArgBindOrDeduceFailed` | `SfinaeEligible` | `failed to bind or deduce template arguments for '{SymbolName}': {Description}` | [`gen-deduction`](../../semantic/07-generics.md#gen-deduction) |
| `INK-S0620` | `0x0300026CU` | `SemaWhereConstraintUnsatisfied` | `SfinaeEligible` | `'where' constraint not satisfied for '{SymbolName}': {Description}` | [`gen-two-phase`](../../semantic/07-generics.md#gen-two-phase) |
| `INK-S0621` | `0x0300026DU` | `SemaWhereConstraintNotBool` | `SfinaeEligible` | `'where' constraint expression must evaluate to 'bool', found '{Actual}'` | [`gen-two-phase`](../../semantic/07-generics.md#gen-two-phase) |
| `INK-S0630` | `0x03000276U` | `SemaPackLengthMismatch` | `SfinaeEligible` | `pack expansion contains packs of different lengths ({ExpectedCount} vs {ActualCount})` | [`gen-packs-and-value-params`](../../semantic/07-generics.md#gen-packs-and-value-params) |
| `INK-S0631` | `0x03000277U` | `SemaPackExpansionWithoutPack` | `HardError` | `pack expansion pattern contains no unexpanded parameter pack` | [`gen-packs-and-value-params`](../../semantic/07-generics.md#gen-packs-and-value-params) |
| `INK-S0632` | `0x03000278U` | `SemaPackIndexOutOfBounds` | `HardError` | `pack index {ActualValue} is out of bounds for pack of length {ExpectedCount}` | [`gen-packs-and-value-params`](../../semantic/07-generics.md#gen-packs-and-value-params) |
| `INK-S0640` | `0x03000280U` | `SemaTemplateInstantiationDepthExceeded` | `HardError` | `template instantiation depth exceeded maximum limit ({LimitValue})` | [`gen-two-phase`](../../semantic/07-generics.md#gen-two-phase) |

---

## 表达式、转换、调用与控制流 INK-S0700

| 诊断码 | Hex 编号 | 枚举名（`DiagnosticKind`） | SFINAE | 格式模板与参数 | 对应规范 |
| --- | --- | --- | --- | --- | --- |
| `INK-S0701` | `0x030002BDU` | `SemaTypeMismatch` | `SfinaeEligible` | `type mismatch: expected '{Expected}', found '{Actual}'` | [`conv-implicit-literal`](../../semantic/02-types-and-conversions.md#conv-implicit-literal) |
| `INK-S0702` | `0x030002BEU` | `SemaUntypedIntDivZeroOrNegShift` | `HardError` | `invalid untyped integer arithmetic: {Description}` | [`conv-implicit-literal`](../../semantic/02-types-and-conversions.md#conv-implicit-literal) |
| `INK-S0703` | `0x030002BFU` | `SemaUntypedFloatInvalidArithmetic` | `HardError` | `untyped floating-point constant expression produced non-finite value (Inf or NaN)` | [`conv-implicit-literal`](../../semantic/02-types-and-conversions.md#conv-implicit-literal) |
| `INK-S0704` | `0x030002C0U` | `SemaUntypedIntOverflow256` | `HardError` | `untyped integer constant expression exceeds 256-bit signed intermediate range` | [`conv-implicit-literal`](../../semantic/02-types-and-conversions.md#conv-implicit-literal) |
| `INK-S0705` | `0x030002C1U` | `SemaUntypedFloatOverflowOrNaN` | `SfinaeEligible` | `untyped floating-point literal cannot be represented in target type '{TypeName}'` | [`conv-implicit-literal`](../../semantic/02-types-and-conversions.md#conv-implicit-literal) |
| `INK-S0706` | `0x030002C2U` | `SemaUntypedIntDefaultI64Overflow` | `SfinaeEligible` | `untyped integer literal exceeds default 'i64' range; specify an explicit integer type` | [`type-literal-default`](../../semantic/02-types-and-conversions.md#type-literal-default) |
| `INK-S0707` | `0x030002C3U` | `SemaBareNullptrWithoutExpectedType` | `SfinaeEligible` | `'nullptr' requires an expected pointer or single-slot function pointer type` | [`type-literal-default`](../../semantic/02-types-and-conversions.md#type-literal-default) |
| `INK-S0708` | `0x030002C4U` | `SemaUntypedIntOutOfRangeForTarget` | `SfinaeEligible` | `untyped integer value {ActualValue} is out of range for target type '{TypeName}'` | [`conv-implicit-literal`](../../semantic/02-types-and-conversions.md#conv-implicit-literal) |
| `INK-S0710` | `0x030002C6U` | `SemaTypePrefixOpRequiresType` | `SfinaeEligible` | `type-forming prefix operator requires a 'type' operand, found '{Actual}'` | [`type-builtin-compound`](../../semantic/02-types-and-conversions.md#type-builtin-compound) |
| `INK-S0711` | `0x030002C7U` | `SemaInvalidUnaryOrBinaryOp` | `SfinaeEligible` | `invalid operator '{SymbolName}' for operand type(s): {Description}` | [`op-protocol-table`](../../semantic/05-expressions-and-flow.md#op-protocol-table) |
| `INK-S0712` | `0x030002C8U` | `SemaExprNotCallableIndexableOrDeref` | `SfinaeEligible` | `expression of type '{TypeName}' cannot be {Context}` | [`op-protocol-table`](../../semantic/05-expressions-and-flow.md#op-protocol-table)、[`op-deref`](../../semantic/05-expressions-and-flow.md#op-deref) |
| `INK-S0713` | `0x030002C9U` | `SemaMemberNotFound` | `SfinaeEligible` | `type '{TypeName}' has no member named '{SymbolName}'` | [`basic-scope-shadow`](../../semantic/01-basic-concepts.md#basic-scope-shadow)、[`op-deref`](../../semantic/05-expressions-and-flow.md#op-deref) |
| `INK-S0714` | `0x030002CAU` | `SemaAdjacentPrefixSigns` | `HardError` | `adjacent unary '{SymbolName}' operators do not update the operand. Use '{Expected}' for an update or group the inner operation` | [`op-prefix-signs`](../../semantic/05-expressions-and-flow.md#op-prefix-signs) |
| `INK-S0715` | `0x030002CBU` | `SemaNegativeShift` | `HardError` | `negative shift count {ActualValue} for '{TypeName}'` | [`arith-int-shift`](../../semantic/02-types-and-conversions.md#arith-int-shift) |
| `INK-S0720` | `0x030002D0U` | `SemaInvalidCastForm` | `SfinaeEligible` | `explicit cast operator '{SymbolName}' has invalid form or target '{TypeName}'` | [`conv-cast`](../../semantic/02-types-and-conversions.md#conv-cast) |
| `INK-S0721` | `0x030002D1U` | `SemaIllegalCastConversion` | `SfinaeEligible` | `cannot convert expression of type '{Actual}' to '{Expected}' via '{SymbolName}'` | [`conv-cast`](../../semantic/02-types-and-conversions.md#conv-cast) |
| `INK-S0723` | `0x030002D3U` | `SemaUnreachableDynCastOrIs` | `SfinaeEligible` | `dynamic type cast or test from '{Actual}' to '{Expected}' can never succeed` | [`conv-dyncast`](../../semantic/02-types-and-conversions.md#conv-dyncast) |
| `INK-S0730` | `0x030002DAU` | `SemaNoMatchingOverload` | `SfinaeEligible` | `no matching overload for call to '{FunctionName}' ({Description})` | [`call-overload-viable`](../../semantic/04-calls-and-lifecycle.md#call-overload-viable)、[`op-index-protocol`](../../semantic/05-expressions-and-flow.md#op-index-protocol) |
| `INK-S0731` | `0x030002DBU` | `SemaAmbiguousOverload` | `SfinaeEligible` | `ambiguous call to '{FunctionName}'; multiple candidates remain viable` | [`call-overload-viable`](../../semantic/04-calls-and-lifecycle.md#call-overload-viable)、[`op-index-protocol`](../../semantic/05-expressions-and-flow.md#op-index-protocol) |
| `INK-S0732` | `0x030002DCU` | `SemaInvalidSuperOrNewDeleteUse` | `HardError` | `invalid use of '{SymbolName}' in {Context}: {Description}` | [`class-super-dispatch`](../../semantic/06-oop-and-interfaces.md#class-super-dispatch)、[`mem-new-delete`](../../semantic/03-memory-and-ownership.md#mem-new-delete) |
| `INK-S0733` | `0x030002DDU` | `SemaComptimeFuncCalledInRuntime` | `SfinaeEligible` | `cannot call 'comptime' function '{FunctionName}' from a runtime context` | [`ct-eval-forms`](../../semantic/08-comptime-and-metaprog.md#ct-eval-forms) |
| `INK-S0734` | `0x030002DEU` | `SemaInvalidNewDeleteOperandType` | `SfinaeEligible` | `invalid operand type '{TypeName}' for '{SymbolName}': {Description}` | [`mem-new-delete`](../../semantic/03-memory-and-ownership.md#mem-new-delete) |
| `INK-S0742` | `0x030002E6U` | `SemaOptionalChainUnhandledValue` | `SfinaeEligible` | `optional chaining expression produces a non-void value that must be unwrapped or bound` | [`op-optional-chain`](../../semantic/05-expressions-and-flow.md#op-optional-chain) |
| `INK-S0745` | `0x030002E9U` | `SemaMapLiteralNeedsExpectedType` | `SfinaeEligible` | `map literal requires a concrete expected type` | [`op-collection-literal`](../../semantic/05-expressions-and-flow.md#op-collection-literal) |
| `INK-S0746` | `0x030002EAU` | `SemaCollectionSpreadNoExpectedType` | `SfinaeEligible` | `cannot infer a fixed-size array from this spread without an expected type` | [`op-collection-literal`](../../semantic/05-expressions-and-flow.md#op-collection-literal) |
| `INK-S0747` | `0x030002EBU` | `SemaCollectionCapacityOverflow` | `SfinaeEligible` | `collection literal element count overflows 'usize'` | [`op-collection-literal`](../../semantic/05-expressions-and-flow.md#op-collection-literal) |
| `INK-S0748` | `0x030002ECU` | `SemaCollectionLiteralProtocolAmbiguous` | `SfinaeEligible` | `target type '{TypeName}' implements both list and map collection protocols for spread literal` | [`op-collection-literal`](../../semantic/05-expressions-and-flow.md#op-collection-literal) |
| `INK-S0750` | `0x030002EEU` | `SemaLambdaCaptureInvalid` | `HardError` | `invalid lambda capture '{SymbolName}': {Description}` | [`closure-capture-value`](../../semantic/04-calls-and-lifecycle.md#closure-capture-value)、[`closure-capture-ref`](../../semantic/04-calls-and-lifecycle.md#closure-capture-ref) |
| `INK-S0751` | `0x030002EFU` | `SemaAsyncClosureNotCopyable` | `SfinaeEligible` | `cannot copy the async closure environment for {Context}. {Description}` | [`async-closure-env`](../../semantic/11-coroutines-and-async.md#async-closure-env)、[`conv-implicit-callable`](../../semantic/02-types-and-conversions.md#conv-implicit-callable) |
| `INK-S0753` | `0x030002F1U` | `SemaLambdaTypeInferenceFailed` | `SfinaeEligible` | `cannot infer parameter or return type for lambda expression: {Description}` | [`closure-type-inference`](../../semantic/04-calls-and-lifecycle.md#closure-type-inference) |
| `INK-S0760` | `0x030002F8U` | `SemaInvalidTypeofOperand` | `SfinaeEligible` | `invalid 'typeof' operand: {Description}` | [`ct-typeof`](../../semantic/08-comptime-and-metaprog.md#ct-typeof) |
| `INK-S0770` | `0x03000302U` | `SemaSwitchConditionTypeInvalid` | `SfinaeEligible` | `'switch' condition type '{TypeName}' must be an integer, 'char', 'bool', 'string', or 'enum'` | [`flow-switch`](../../semantic/05-expressions-and-flow.md#flow-switch) |
| `INK-S0771` | `0x03000303U` | `SemaSwitchEmptyRangePattern` | `HardError` | `'switch' range pattern is empty` | [`flow-switch`](../../semantic/05-expressions-and-flow.md#flow-switch) |
| `INK-S0772` | `0x03000304U` | `SemaSwitchDuplicateOrOverlapPattern` | `HardError` | `'switch' pattern duplicates or overlaps a previous case` | [`flow-switch`](../../semantic/05-expressions-and-flow.md#flow-switch) |
| `INK-S0773` | `0x03000305U` | `SemaSwitchDuplicateDefault` | `HardError` | `'switch' statement cannot have more than one 'default' arm` | [`flow-switch`](../../semantic/05-expressions-and-flow.md#flow-switch) |
| `INK-S0774` | `0x03000306U` | `SemaSwitchEnumNotExhaustive` | `HardError` | `'switch' on enum '{TypeName}' is not exhaustive; missing variant '{SymbolName}' or 'default'` | [`flow-switch`](../../semantic/05-expressions-and-flow.md#flow-switch) |
| `INK-S0775` | `0x03000307U` | `SemaBranchTypeUnifyFailed` | `SfinaeEligible` | `incompatible branch types '{Expected}' and '{Actual}' in {Context}` | [`branch-unify`](../../semantic/05-expressions-and-flow.md#branch-unify) |
| `INK-S0780` | `0x0300030CU` | `SemaComptimeForInvalidHeaderOrSource` | `HardError` | `invalid 'comptime for' header or iteration source: {Description}` | [`ct-for`](../../semantic/08-comptime-and-metaprog.md#ct-for) |
| `INK-S0781` | `0x0300030DU` | `SemaComptimeForInvalidJump` | `HardError` | `invalid '{SymbolName}' targeting 'comptime for': {Description}` | [`ct-for`](../../semantic/08-comptime-and-metaprog.md#ct-for) |
| `INK-S0782` | `0x0300030EU` | `SemaUnsupportedSyntax` | `HardError` | `syntax is not supported by this compiler: {Description}` | 当前实现尚不能检查或降低的已解析语法，按[分阶段实施范围](../implementation-roadmap.md#arch-roadmap)判断，不改变语言合法性 |
| `INK-S0783` | `0x0300030FU` | `SemaUnavailableTypeLayout` | `HardError` | `layout is unavailable for type '{TypeName}'` | 当前目标下无法确定类型布局 |

#### arch-sema-async-diagnostics

**协程声明、任务与生成器** `[DONE]`

| 诊断码 | Hex 编号 | 枚举名（`DiagnosticKind`） | SFINAE | 格式模板与参数 | 对应规范 |
| --- | --- | --- | --- | --- | --- |
| `INK-S0790` | `0x03000316U` | `SemaInvalidAsyncDeclaration` | `HardError` | `invalid 'async' declaration: {Description}` | [`async-declaration`](../../semantic/11-coroutines-and-async.md#async-declaration) |
| `INK-S0791` | `0x03000317U` | `SemaUnsupportedTaskResult` | `SfinaeEligible` | `unsupported task result type '{TypeName}': {Description}` | [`async-task`](../../semantic/11-coroutines-and-async.md#async-task) |
| `INK-S0792` | `0x03000318U` | `SemaInvalidAsyncReturnType` | `SfinaeEligible` | `expected 'std.task.Task[T]' as the return type of an async task function, got '{Actual}'` | [`async-declaration`](../../semantic/11-coroutines-and-async.md#async-declaration) |
| `INK-S0793` | `0x03000319U` | `SemaInvalidAwaitContext` | `HardError` | `'await' is not allowed in {Context}` | [`async-await`](../../semantic/11-coroutines-and-async.md#async-await) |
| `INK-S0794` | `0x0300031AU` | `SemaInvalidAwaitOperand` | `SfinaeEligible` | `'await' requires a task rvalue: {Description}` | [`async-await`](../../semantic/11-coroutines-and-async.md#async-await) |
| `INK-S0795` | `0x0300031BU` | `SemaInvalidGeneratorDeclaration` | `HardError` | `invalid 'generator' declaration: {Description}` | [`async-generators`](../../semantic/11-coroutines-and-async.md#async-generators) |
| `INK-S0796` | `0x0300031CU` | `SemaInvalidGeneratorType` | `SfinaeEligible` | `invalid generator type '{TypeName}': {Description}` | [`async-generators`](../../semantic/11-coroutines-and-async.md#async-generators) |
| `INK-S0797` | `0x0300031DU` | `SemaInvalidGeneratorStatement` | `HardError` | `invalid '{SymbolName}' statement: {Description}` | [`async-yield`](../../semantic/11-coroutines-and-async.md#async-yield)、[`async-generators`](../../semantic/11-coroutines-and-async.md#async-generators) |
| `INK-S0798` | `0x0300031EU` | `SemaInvalidForAwaitBinding` | `HardError` | `invalid 'for await' binding: {Description}` | [`async-for-await`](../../semantic/11-coroutines-and-async.md#async-for-await) |
| `INK-S0799` | `0x0300031FU` | `SemaInvalidForAwaitSource` | `SfinaeEligible` | `'for await' requires an 'AsyncGenerator' rvalue: {Description}` | [`async-for-await`](../../semantic/11-coroutines-and-async.md#async-for-await) |

---

## 所有权、构造与流分析 INK-S0800

`INK-S0804` 的 `Description` 依原因取 `already initialized` 或 `loop may write the same binding repeatedly`，关联信息指向声明。用循环外、循环头和体内三处无初值 `const` 对照同一条循环体赋值，体内每轮新建的绑定首次初始化不应触发该码。

| 诊断码 | Hex 编号 | 枚举名（`DiagnosticKind`） | SFINAE | 格式模板与参数 | 对应规范 |
| --- | --- | --- | --- | --- | --- |
| `INK-S0801` | `0x03000321U` | `SemaUseOfUninitializedVar` | `HardError` | `use of uninitialized variable '{SymbolName}'` | [`mem-raii-assign`](../../semantic/03-memory-and-ownership.md#mem-raii-assign) |
| `INK-S0802` | `0x03000322U` | `SemaUseAfterMove` | `HardError` | `use of moved variable '{SymbolName}'` | [`mem-raii-move`](../../semantic/03-memory-and-ownership.md#mem-raii-move) |
| `INK-S0803` | `0x03000323U` | `SemaUseOfMaybeInitializedVar` | `HardError` | `variable '{SymbolName}' may be uninitialized or moved on some control-flow path` | [`mem-raii-assign`](../../semantic/03-memory-and-ownership.md#mem-raii-assign) |
| `INK-S0804` | `0x03000324U` | `SemaConstDelayedInitInLoop` | `HardError` | `cannot initialize 'const' variable '{SymbolName}': {Description}` | [`mem-raii-assign`](../../semantic/03-memory-and-ownership.md#mem-raii-assign)、[`flow-for-classic`](../../semantic/05-expressions-and-flow.md#flow-for-classic) |
| `INK-S0805` | `0x03000325U` | `SemaInvalidPlaceWriteOrMutBorrow` | `SfinaeEligible` | `invalid place operation: {Context}` | [`place-category`](../../semantic/03-memory-and-ownership.md#place-category) |
| `INK-S0806` | `0x03000326U` | `SemaUninitializedLocalReference` | `HardError` | `local reference binding '{SymbolName}' must be initialized upon declaration` | [`place-const-ref-view`](../../semantic/03-memory-and-ownership.md#place-const-ref-view) |
| `INK-S0810` | `0x0300032AU` | `SemaMoveNonMovableType` | `SfinaeEligible` | `cannot move value of non-movable type '{TypeName}'` | [`mem-raii-move`](../../semantic/03-memory-and-ownership.md#mem-raii-move) |
| `INK-S0811` | `0x0300032BU` | `SemaMoveNonMovablePlace` | `HardError` | `cannot move out of {Context}` | [`mem-raii-move`](../../semantic/03-memory-and-ownership.md#mem-raii-move) |
| `INK-S0813` | `0x0300032DU` | `SemaMoveDeferBoundVar` | `HardError` | `cannot move variable '{SymbolName}' because it is bound by an active 'defer' statement` | [`drop-order`](../../semantic/04-calls-and-lifecycle.md#drop-order) |
| `INK-S0814` | `0x0300032EU` | `SemaMoveInLoopWithoutReinit` | `HardError` | `variable '{SymbolName}' is moved in a loop iteration without guaranteed reinitialization` | [`mem-raii-move`](../../semantic/03-memory-and-ownership.md#mem-raii-move) |
| `INK-S0815` | `0x0300032FU` | `SemaReturnNonMovableVar` | `HardError` | `cannot return local variable '{SymbolName}' of non-movable type '{TypeName}'` | [`drop-order`](../../semantic/04-calls-and-lifecycle.md#drop-order) |
| `INK-S0816` | `0x03000330U` | `SemaReturnBlockedByDefer` | `HardError` | `active 'defer' prevents implicit move of '{SymbolName}'. Use an explicit copy or change the deferred access` | [`drop-order`](../../semantic/04-calls-and-lifecycle.md#drop-order) |
| `INK-S0819` | `0x03000333U` | `SemaNotCopyConstructible` | `SfinaeEligible` | `type '{TypeName}' is not copy-constructible` | [`mem-copy-protocol`](../../semantic/03-memory-and-ownership.md#mem-copy-protocol) |
| `INK-S0820` | `0x03000334U` | `SemaNotCopyAssignable` | `SfinaeEligible` | `type '{TypeName}' is not copy-assignable` | [`mem-copy-assign`](../../semantic/03-memory-and-ownership.md#mem-copy-assign) |
| `INK-S0822` | `0x03000336U` | `SemaCallArgBorrowMoveConflict` | `HardError` | `call arguments conflict on variable '{SymbolName}': simultaneous direct borrow and subsequent move` | [`mem-raii-move`](../../semantic/03-memory-and-ownership.md#mem-raii-move) |
| `INK-S0823` | `0x03000337U` | `SemaNotMoveAssignable` | `SfinaeEligible` | `cannot assign an owned rvalue to a live '{TypeName}': {Description}` | [`mem-move-assign`](../../semantic/03-memory-and-ownership.md#mem-move-assign) |
| `INK-S0824` | `0x03000338U` | `SemaInvalidatedAliasAccess` | `HardError` | `{Context} uses an invalidated borrow of '{SymbolName}'` | [`escape-ub-contract`](../../semantic/03-memory-and-ownership.md#escape-ub-contract) |
| `INK-S0825` | `0x03000339U` | `SemaMoveAssignContractViolation` | `HardError` | `invalid '__move_assign__' implementation: {Description}` | [`mem-move-assign`](../../semantic/03-memory-and-ownership.md#mem-move-assign) |
| `INK-S0826` | `0x0300033AU` | `SemaAssignmentLifetimeViolation` | `HardError` | `assignment cannot end the lifetime of its destination or a protected base subobject` | [`mem-raii-assign`](../../semantic/03-memory-and-ownership.md#mem-raii-assign) |
| `INK-S0827` | `0x0300033BU` | `SemaInvalidBufferTakeSource` | `HardError` | `invalid use of the private buffer element transfer: {Description}` | [`mem-buffer-take`](../../semantic/03-memory-and-ownership.md#mem-buffer-take) |
| `INK-S0828` | `0x0300033CU` | `SemaUnrestoredManualMove` | `HardError` | `'{Context}' reaches automatic cleanup without reconstruction after manual move` | [`drop-rebuild`](../../semantic/04-calls-and-lifecycle.md#drop-rebuild) |
| `INK-S0830` | `0x0300033EU` | `SemaCtorDelegationNotFirstStmt` | `HardError` | `constructor delegation 'self.__construct__(...)' or 'super(...)' must be the first statement in '__construct__'` | [`init-syntax-scope`](../../semantic/04-calls-and-lifecycle.md#init-syntax-scope) |
| `INK-S0831` | `0x0300033FU` | `SemaCtorDelegationUsesSelf` | `HardError` | `arguments to 'self.__construct__(...)' or 'super(...)' cannot reference 'self'` | [`init-syntax-scope`](../../semantic/04-calls-and-lifecycle.md#init-syntax-scope) |
| `INK-S0832` | `0x03000340U` | `SemaCtorDelegationCycle` | `HardError` | `cyclic constructor delegation in type '{TypeName}': {CyclePath}` | [`init-syntax-scope`](../../semantic/04-calls-and-lifecycle.md#init-syntax-scope) |
| `INK-S0833` | `0x03000341U` | `SemaCtorMissingSuperCall` | `HardError` | `derived class '{TypeName}' must call 'super(...)' because base class '{Actual}' has no callable default constructor` | [`init-syntax-scope`](../../semantic/04-calls-and-lifecycle.md#init-syntax-scope) |
| `INK-S0834` | `0x03000342U` | `SemaCtorFieldDuplicateInit` | `HardError` | `field '{FieldName}' may be initialized more than once during construction Stage 1` | [`init-definite`](../../semantic/04-calls-and-lifecycle.md#init-definite) |
| `INK-S0835` | `0x03000343U` | `SemaCtorSliceFieldPartialInit` | `HardError` | `cannot initialize sub-field of uninitialized field '{FieldName}' during Stage 1` | [`init-definite`](../../semantic/04-calls-and-lifecycle.md#init-definite) |
| `INK-S0836` | `0x03000344U` | `SemaCtorReadUninitializedField` | `HardError` | `cannot read field '{FieldName}' before it is definitely initialized in Stage 1` | [`init-definite`](../../semantic/04-calls-and-lifecycle.md#init-definite) |
| `INK-S0837` | `0x03000345U` | `SemaCtorMissingFieldInit` | `HardError` | `field '{FieldName}' of '{TypeName}' is not definitely initialized before Stage 1 completes` | [`init-definite`](../../semantic/04-calls-and-lifecycle.md#init-definite) |
| `INK-S0838` | `0x03000346U` | `SemaCtorStage1SelfEscape` | `HardError` | `cannot use whole 'self' or call methods during '__construct__' (Stage 1)` | [`init-complete`](../../semantic/04-calls-and-lifecycle.md#init-complete) |
| `INK-S0840` | `0x03000348U` | `SemaDeferBindsUninitializedVar` | `HardError` | `'defer' statement cannot bind uninitialized or moved variable '{SymbolName}'` | [`drop-defer-control`](../../semantic/04-calls-and-lifecycle.md#drop-defer-control) |
| `INK-S0841` | `0x03000349U` | `SemaDeferMovesOuterVar` | `HardError` | `'defer' body cannot move enclosing variable '{SymbolName}'` | [`drop-order`](../../semantic/04-calls-and-lifecycle.md#drop-order) |
| `INK-S0850` | `0x03000352U` | `SemaDanglingDirectBorrow` | `HardError` | `{Context} directly borrows storage whose lifetime ends at {Description}` | [`escape-lifetime`](../../semantic/03-memory-and-ownership.md#escape-lifetime) |
| `INK-S0851` | `0x03000353U` | `SemaGuardOutlivesMutex` | `HardError` | `mutex '{SymbolName}' is destroyed before its owning guard releases it` | [`drop-guard-checks`](../../semantic/04-calls-and-lifecycle.md#drop-guard-checks) |
| `INK-S0860` | `0x0300035CU` | `SemaControlFlowCrossesBoundary` | `HardError` | `'{SymbolName}' cannot cross a 'defer', function, lambda, or 'comptime' block boundary` | [`drop-defer-control`](../../semantic/04-calls-and-lifecycle.md#drop-defer-control) |
| `INK-S0861` | `0x0300035DU` | `SemaUndefinedBreakContinueTarget` | `HardError` | `'{SymbolName}' target label '{Actual}' not found or not inside a loop/switch` | [`drop-defer-control`](../../semantic/04-calls-and-lifecycle.md#drop-defer-control) |
| `INK-S0870` | `0x03000366U` | `SemaNoreturnFunctionReturns` | `HardError` | `'#[noreturn]' function '{FunctionName}' has a reachable 'return' statement` | [`flow-noreturn`](../../semantic/05-expressions-and-flow.md#flow-noreturn) |
| `INK-S0871` | `0x03000367U` | `SemaNoreturnFunctionFallsThrough` | `HardError` | `'#[noreturn]' function '{FunctionName}' can fall through to the end of its body` | [`flow-noreturn`](../../semantic/05-expressions-and-flow.md#flow-noreturn) |
| `INK-S0872` | `0x03000368U` | `SemaNonVoidFunctionMissingReturn` | `HardError` | `non-void function '{FunctionName}' does not return a value on all control-flow paths` | [`flow-noreturn`](../../semantic/05-expressions-and-flow.md#flow-noreturn) |

---

## 编译期求值、反射与封口 INK-S0900

| 诊断码 | Hex 编号 | 枚举名（`DiagnosticKind`） | SFINAE | 格式模板与参数 | 对应规范 |
| --- | --- | --- | --- | --- | --- |
| `INK-S0901` | `0x03000385U` | `SemaComptimeForbiddenOperation` | `HardError` | `operation '{SymbolName}' is forbidden during compile-time evaluation` | [`ct-materialize`](../../semantic/08-comptime-and-metaprog.md#ct-materialize)、[`ct-slot-addressing`](../../semantic/08-comptime-and-metaprog.md#ct-slot-addressing) |
| `INK-S0902` | `0x03000386U` | `SemaComptimeLinkImportAccess` | `HardError` | `cannot call, read, or dereference '#[linkImport]' symbol '{SymbolName}' at compile time` | [`ct-materialize`](../../semantic/08-comptime-and-metaprog.md#ct-materialize) |
| `INK-S0903` | `0x03000387U` | `SemaComptimeWriteRuntimeStatic` | `HardError` | `cannot mutate runtime static storage '{SymbolName}' during compile-time evaluation` | [`basic-global-init`](../../semantic/01-basic-concepts.md#basic-global-init) |
| `INK-S0904` | `0x03000388U` | `SemaComptimeInvalidPtrCompare` | `HardError` | `pointer comparison at compile time is invalid: {Description}` | [`ct-slot-addressing`](../../semantic/08-comptime-and-metaprog.md#ct-slot-addressing) |
| `INK-S0905` | `0x03000389U` | `SemaComptimePtrOutOfBounds` | `HardError` | `compile-time pointer arithmetic or dereference out of bounds` | [`ct-slot-addressing`](../../semantic/08-comptime-and-metaprog.md#ct-slot-addressing) |
| `INK-S0906` | `0x0300038AU` | `SemaComptimeIntDivByZero` | `HardError` | `integer division or remainder by zero during compile-time evaluation` | [`arith-comptime-vs-fold`](../../semantic/02-types-and-conversions.md#arith-comptime-vs-fold) |
| `INK-S0907` | `0x0300038BU` | `SemaComptimeIndexOutOfBounds` | `HardError` | `compile-time index {ActualValue} out of bounds for length {ExpectedCount}` | [`op-indexing-slicing`](../../semantic/05-expressions-and-flow.md#op-indexing-slicing) |
| `INK-S0908` | `0x0300038CU` | `SemaComptimeFromRawPartsNull` | `HardError` | `'fromRawParts' received 'nullptr' with non-zero length {ActualValue} at compile time` | [`type-builtin-compound`](../../semantic/02-types-and-conversions.md#type-builtin-compound) |
| `INK-S0909` | `0x0300038DU` | `SemaComptimeCheckCastFailed` | `HardError` | `'checkCast' failed during compile-time evaluation: {Description}` | [`conv-checkcast`](../../semantic/02-types-and-conversions.md#conv-checkcast) |
| `INK-S0910` | `0x0300038EU` | `SemaComptimeReadUninitializedSlot` | `HardError` | `compile-time read or move of uninitialized storage slot` | [`ct-slot-addressing`](../../semantic/08-comptime-and-metaprog.md#ct-slot-addressing) |
| `INK-S0911` | `0x0300038FU` | `SemaComptimeInvalidDrop` | `HardError` | `invalid compile-time cleanup of an uninitialized slot or a union with a live nontrivial field` | [`drop-rebuild`](../../semantic/04-calls-and-lifecycle.md#drop-rebuild)、[`mem-union-pod`](../../semantic/03-memory-and-ownership.md#mem-union-pod) |
| `INK-S0912` | `0x03000390U` | `SemaComptimeInactiveUnionField` | `HardError` | `compile-time access to inactive union field '{FieldName}'` | [`mem-union-pod`](../../semantic/03-memory-and-ownership.md#mem-union-pod) |
| `INK-S0913` | `0x03000391U` | `SemaComptimeInvalidOverwrite` | `HardError` | `compile-time write violates overwrite preconditions or target type '{TypeName}'` | [`mem-new-delete`](../../semantic/03-memory-and-ownership.md#mem-new-delete)、[`mem-union-pod`](../../semantic/03-memory-and-ownership.md#mem-union-pod) |
| `INK-S0914` | `0x03000392U` | `SemaComptimeInvalidHeapFree` | `HardError` | `compile-time double free or mismatched deallocation` | [`ct-materialize`](../../semantic/08-comptime-and-metaprog.md#ct-materialize) |
| `INK-S0915` | `0x03000393U` | `SemaComptimeReadonlyMutation` | `HardError` | `cannot mutate read-only storage or '#[mutable]' field through 'const' value at compile time` | [`place-const-value`](../../semantic/03-memory-and-ownership.md#place-const-value)、[`ct-var-scope`](../../semantic/08-comptime-and-metaprog.md#ct-var-scope) |
| `INK-S0916` | `0x03000394U` | `SemaComptimeDanglingBorrow` | `HardError` | `compile-time dereference of dangling pointer or invalidated borrow generation` | [`escape-lifetime`](../../semantic/03-memory-and-ownership.md#escape-lifetime) |
| `INK-S0917` | `0x03000395U` | `SemaComptimeDisallowedGlobalOrRuntimeVarRead` | `HardError` | `cannot read runtime variable or runtime global '{SymbolName}' during compile-time evaluation` | [`basic-global-init`](../../semantic/01-basic-concepts.md#basic-global-init)、[`ct-materialize`](../../semantic/08-comptime-and-metaprog.md#ct-materialize) |
| `INK-S0918` | `0x03000396U` | `SemaExpansionConstantRequiresParamFreeExpr` | `HardError` | `expansion-time constant in {Context} cannot depend on function parameter '{SymbolName}'` | [`ct-expansion-constant`](../../semantic/08-comptime-and-metaprog.md#ct-expansion-constant) |
| `INK-S0919` | `0x03000397U` | `SemaComptimeFromRawPartsInvalid` | `HardError` | `'fromRawParts' violated alignment, provenance, or capacity invariants at compile time: {Description}` | [`type-builtin-compound`](../../semantic/02-types-and-conversions.md#type-builtin-compound)、[`ct-materialize`](../../semantic/08-comptime-and-metaprog.md#ct-materialize)、[`ct-slot-addressing`](../../semantic/08-comptime-and-metaprog.md#ct-slot-addressing) |
| `INK-S0920` | `0x03000398U` | `SemaComptimeStepLimitExceeded` | `HardError` | `compile-time evaluation exceeded step limit ({LimitValue})` | [`ct-limits-io`](../../semantic/08-comptime-and-metaprog.md#ct-limits-io) |
| `INK-S0921` | `0x03000399U` | `SemaComptimeCallDepthExceeded` | `HardError` | `compile-time evaluation exceeded call depth limit ({LimitValue})` | [`ct-limits-io`](../../semantic/08-comptime-and-metaprog.md#ct-limits-io) |
| `INK-S0922` | `0x0300039AU` | `SemaComptimeHeapBytesExceeded` | `HardError` | `compile-time heap allocation exceeded byte limit ({LimitValue})` | [`ct-limits-io`](../../semantic/08-comptime-and-metaprog.md#ct-limits-io) |
| `INK-S0923` | `0x0300039BU` | `SemaComptimeHeapSlotsExceeded` | `HardError` | `compile-time comptime-only heap allocation exceeded slot limit ({LimitValue})` | [`ct-limits-io`](../../semantic/08-comptime-and-metaprog.md#ct-limits-io) |
| `INK-S0924` | `0x0300039CU` | `SemaComptimeHeapLeak` | `HardError` | `compile-time evaluation leaked allocated heap memory` | [`ct-materialize`](../../semantic/08-comptime-and-metaprog.md#ct-materialize) |
| `INK-S0925` | `0x0300039DU` | `SemaMaterializeTypeInadmissible` | `HardError` | `type '{TypeName}' cannot be materialized across compile-time to runtime boundary: {Description}` | [`ct-materialize`](../../semantic/08-comptime-and-metaprog.md#ct-materialize) |
| `INK-S0926` | `0x0300039EU` | `SemaMaterializeMutablePtrForbidden` | `HardError` | `non-null mutable pointer or 'mut_slice' cannot be materialized to runtime constant storage` | [`ct-materialize`](../../semantic/08-comptime-and-metaprog.md#ct-materialize) |
| `INK-S0927` | `0x0300039FU` | `SemaMaterializeNonStaticBorrow` | `HardError` | `cannot materialize pointer or 'slice' referencing compile-time local, heap, temporary, or mutable storage` | [`ct-materialize`](../../semantic/08-comptime-and-metaprog.md#ct-materialize) |
| `INK-S0928` | `0x030003A0U` | `SemaComptimeMoveFromStaticStorage` | `HardError` | `cannot move out of static storage symbol '{SymbolName}' at compile time` | [`ct-materialize`](../../semantic/08-comptime-and-metaprog.md#ct-materialize) |
| `INK-S0929` | `0x030003A1U` | `SemaComptimeNullFuncPtr` | `HardError` | `cannot call or convert a null function pointer during compile-time evaluation` | [`closure-fn-value`](../../semantic/04-calls-and-lifecycle.md#closure-fn-value)、[`conv-implicit-callable`](../../semantic/02-types-and-conversions.md#conv-implicit-callable) |
| `INK-S0930` | `0x030003A2U` | `SemaSandboxAbsolutePathDenied` | `HardError` | `compile-time file I/O denied unauthorized absolute path '{Path}'` | [`ct-limits-io`](../../semantic/08-comptime-and-metaprog.md#ct-limits-io) |
| `INK-S0931` | `0x030003A3U` | `SemaSandboxOutsidePackageDenied` | `HardError` | `compile-time file I/O denied path '{Path}' outside package root` | [`ct-limits-io`](../../semantic/08-comptime-and-metaprog.md#ct-limits-io) |
| `INK-S0932` | `0x030003A4U` | `SemaSandboxResourceRootUnavailable` | `HardError` | `compile-time file I/O requires a mapped resource root for dependency package '{ModuleName}'` | [`ct-limits-io`](../../semantic/08-comptime-and-metaprog.md#ct-limits-io) |
| `INK-S0933` | `0x030003A5U` | `SemaComptimeInvalidSliceRange` | `HardError` | `compile-time slice range is inverted or out of bounds for length {ExpectedCount}` | [`op-indexing-slicing`](../../semantic/05-expressions-and-flow.md#op-indexing-slicing) |
| `INK-S0934` | `0x030003A6U` | `SemaMaterializeInactiveUnion` | `HardError` | `cannot materialize 'union' type '{TypeName}' with no active field` | [`ct-materialize`](../../semantic/08-comptime-and-metaprog.md#ct-materialize) |
| `INK-S0935` | `0x030003A7U` | `SemaComptimeInvalidBufferTake` | `HardError` | `invalid compile-time buffer element transfer: {Description}` | [`mem-buffer-take`](../../semantic/03-memory-and-ownership.md#mem-buffer-take) |
| `INK-S0940` | `0x030003ACU` | `SemaRuntimeTypeInfoMissingReflect` | `SfinaeEligible` | `'runtimeTypeInfo({TypeName})' requires a runtime type or interface marked '#[reflect]'` | [`reflect-runtime`](../../semantic/10-reflection.md#reflect-runtime) |
| `INK-S0941` | `0x030003ADU` | `SemaRuntimeReflectInComptime` | `HardError` | `runtime reflection operation '{SymbolName}' cannot be executed during compile-time evaluation` | [`reflect-runtime`](../../semantic/10-reflection.md#reflect-runtime) |
| `INK-S0942` | `0x030003AEU` | `SemaDeclShapeInvalidType` | `SfinaeEligible` | `'declShape({TypeName})' requires a user-defined nominal Ink type or interface` | [`meta-expand-order`](../../semantic/08-comptime-and-metaprog.md#meta-expand-order) |
| `INK-S0943` | `0x030003AFU` | `SemaAttrAsRecordInvalidType` | `SfinaeEligible` | `'AttrInfo.asRecord[{TypeName}]()' requires a valid pointer pointee type` | [`meta-reflect-attribute`](../../semantic/10-reflection.md#meta-reflect-attribute) |
| `INK-S0944` | `0x030003B0U` | `SemaDynamicReflectNonPolymorphic` | `SfinaeEligible` | `'{SymbolName}' requires a polymorphic class value, reference, pointer, or interface view, found '{Actual}'` | [`reflect-runtime`](../../semantic/10-reflection.md#reflect-runtime) |
| `INK-S0945` | `0x030003B1U` | `SemaRuntimeReflectHandleDirectConstruct` | `HardError` | `runtime reflection handle '{TypeName}' cannot be constructed directly` | [`reflect-runtime`](../../semantic/10-reflection.md#reflect-runtime) |
| `INK-S0946` | `0x030003B2U` | `SemaReflectFindMethodRequiresInterface` | `SfinaeEligible` | `'RuntimeTypeInfo.findMethod[{TypeName}]' requires a concrete interface type argument` | [`reflect-runtime-lookup`](../../semantic/10-reflection.md#reflect-runtime-lookup) |
| `INK-S0947` | `0x030003B3U` | `SemaReflectDeclarationDirectConstruct` | `SfinaeEligible` | `cannot construct '{TypeName}' from its fields or without an existing record` | [`meta-reflect-decl-identity`](../../semantic/10-reflection.md#meta-reflect-decl-identity) |
| `INK-S0948` | `0x030003B4U` | `SemaReflectTypeNameTooLong` | `HardError` | `reflected type name exceeds the UTF-8 byte limit ({LimitValue})` | [`reflect-type-name`](../../semantic/10-reflection.md#reflect-type-name) |
| `INK-S0960` | `0x030003C0U` | `SemaMultipleGlobalAllocators` | `HardError` | `multiple '#[globalAllocator]' declarations found in package '{ModuleName}'` | [`mem-new-delete`](../../semantic/03-memory-and-ownership.md#mem-new-delete) |
| `INK-S0961` | `0x030003C1U` | `SemaInvalidGlobalAllocator` | `HardError` | `invalid '#[globalAllocator]' declaration '{SymbolName}': {Description}` | [`mem-new-delete`](../../semantic/03-memory-and-ownership.md#mem-new-delete) |
| `INK-S0962` | `0x030003C2U` | `SemaLinkImportExportConflict` | `HardError` | `conflicting '#[linkImport]' and '#[linkExport]' for external symbol '{SymbolName}'` | [`ffi-link-symbol`](../../semantic/09-layout-and-ffi.md#ffi-link-symbol) |
| `INK-S0963` | `0x030003C3U` | `SemaDuplicateLinkExportSymbol` | `HardError` | `duplicate '#[linkExport]' external symbol '{SymbolName}' in package` | [`ffi-link-symbol`](../../semantic/09-layout-and-ffi.md#ffi-link-symbol) |
| `INK-S0964` | `0x030003C4U` | `SemaIncompatibleLinkImportSymbol` | `HardError` | `incompatible '#[linkImport]' declarations for external symbol '{SymbolName}' in package` | [`ffi-link-symbol`](../../semantic/09-layout-and-ffi.md#ffi-link-symbol) |
| `INK-S0965` | `0x030003C5U` | `SemaInitHookPriorityGroupCycle` | `HardError` | `cyclic module dependency among '#[init]' hooks in priority group {ActualValue}: {CyclePath}` | [`basic-init-order`](../../semantic/01-basic-concepts.md#basic-init-order) |
| `INK-S0966` | `0x030003C6U` | `SemaGlobalAllocatorNotStaticInit` | `HardError` | `'#[globalAllocator]' declaration '{SymbolName}' must satisfy compile-time static initialization` | [`mem-new-delete`](../../semantic/03-memory-and-ownership.md#mem-new-delete)、[`basic-global-init`](../../semantic/01-basic-concepts.md#basic-global-init) |
| `INK-S0968` | `0x030003C8U` | `SemaGenericStaticFieldNotStaticInit` | `HardError` | `static field '{SymbolName}' of generic type '{TypeName}' requires static initialization` | [`basic-global-init`](../../semantic/01-basic-concepts.md#basic-global-init) |
| `INK-S0969` | `0x030003C9U` | `SemaRuntimeEntryConflict` | `HardError` | `external symbol '{SymbolName}' conflicts with a reserved runtime entry: {Description}` | [`ffi-link-symbol`](../../semantic/09-layout-and-ffi.md#ffi-link-symbol) |
| `INK-S0970` | `0x030003CAU` | `SemaUserCompileError` | `HardError` | `compile error: {Description}` | [`ct-limits-io`](../../semantic/08-comptime-and-metaprog.md#ct-limits-io) |

---

## 语义告警与 Lint 表 INK-S9000

| 诊断码 | Hex 编号 | 枚举名（`DiagnosticKind`） | Lint 名称（`#[allow(...)]`） | 格式模板与参数 | 对应规范 |
| --- | --- | --- | --- | --- | --- |
| `INK-S9001` | `0x03002329U` | `SemaWarnUnusedVariable` | `unused_variable` | `unused variable '{SymbolName}'` | [`attr-model`](../../semantic/08-comptime-and-metaprog.md#attr-model) |
| `INK-S9002` | `0x0300232AU` | `SemaWarnRedundantMove` | `redundant_move` | `redundant 'move' in this value context` | [`mem-raii-move`](../../semantic/03-memory-and-ownership.md#mem-raii-move) |
| `INK-S9003` | `0x0300232BU` | `SemaWarnRedundantCast` | `redundant_cast` | `redundant cast from '{Actual}' to identical type '{Expected}'` | [`conv-redundant-cast`](../../semantic/02-types-and-conversions.md#conv-redundant-cast) |
| `INK-S9004` | `0x0300232CU` | `SemaWarnAlwaysTrueDynCast` | `always_true_dyncast` | `dynamic cast or type test from '{Actual}' to '{Expected}' always succeeds` | [`conv-dyncast`](../../semantic/02-types-and-conversions.md#conv-dyncast) |
| `INK-S9005` | `0x0300232DU` | `SemaWarnUnreachableCode` | `unreachable_code` | `unreachable statement or expression` | [`flow-noreturn`](../../semantic/05-expressions-and-flow.md#flow-noreturn) |
| `INK-S9006` | `0x0300232EU` | `SemaWarnUnreachableDefault` | `unreachable_default` | `unreachable 'default' arm in already-exhaustive 'switch'` | [`flow-switch`](../../semantic/05-expressions-and-flow.md#flow-switch) |
| `INK-S9007` | `0x0300232FU` | `SemaWarnDeprecatedUse` | `deprecated` | `use of deprecated declaration '{SymbolName}': {Description}` | [`attr-model`](../../semantic/08-comptime-and-metaprog.md#attr-model) |
| `INK-S9008` | `0x03002330U` | `SemaWarnConstantOverflow` | `constant_overflow` | `constant integer operation wraps around in type '{TypeName}'` | [`arith-comptime-vs-fold`](../../semantic/02-types-and-conversions.md#arith-comptime-vs-fold) |
| `INK-S9009` | `0x03002331U` | `SemaWarnShiftOutOfRange` | `shift_out_of_range` | `constant shift amount {ActualValue} reaches or exceeds the width of '{TypeName}'` | [`arith-int-shift`](../../semantic/02-types-and-conversions.md#arith-int-shift) |
| `INK-S9010` | `0x03002332U` | `SemaWarnFloatDivByZero` | `float_div_by_zero` | `constant floating-point division by zero produces IEEE-754 infinity or NaN` | [`arith-float`](../../semantic/02-types-and-conversions.md#arith-float) |
| `INK-S9011` | `0x03002333U` | `SemaWarnConstantOobIndex` | `constant_oob_index` | `constant index {ActualValue} is out of bounds for array of length {ExpectedCount}` | [`escape-ub-contract`](../../semantic/03-memory-and-ownership.md#escape-ub-contract) |
| `INK-S9012` | `0x03002334U` | `SemaWarnDanglingDeferAlias` | `dangling_defer_alias` | `'defer' accesses alias '{SymbolName}' whose target may be invalidated before scope exit` | [`escape-ub-contract`](../../semantic/03-memory-and-ownership.md#escape-ub-contract) |
| `INK-S9013` | `0x03002335U` | `SemaWarnOverwriteLiveNonTrivial` | `overwrite_live_non_trivial` | `'new[ptr]' may overwrite a live non-trivially destructible object without calling '__deinit__'` | [`mem-new-delete`](../../semantic/03-memory-and-ownership.md#mem-new-delete) |
| `INK-S9014` | `0x03002336U` | `SemaWarnUnknownLint` | `unknown_lint` | `unknown lint name '{LintName}'` | [`attr-lint-names`](../../semantic/08-comptime-and-metaprog.md#attr-lint-names) |
| `INK-S9015` | `0x03002337U` | `SemaUserCompileWarning` | `compile_warning` | `compile warning: {Description}` | [`ct-limits-io`](../../semantic/08-comptime-and-metaprog.md#ct-limits-io) |
| `INK-S9016` | `0x03002338U` | `SemaWarnUnusedPointerResult` | `unused_pointer_result` | `unused result of pointer operation '{SymbolName}'` | [`op-deref`](../../semantic/05-expressions-and-flow.md#op-deref) |
| `INK-S9017` | `0x03002339U` | `SemaWarnUnusedTask` | `unused_task` | `unused task of type '{TypeName}'` | [`async-task`](../../semantic/11-coroutines-and-async.md#async-task) |
| `INK-S9018` | `0x0300233AU` | `SemaWarnSuspendWithLock` | `suspend_with_lock` | `'{Context}' may suspend while a mutex guard is held` | [`async-frame`](../../semantic/11-coroutines-and-async.md#async-frame) |
| `INK-S9019` | `0x0300233BU` | `SemaWarnManualMove` | `manual_move` | `manual move leaves '{Context}' empty. {Description}` | [`drop-rebuild`](../../semantic/04-calls-and-lifecycle.md#drop-rebuild) |
| `INK-S9020` | `0x0300233CU` | `SemaWarnMixedFieldDefaults` | `mixed_field_defaults` | `default initializer for '{FieldName}' runs after the default initializer for '{SymbolName}', which is declared later` | [`init-default-synth`](../../semantic/04-calls-and-lifecycle.md#init-default-synth) |
| `INK-S9021` | `0x0300233DU` | `SemaWarnCalleeMutation` | `callee_mutation` | `argument evaluation may modify the callee slot. {Description}` | [`closure-fn-value`](../../semantic/04-calls-and-lifecycle.md#closure-fn-value) |
| `INK-S9022` | `0x0300233EU` | `SemaWarnDiscardedLock` | `discarded_lock` | `temporary lock guard is released {Context}` | [`drop-guard-checks`](../../semantic/04-calls-and-lifecycle.md#drop-guard-checks) |
| `INK-S9023` | `0x0300233FU` | `SemaWarnStaleCasExpected` | `stale_cas_expected` | `empty retry loop leaves '{SymbolName}' unchanged. Consider 'compareExchangeObserved'` | [`basic-cas-retry`](../../semantic/01-basic-concepts.md#basic-cas-retry) |

---

## ICE 诊断码表

| 诊断码 | Hex 编号 | 枚举名（`DiagnosticKind`） | 格式模板与参数 | 触发不变量 |
| --- | --- | --- | --- | --- |
| `INK-S9901` | `0x030026ADU` | `SemaIcePhaseInvariantViolation` | `semantic phase invariant violated in {Context}: {Description}` | 模块未按 Phase 0–5 栅栏推进、对未注册 `ModuleId` 操作或封口阶段缺失已定型表 |
| `INK-S9902` | `0x030026AEU` | `SemaIceUnresolvedDependentNode` | `unresolved dependent AST or placeholder type reached {Context}: {Description}` | 未代入模板参数、未定型字面量或待展开拼接残留在具体 HIR 中 |
| `INK-S9903` | `0x030026AFU` | `SemaIceTypeTableCorruption` | `type or layout table invariant violated for '{TypeName}': {Description}` | 规范类型去重表冲突、非法 `TypeId` 或在布局应已就绪时缺少 [`requiresTargetLayout` 判定必需的布局](types.md#arch-sema-layout-ffi) |
| `INK-S9904` | `0x030026B0U` | `SemaIceComptimeLedgerCorruption` | `comptime evaluator state corruption in {Context}: {Description}` | 解释器遇到非法 `AllocId`、`ConstPtrVal` 损坏或 HIR 节点类型与操作数不匹配 |
| `INK-S9905` | `0x030026B1U` | `SemaIceHirContractViolation` | `HIR invariant violated in {Context}: {Description}` | `FlowAnalyzer` 结束后仍残留 `AssignmentMode::Undetermined`、缺少可达分支的赋值计划或非法 `CleanupScopeId` 嵌套 |

> [!NOTE]
> 外部 `.inkmeta` 容器损坏、悬空记录引用与不兼容构建版本统一归属用户级硬错误 [`INK-M0001`–`INK-M0003`](../inkmeta/format.md#arch-inkmeta-diagnostics)，由 [`PackageMetadataStore`](../inkmeta/schema.md#arch-inkmeta-reuse) 通过 `std::expected<..., MetaError>` 返回以支持整会话丢弃并从源码重建 `SemaSession`，绝不经 `reportICE` 终止进程。

---

### arch-sema-lint-allow

**Lint 注册表与 `#[allow(...)]` 作用域抑制栈** `[DONE]`

`LintRegistry` 构造时一次性登记[语义告警表](#语义告警与-lint-表-ink-s9000)中的 Lint 名称及其组别名。组 `unused` 覆盖 `unused_variable`、`unused_pointer_result` 和 `unused_task`，`all` 覆盖除 `unknown_lint` 外的全部语义告警。

`LintDescriptor::LintBit` 为内置单项的零基位号。取该表公开编号 `INK-Snnnn` 的十进制数值 `N`，按 `N - 9001` 计算，掩码为 `std::uint64_t{1} << LintBit`。先以不回绕的整数检查位号在 `[0, 63]` 内，再检查唯一性。退役编号和位号永久保留，不得重排或复用。组由成员位按位或生成，不占新位。分配超出位宽须先扩展[交换格式](../inkmeta/format.md#arch-inkmeta-wire)，不能截断或取模。

用全部现役单项的位并集校验每份掩码，写入与[兼容读取](../inkmeta/schema.md#arch-inkmeta-validate)都拒绝未登记位及退役位。逐项仅置一位，改变注册顺序并从无源码依赖读回，核对原名及组展开。另测首位 `unused_variable`、末位边界、保留空洞及越界登记。

`LintRegistry::registerExtensions` 按[告警名称规则](../../semantic/08-comptime-and-metaprog.md#attr-lint-names)校验[工具链清单](../toolchain/quality/lint.md#arch-quality-lint)，失败返回配置错误。注册表拥有通过校验的规范名字符串，[`SemaContext`](session.md#arch-sema-session) 只读共享该表。`resolveLintMask` 只查询内置位，未命中时调用 `isExtension`，扩展不消耗位号。

接受扩展项时保留 [`RawLintIdentifiers`](expand.md#arch-sema-attr-pipeline) 的规范名。对启用扩展检查的会话，在下述守卫入栈、独立快照及局部覆盖处并行保存有效扩展名集合和显式 `all` 标志。通过 [`SemaSession::recordExtensionLintScope`](session.md#arch-sema-session) 按展开后声明、正文及操作身份记录快照，包含平铺前无 `DefId` 的外层贡献。`isExtensionSuppressed` 按规范名命中或显式 `all` 判断，未记录位置返回 `std::nullopt`。不能从位集合是否全满反推 `all`。

## 作用域传播规则

1. **词法叠加**。按 [`attr-model`](../../semantic/08-comptime-and-metaprog.md#attr-model) 确定属性适用范围。进入对应节点时用 `AllowScopeGuard` 将当前有效值与新增位按位或后压栈，离开时弹栈。`currentEffectiveMask()` 读取栈顶，空栈返回零。检查 Lambda 时把捕获初始化器留在进入守卫之前。生成的节点从插入位置开始叠加。
2. **独立词法环境**。在平铺或离开作用域前保存定义点的完整有效值。声明、[独立语法正文](generics.md#arch-sema-syntax-root)、[静态校验项](expand.md#arch-sema-validation-items)与已降级函数体分别写入 `SemDeclHeader`、`SyntaxRootRecord`、`StaticValidationItem` 与 `HirFuncBody` 的 `InheritedAllowLintMask`。保留无 `DefId` 的外层节点贡献的位。进入另一个定义的检查、流分析或编译期调用时，用 `LintSnapshotGuard` 直接将对应快照作为新栈顶（含零掩码），返回或提前失败时弹栈恢复原值。无源码实例化先恢复[语法正文](../inkmeta/schema.md#arch-inkmeta-bodies)的快照，再检查内部语法。
3. **局部覆盖**。在平铺前为每个延迟操作保留其位置的有效掩码，执行后恢复。对 `HirCompileDiagExpr`，将有独立告警环境的 `ComptimeBlock`、局部函数与 Lambda 分别建为独立求值体，构建时核对操作的掩码与所属体快照相同，禁止跨环境合并。内层调用的切换见[求值体入口](comptime.md#arch-sema-comptime)，无源码恢复见[正文记录](../inkmeta/schema.md#arch-inkmeta-bodies)。
4. **未知名称**。按 [`attr-lint-names`](../../semantic/08-comptime-and-metaprog.md#attr-lint-names) 判为未登记时，在压入当前属性之前用外层掩码处理 [`INK-S9014`](#语义告警与-lint-表-ink-s9000)，主范围取对应的 [`LintIdentifier::Span`](expand.md#arch-sema-attr-pipeline)。命令行中的未知名称按最终告警策略交付，`SourceId` 无效，不参与[诊断验证协议](../toolchain/quality/testing.md#arch-quality-verify)中的源码标记匹配。

回归覆盖在 `#[allow(unused_variable)] comptime if (true) ${ ... }` 内声明的公开模板。分别在本包和无源码依赖的消费包首次实例化时检查相同的未使用局部变量，均应抑制 `INK-S9001`。移除外层属性后，两条路径均按当前策略处理该告警。

另在同一函数相邻位置放置 `#[allow(compile_warning)] comptime { compileWarning("A"); }` 和 `comptime { compileWarning("B"); }`。在源码和无源码模板实例化中均只交付 B。

### arch-sema-lint-policy

**语义告警的应用顺序** `[DONE]`

1. `emitWarning` 先按产生位置的有效词法掩码检查。命中即抑制，命令行不能恢复。其余告警按[候选副作用归属](#arch-sema-candidate-effects)决定是否进入正式处理。
2. 正式处理时按顺序遍历 [`SemaSessionOptions::LintOverrides`](session.md#arch-sema-session)。用 `LintRegistry::resolveLintMask` 匹配单项和组，取最后一项匹配的级别。无匹配项时保留原始告警级别。`Allow` 抑制，`Warn` 交付告警，`Deny` 按错误交付并使本包编译失败。交付时写入 [Core 有效级别](../toolchain/diagnostics.md#arch-core-diagnostic-severity)。升格只影响交付级别和包编译结果，不记为代入失败，不设置 `HasHardError` 或增加 `SemaDiagEmitter::hardErrorCount()`。
3. 同包复用按[告警保存与重放](../inkmeta/schema.md#arch-inkmeta-warnings)复验当前有序策略。词法掩码只记录定义位置的属性，不混入命令行覆盖。回归覆盖 `-A unused -D unused_variable` 及其逆序，未受词法抑制的未使用局部变量应分别升格为错误和被抑制。

```cpp
namespace ink::sema
{
    struct LintDescriptor
    {
            std::uint16_t LintBit = 0;
            std::string_view Name;
            core::DiagnosticKind DiagKind = core::DiagnosticKind::Unknown;
    };

    class LintRegistry final
    {
        public:
            LintRegistry();
            bool registerExtensions(std::span<const std::pair<std::string, std::string>> PrefixAndRuleNames, std::string& Error);
            bool isExtension(std::string_view Name) const noexcept;
            std::span<const std::string> extensionNames() const noexcept;

            std::optional<std::uint64_t> resolveLintMask(std::string_view Name) const noexcept;
            std::optional<std::uint16_t> bitForDiagnostic(core::DiagnosticKind Kind) const noexcept;
            std::span<const LintDescriptor> descriptors() const noexcept;

        private:
            std::vector<LintDescriptor> Descriptors;
            std::unordered_map<std::string_view, std::uint64_t> NameToMask;
            std::vector<std::string> ExtensionNames;
    };

    class LintScopeStack final
    {
        public:
            LintScopeStack() = default;

            void pushAllowMask(std::uint64_t Mask);
            void pushSnapshot(std::uint64_t EffectiveMask);
            void popAllowMask() noexcept;
            bool isAllowed(std::uint16_t LintBit) const noexcept;
            std::uint64_t currentEffectiveMask() const noexcept; // 供快照 HirFuncBody::InheritedAllowLintMask

        private:
            std::vector<std::uint64_t> ActiveMasks;
    };

    class AllowScopeGuard final
    {
        public:
            AllowScopeGuard(LintScopeStack& Stack, std::uint64_t Mask)
                : Stack(Stack)
            {
                Stack.pushAllowMask(Mask);
            }

            ~AllowScopeGuard() noexcept
            {
                Stack.popAllowMask();
            }

            AllowScopeGuard(const AllowScopeGuard&) = delete;
            AllowScopeGuard& operator=(const AllowScopeGuard&) = delete;

        private:
            LintScopeStack& Stack;
    };

    class LintSnapshotGuard final
    {
        public:
            LintSnapshotGuard(LintScopeStack& Stack, std::uint64_t EffectiveMask)
                : Stack(Stack)
            {
                Stack.pushSnapshot(EffectiveMask);
            }

            ~LintSnapshotGuard() noexcept
            {
                Stack.popAllowMask();
            }

            LintSnapshotGuard(const LintSnapshotGuard&) = delete;
            LintSnapshotGuard& operator=(const LintSnapshotGuard&) = delete;

        private:
            LintScopeStack& Stack;
    };
} // namespace ink::sema
```
