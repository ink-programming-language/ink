# `ink::hir` 模块容器、语句与表达式节点

- **源码路径**：`src/include/ink/hir/`（`hir_module.h`、`hir_stmt.h`、`hir_expr.h`）、`src/lib/hir/`
- **关联规范**：[`place-category`](../../semantic/03-memory-and-ownership.md#place-category)、[`drop-order`](../../semantic/04-calls-and-lifecycle.md#drop-order)、[`init-complete`](../../semantic/04-calls-and-lifecycle.md#init-complete)、[`flow-switch`](../../semantic/05-expressions-and-flow.md#flow-switch)、[`basic-exec-order`](../../semantic/01-basic-concepts.md#basic-exec-order)

---

### arch-hir-containers

**包、模块、函数体与局部槽位（`HirModule`、`HirFuncBody`）** `[DONE]`

每个已完成检查的具体函数（普通函数、具体方法、单态化函数实例、Lambda 调用入口、`#[init]` 钩子、`Wrap` 包装体与原实现及合成生命周期方法）对应一个 `HirFuncBody`。函数体内所有形参、接收者、闭包环境、`sret` 返回槽、局部变量、脱糖产生的语句级临时对象以及作用域临时对象统一登记在 `LocalSlots` 表中；[流分析](../sema/flow.md#arch-sema-move-drop)为需要运行期区分初始化状态或条件清理的槽分配 `DropFlagId`。标志编号以 `DropFlagCount` 为上界。

`HirFuncBody` 具有明确的两阶段生命周期：[`HirBuilder::sealBeforeFlow`](builder.md#arch-hir-builder) 产出可变视图 [`MutableHirFuncBody`](builder.md#arch-hir-builder)（槽位与作用域头托管于 `HirBuilder` 的稳定 `std::deque`，块语句与作用域清理动作暂存于对应缓冲并经 `MutableBlockNodes`/`MutableAssignNodes`/`MutableReturnNodes` 免 `const_cast` 回填），供 [`FlowAnalyzer`](../sema/flow.md#arch-sema-move-drop) 回填 `AssignmentMode`、`ReturnTransferKind`、`DropFlag`、条件清理动作与循环重入重置；流分析完成后调用 [`HirBuilder::finalizeAfterFlow`](builder.md#arch-hir-builder) 将所有切片冻结为 `HirArena` 中的只读 `const HirFuncBody*`，此后不得再修改。

```cpp
namespace ink::hir
{
    struct LocalSlotId
    {
            static constexpr std::uint32_t InvalidIndex = 0xFFFF'FFFFU;
            std::uint32_t Index = InvalidIndex;

            constexpr bool valid() const noexcept
            {
                return Index != InvalidIndex;
            }

            constexpr bool operator==(const LocalSlotId& Other) const noexcept = default;
    };

    struct DropFlagId
    {
            static constexpr std::uint32_t InvalidIndex = 0xFFFF'FFFFU;
            std::uint32_t Index = InvalidIndex;

            constexpr bool valid() const noexcept
            {
                return Index != InvalidIndex;
            }

            constexpr bool operator==(const DropFlagId& Other) const noexcept = default;
    };

    struct CleanupScopeId
    {
            static constexpr std::uint32_t InvalidIndex = 0xFFFF'FFFFU;
            std::uint32_t Index = InvalidIndex;

            constexpr bool valid() const noexcept
            {
                return Index != InvalidIndex;
            }

            constexpr bool operator==(const CleanupScopeId& Other) const noexcept = default;
    };

    enum class LocalSlotKind : std::uint8_t
    {
        Param,
        ReceiverSelf,
        ClosureEnv,
        SretTarget,
        LocalVar,
        StmtTemporary,
        ScopeTemporary,
        OuterComptimeVar, // 合成求值体引用外层词法块持久 comptime var 槽（通过 OuterComptimeVarKey 绑定到 ComptimeEvaluator::PersistentComptimeVarAllocIds）
    };

    struct HirLocalSlot
    {
            LocalSlotId Id;
            LocalSlotKind Kind = LocalSlotKind::LocalVar;
            core::Name Name = core::NAME_None;
            TypeId Type;
            bool IsMutable = false;
            bool IsReferenceBinding = false;
            DropFlagId DropFlag;
            std::uint64_t OuterComptimeVarKey = 0; // 仅 OuterComptimeVar 有效（与 ComptimeEvaluator::PersistentComptimeVarAllocIds 64 位键严格一致）
            core::SourceRange Span;
    };

    enum class PartialMoveStepKind : std::uint8_t
    {
        FieldOrTuple,
        ConstArrayIndex,
        DynamicArrayIndex,
    };

    struct PartialMoveStep
    {
            PartialMoveStepKind Kind = PartialMoveStepKind::FieldOrTuple;
            std::uint32_t FieldOrTupleOrdinal = 0;
            std::uint64_t ConstArrayIndex = 0;
            LocalSlotId DynamicIndexSlot;
    };

    struct PartialMovePath
    {
            std::span<const PartialMoveStep> Steps;
    };

    struct StmtTemporaryCleanup
    {
            LocalSlotId Slot;
            // 有效时用于短路/条件子表达式产生的条件临时对象清理：进入所在块/循环轮次时置 false，
            // TypeChecker 在条件分支内经 HirStmtExpr + HirSetDropFlagStmt(ConditionFlag, true) 置位，
            // 语句尾检查为 true 则析构并重置为 false（HirShortCircuitLogicalExpr 本身不附加标志字段）。
            DropFlagId ConditionFlag;
            std::span<const PartialMovePath> PartialMoveExclusions; // 支持单次解构从同一临时宿主移出多个分量
    };

    enum class CleanupActionKind : std::uint8_t
    {
        DropSlotUnconditional,
        DropSlotIfFlagged,
        DropSlotWithPartialExclusion,
        DeferStmtBlock,
        Inactive, // 占位，退出时跳过，保留其他动作的 ActionIndex
    };

    struct HirCleanupAction
    {
            CleanupActionKind Kind = CleanupActionKind::DropSlotUnconditional;
            LocalSlotId TargetSlot;
            DropFlagId ConditionFlag;
            std::span<const PartialMovePath> PartialMoveExclusions;
            const class HirBlockStmt* DeferBody = nullptr;
            core::SourceRange Span;
    };

    struct HirCleanupScope
    {
            CleanupScopeId Id;
            CleanupScopeId Parent;
            bool IsLoopBodyScope = false;
            bool IsDeferBoundary = false;
            std::span<const HirCleanupAction> Actions;
    };

    enum class InlineHintKind : std::uint8_t
    {
        None,
        Hint,
        Always,
        Never,
    };

    enum class SynthLifecycleTag : std::uint8_t
    {
        None,
        DefaultCtor,
        MemberwiseCopyCtor,
        MemberwiseCopyAssign,
        DropInPlace,
        DynamicGlobalInit,
    };

    struct HirFuncBody
    {
            DefId OwnerDef;
            const MonomorphKey* InstanceKey = nullptr;
            SemFuncSig Signature;
            std::uint32_t WrapLayerDepth = 0; // @wrap 嵌套层深（0 表示非原实现辅助体；>= 1 区分多层包装内层原实现）
            SynthLifecycleTag SynthTag = SynthLifecycleTag::None;
            InlineHintKind InlineHint = InlineHintKind::None; // 承载函数、方法与 LambdaExpr 的 #[inline(...)] 提示
            bool IsCold = false; // 承载函数、方法与 LambdaExpr 的 #[cold] 标记
            bool IsComptimeOnly = false;
            bool IsNoReturn = false;
            bool IsDelegatingConstructor = false;
            bool HasClosureEnvParam = false;
            bool UsesSretSlot = false; // 唯一由 hir::usesIndirectSretReturn(Types.target(), Types, Layouts, Signature) 计算
            std::uint64_t InheritedAllowLintMask = 0;
            std::span<const HirLocalSlot> LocalSlots;
            std::uint32_t DropFlagCount = 0;
            CleanupScopeId ParamCleanupScope; // RootBlock->Scope 的父作用域，拥有形参的清理计划见 arch-sema-move-drop
            std::span<const HirCleanupScope> CleanupScopes;
            const class HirBlockStmt* RootBlock = nullptr;
            core::SourceId Source;
            core::SourceRange Span;
            bool IsFinalized = false;
    };

    enum class GlobalInitKind : std::uint8_t
    {
        StaticMaterialized, // 满足 basic-global-init 静态初始化条件，加载时直接就绪
        DynamicRuntime,     // 运行期动态初始化（含零初始化预备槽、按 basic-init-order 执行初始化体与逆序退出析构）
        ExternImport,       // #[linkImport] 外部导入全局变量，无本地初始化器
    };

    struct HirGlobalVar
    {
            static constexpr std::uint32_t InvalidFieldOrdinal = 0xFFFF'FFFFU;

            DefId GlobalDef;
            const MonomorphKey* HostInstanceKey = nullptr;
            std::uint32_t DirectFieldOrdinal = InvalidFieldOrdinal; // 仅名义类型（class/struct/union/enum）运行期 static 字段有效，供 SymbolMangler 编码稳定名称
            TypeId Type;
            std::uint64_t ExplicitAlign = 0;
            std::uint32_t ExpandedOrder = 0; // 同模块内动态全局变量与非泛型动态静态字段的确定性初始化序
            GlobalInitKind InitKind = GlobalInitKind::StaticMaterialized;
            bool IsConst = false;
            bool HasInteriorMutability = false;
            bool IsLinkImport = false;
            bool IsLinkExport = false;
            bool NeedsInitGuard = false; // 泛型运行期静态字段采用动态初始化时为 true，生成一次性 InitGuard（linkonce_odr）
            bool NeedsExitDestructor = false; // InitKind == DynamicRuntime && !HasTrivialDrop 时为 true，构造完成后登记逆序退出析构
            AbiKind LinkAbi = AbiKind::Ink;
            core::Name ExternalSymbolName = core::NAME_None;
            ConstValId MaterializedInit; // InitKind == StaticMaterialized 时有效
            const HirFuncBody* DynamicInitBody = nullptr; // InitKind == DynamicRuntime 时有效（SynthTag == DynamicGlobalInit）
    };

    struct HirInitHookEntry
    {
            DefId HookFuncDef;
            std::uint32_t OwnerModuleIndex = 0;
            std::int64_t Priority = 0;
            std::uint32_t ExpandedOrder = 0;
    };

    class HirModule final
    {
        public:
            explicit HirModule(std::uint32_t ModuleId, std::string CanonicalPath);

            std::uint32_t moduleId() const noexcept;
            std::string_view canonicalPath() const noexcept;

            void addConcreteFunction(const HirFuncBody* Body);
            void addGlobalVar(const HirGlobalVar& Global);
            void addInitHook(const HirInitHookEntry& Hook);
            void addEmittedNominalType(TypeId ConcreteType);

            std::span<const HirFuncBody* const> functions() const noexcept;
            std::span<const HirGlobalVar> globals() const noexcept;
            std::span<const HirInitHookEntry> initHooks() const noexcept;
            std::span<const TypeId> nominalTypes() const noexcept;

        private:
            std::uint32_t ModuleIndex = 0;
            std::string CanonicalModulePath;
            std::vector<const HirFuncBody*> Functions;
            std::vector<HirGlobalVar> Globals;
            std::vector<HirInitHookEntry> InitHooks;
            std::vector<TypeId> NominalTypes;
    };
} // namespace ink::hir
```

---

### arch-hir-stmts

**结构化语句与词法清理链（`HirStmt`）** `[DONE]`

`HirCleanupScope::Actions` 按注册顺序保存，`ActionIndex` 是该序列中稳定的零基下标，替换动作不改变编号。仅退出时按 [`drop-order`](../../semantic/04-calls-and-lifecycle.md#drop-order) 逆序执行已生效的动作。[元数据](../inkmeta/schema.md#arch-inkmeta-bodies)往返必须保留编号。`StmtTemporaries` 及 `CondTemporaries` 与词法动作分开登记，同一清理不重复挂载。拥有形参的绑定与局部槽标志变化见[流分析](../sema/flow.md#arch-sema-move-drop)。

`HirStmt` 只保留运行时与编译期求值共用的最小结构化语句集。

| `HirStmtKind` | 语义与关键字段 |
| --- | --- |
| `Block` | 关联 `CleanupScopeId`、可选可跳出目标 `BreakTargetId` 与 `std::span<const HirStmt* const>`。块体 `comptime for` 采用双层可跳出块编码：外层总包装块携带 `OuterBreakTargetId`（响应 `break` 跳出整组展开块），每次迭代的子块各自携带独立的 `IterContinueTargetId`（响应 `continue` 仅跳出当次迭代并落入下一展开块）。正常到达块尾时退出当前清理作用域 |
| `SlotInit` | 将 `InitValue` 就地写入 `Slot`，执行该槽初始化标志更新与 `StmtTemporaries` 清理 |
| `Assign` | 保存 `Target`、`Value`、`IsCompoundAssign`、`DeferTopLevelIndexBoundsCheck`、`OriginalSourceCategory`、`StmtTemporaries` 和[降级时](../sema/check.md#arch-sema-hir-hooks)的写入模式。[流分析](../sema/flow.md#arch-sema-move-drop)回填后禁止残留 `AssignmentMode::Undetermined`，违者触发 [`INK-S9905`](../sema/diagnostics.md#ice-诊断码表) |
| `Expr` | 求值独立表达式，在语句末尾按 [`escape-lifetime`](../../semantic/03-memory-and-ownership.md#escape-lifetime) 逆序清理本语句挂载的 `StmtTemporaries`（支持短路条件 `ConditionFlag` 置位/重置与临时宿主多路径部分移出排除） |
| `SetDropFlag` | 显式写入 `(Flag, Value)`。用于循环重入和短路等额外标记，普通槽状态转换直接由[对应操作](../sema/flow.md#arch-sema-move-drop)完成 |
| `If` | 条件表达式 `Cond`、`CondTemporaries`、`ThenBlock` 与可选 `ElseBlock` |
| `Switch` | 外围 `InitScope`、可选多条 `InitStmts`、判别值作用域 `ScrutineeScope`（`InitScope` 的子作用域，以 `ScopeTemporary` 托管 `Scrutinee` 产生的全部临时对象，确保分支内提前 `return`/`break`/`continue` 沿作用域链自动析构而不泄漏）、判别值 `Scrutinee`、`IsStringSwitch`、`CasesCoverFullDomain`（供发散分析判断无 `default` 的全覆盖 `switch`）、由 `HirSwitchPattern`（单值 / 闭区间；半开区间由 [`SwitchChecker`](../sema/check.md#arch-sema-typecheck) 归一化）组成的 `HirSwitchArm[]` 与可选 `DefaultBlock` |
| `While` / `DoWhile` | 循环外围 `OuterScope`、循环条件 `Cond`、`CondTemporaries`、`CondIsLiteralTrue` 标记与循环体 `BodyBlock`（自建 `IsLoopBodyScope = true` 的内层清理作用域） |
| `ForClassic` | 外围 `InitScope`、可选多条 `InitStmts`（支持多绑定 `VarDecl` 与 `SimpleStmtList`）、可选 `Cond`、`CondTemporaries`、`CondIsLiteralTrue`、循环体 `BodyBlock`（含当轮清理作用域）与独立 `StepBlock`。`BodyBlock` 内的 `continue` 先沿作用域链清理至对应 `BodyBlock` 再进入 `StepBlock` |
| `Return` | 记录当前点 `FromScope`、可选返回值表达式 `Value`、`TransferKind`（`DirectOrCopy` 或 `ImplicitMove`，由 [`FlowAnalyzer`](../sema/flow.md#arch-sema-move-drop) 按 [`mem-raii-move`](../../semantic/03-memory-and-ownership.md#mem-raii-move) 回填）与 `StmtTemporaries`。按 [`drop-order`](../../semantic/04-calls-and-lifecycle.md#drop-order) 顺序完成求值、拷贝/移入返回槽、语句临时清理、词法作用域与 `ParamCleanupScope` 逆序清理及返回 |
| `Break` / `Continue` | 记录当前点 `FromScope` 与目标循环、`switch` 或可跳出块的 `TargetScope` 与 `TargetLoopOrSwitchId`。执行器与代码生成器均沿父链从 `FromScope` 逆序执行清理直至 `TargetScope`（不含 `TargetScope` 自身） |
| `DeferReg` | 标记某条 `(CleanupScopeId, ActionIndex)` 指向的 `DeferStmtBlock` 动作在当前语句位置正式激活；在此点之前的提前退出不执行该 `defer` |
| `RollbackClassVptr` | 按[合成析构入口](../sema/check.md#arch-sema-hir-hooks)的位置要求，将 `SelfSlot` 指向对象的首槽 `vptr` 覆写为 `TargetBaseClass` 静态虚表地址 |
| `Unreachable` | 置于发散调用或静态不可达路径末尾，对应 `ComptimeEvaluator` 内部断言与 LLVM `unreachable` |

```cpp
namespace ink::hir
{
    enum class PlaceCategory : std::uint8_t
    {
        MutablePlace,
        ConstPlace,
        Rvalue,
    };

    enum class HirStmtKind : std::uint8_t
    {
        Block,
        SlotInit,
        Assign,
        Expr,
        SetDropFlag,
        If,
        Switch,
        While,
        DoWhile,
        ForClassic,
        Return,
        Break,
        Continue,
        DeferReg,
        RollbackClassVptr,
        Unreachable,
    };

    enum class AssignmentMode : std::uint8_t
    {
        Undetermined,
        FirstOrRebuildInit,
        CustomCopyAssign,
        ConditionalInitOrCopyAssign,
        DropThenMoveReplace,
        ConditionalDropThenMoveReplace,
        UnionFieldInit,
        TrivialBitwiseStore,
        UnalignedPackedScalarOp,
    };

    enum class SwitchPatternKind : std::uint8_t
    {
        SingleValue,
        ClosedRange,
    };

    enum class ReturnTransferKind : std::uint8_t
    {
        DirectOrCopy,
        ImplicitMove,
    };

    struct HirSwitchPattern
    {
            SwitchPatternKind Kind = SwitchPatternKind::SingleValue;
            ConstValId LowOrSingle;
            ConstValId HighBound; // 仅 ClosedRange 有效
    };

    struct HirSwitchArm
    {
            std::span<const HirSwitchPattern> Patterns;
            const class HirBlockStmt* Body = nullptr;
    };

    class HirStmt
    {
        public:
            constexpr HirStmtKind kind() const noexcept
            {
                return Kind;
            }

            constexpr core::SourceId source() const noexcept
            {
                return Source;
            }

            constexpr core::SourceRange span() const noexcept
            {
                return Span;
            }

        protected:
            friend class HirArena;

            constexpr HirStmt(HirStmtKind Kind, core::SourceId Source, core::SourceRange Span) noexcept
                : Kind(Kind),
                  Source(Source),
                  Span(Span)
            {
            }

        private:
            HirStmtKind Kind;
            core::SourceId Source;
            core::SourceRange Span;
    };

    class HirBlockStmt final : public HirStmt
    {
        public:
            using HirStmt::HirStmt;
            CleanupScopeId Scope;
            std::uint32_t BreakTargetId = 0; // 非零时允许运行期 break/continue 跳出（展开后的块体 comptime for）
            std::span<const HirStmt* const> Statements;
    };

    class HirSlotInitStmt final : public HirStmt
    {
        public:
            using HirStmt::HirStmt;
            LocalSlotId Slot;
            const class HirExpr* InitValue = nullptr;
            std::span<const StmtTemporaryCleanup> StmtTemporaries;
    };

    class HirAssignStmt final : public HirStmt
    {
        public:
            using HirStmt::HirStmt;
            AssignmentMode Mode = AssignmentMode::Undetermined;
            const class HirExpr* Target = nullptr;
            const class HirExpr* Value = nullptr;
            ResolvedMethodRef CopyAssignMethod;
            ResolvedMethodRef CopyCtorMethod; // 仅 ConditionalInitOrCopyAssign 的未初始化分支有效
            DropFlagId TargetDropFlag;
            std::uint32_t UnionActiveFieldIndex = 0; // 仅 UnionFieldInit 有效
            frontend::ast::AssignOpKind PackedScalarCompoundOp = frontend::ast::AssignOpKind::Assign;
            bool IsCompoundAssign = false; // 复合赋值脱糖结果；FlowAnalyzer 据此禁止右侧移动直接左值目标
            bool DeferTopLevelIndexBoundsCheck = false; // 用于 a[i] = f()：先求 a、i 与 f()，最后执行越界检查与写入
            PlaceCategory OriginalSourceCategory = PlaceCategory::Rvalue; // 解构赋值保留源分量原始地点分类
            std::span<const StmtTemporaryCleanup> StmtTemporaries;
    };

    class HirExprStmt final : public HirStmt
    {
        public:
            using HirStmt::HirStmt;
            const class HirExpr* Expr = nullptr;
            std::span<const StmtTemporaryCleanup> StmtTemporaries;
    };

    class HirSetDropFlagStmt final : public HirStmt
    {
        public:
            using HirStmt::HirStmt;
            DropFlagId Flag;
            bool Value = false;
    };

    class HirIfStmt final : public HirStmt
    {
        public:
            using HirStmt::HirStmt;
            const class HirExpr* Cond = nullptr;
            std::span<const StmtTemporaryCleanup> CondTemporaries;
            const HirBlockStmt* ThenBlock = nullptr;
            const HirBlockStmt* ElseBlock = nullptr;
    };

    class HirWhileStmt final : public HirStmt
    {
        public:
            using HirStmt::HirStmt;
            CleanupScopeId OuterScope;
            const class HirExpr* Cond = nullptr;
            std::span<const StmtTemporaryCleanup> CondTemporaries;
            bool CondIsLiteralTrue = false;
            const HirBlockStmt* BodyBlock = nullptr;
            std::uint32_t LoopTargetId = 0;
    };

    class HirDoWhileStmt final : public HirStmt
    {
        public:
            using HirStmt::HirStmt;
            CleanupScopeId OuterScope;
            const HirBlockStmt* BodyBlock = nullptr;
            const class HirExpr* Cond = nullptr;
            std::span<const StmtTemporaryCleanup> CondTemporaries;
            bool CondIsLiteralTrue = false;
            std::uint32_t LoopTargetId = 0;
    };

    class HirForClassicStmt final : public HirStmt
    {
        public:
            using HirStmt::HirStmt;
            CleanupScopeId InitScope;
            std::span<const HirStmt* const> InitStmts;
            const class HirExpr* Cond = nullptr;
            std::span<const StmtTemporaryCleanup> CondTemporaries;
            bool CondIsLiteralTrue = false;
            const HirBlockStmt* BodyBlock = nullptr;
            const HirBlockStmt* StepBlock = nullptr;
            std::uint32_t LoopTargetId = 0;
    };

    class HirSwitchStmt final : public HirStmt
    {
        public:
            using HirStmt::HirStmt;
            CleanupScopeId InitScope;
            std::span<const HirStmt* const> InitStmts;
            CleanupScopeId ScrutineeScope; // InitScope 的子作用域，持有 Scrutinee 产生的全部 ScopeTemporary
            const class HirExpr* Scrutinee = nullptr;
            bool IsStringSwitch = false;
            bool CasesCoverFullDomain = false;
            std::span<const HirSwitchArm> Arms;
            const HirBlockStmt* DefaultBlock = nullptr;
            std::uint32_t SwitchTargetId = 0;
    };

    class HirReturnStmt final : public HirStmt
    {
        public:
            using HirStmt::HirStmt;
            CleanupScopeId FromScope;
            const class HirExpr* Value = nullptr;
            ReturnTransferKind TransferKind = ReturnTransferKind::DirectOrCopy;
            std::span<const StmtTemporaryCleanup> StmtTemporaries;
    };

    class HirJumpStmt final : public HirStmt
    {
        public:
            using HirStmt::HirStmt;
            CleanupScopeId FromScope;
            CleanupScopeId TargetScope;
            std::uint32_t TargetLoopOrSwitchId = 0;
    };

    class HirDeferRegStmt final : public HirStmt
    {
        public:
            using HirStmt::HirStmt;
            CleanupScopeId Scope;
            std::uint32_t ActionIndex = 0;
    };

    class HirRollbackClassVptrStmt final : public HirStmt
    {
        public:
            using HirStmt::HirStmt;
            LocalSlotId SelfSlot;
            TypeId TargetBaseClass;
    };

    class HirUnreachableStmt final : public HirStmt
    {
        public:
            using HirStmt::HirStmt;
    };
} // namespace ink::hir
```

---

### arch-hir-exprs

**定型表达式、地点分类与两阶段构造计划（`HirExpr`）** `[DONE]`

每个 `HirExpr` 节点头部统一携带五个语义不变量：规范类型 `Type`（`TypeId`）、[地点分类](../../semantic/03-memory-and-ownership.md#place-category) `Category`（`MutablePlace` / `ConstPlace` / `Rvalue`）、[打包结构体未对齐传播标记](../../semantic/09-layout-and-ffi.md#layout-packed) `IsUnalignedPacked`、来源文件 `Source`（支持跨模块 `quote`/`@decorator` 展开后的精确诊断与 [`readFile`](../../semantic/08-comptime-and-metaprog.md#ct-limits-io) 基准路径解析）以及 `Span`。

`HirConditionalExpr` 以节点头部的 `Category` 区分两种合流结果。地点形式的正常入边传递选中的存储位置（含接口视图所需的表信息），不创建拥有结果的临时槽。值形式允许各分支共用同一最终目的槽。发散边不提供合流输入。[`buildConditional`](builder.md#arch-hir-builder) 保存[类型检查](../sema/check.md#arch-sema-typecheck)传入的结果类别和对齐标记。

## 两阶段构造计划（`ConstructPlan`）

`ConstructPlan` 分别记录目标槽角色 `TargetKind` 与初始化操作 `InitKind`。内部 `self.__construct__(...)` 使用 `DelegatedSelf`，与外部调用选择了委托构造器的 `CompleteObject` 分开表示。`InstallTargetVptr` 与 `InitHooksToRun` 由[构造完成点计划](../sema/flow.md#arch-sema-construction)分别确定。解释器与代码生成器只消费这两个字段，不从目标槽角色或被调方的 `IsDelegatingConstructor` 反推收尾动作。

## 重复序列的来源与目标槽

按 [`op-collection-literal`](../../semantic/05-expressions-and-flow.md#op-collection-literal) 降级内置数组时，使用 `ConstructInitKind::ArrayElementsOrRepeat` 并将 `HirConstructExpr::IsRepeat` 置位，`N` 从目标数组类型读取。`OrderedEvalArgs` 只存一个已定型的来源表达式（含所需转换），`ParamToEvalOrderMap` 为空。解释器和 AOT 按以下方式消费这一节点。

- `N == 0` 仍执行该操作数。独立结果临时的清理放在求值后立即执行，并从语句尾清理中排除。原地点及其他临时沿用各自的清理登记。
- `N == 1` 把元素 0 作为唯一初始化目标传入来源表达式。地点走拷贝构造，右值沿用普通直接初始化路径，包括向嵌套构造或调用透传目的地址。
- `N >= 2` 只保存一次地点地址或一个拥有结果的临时槽。循环按递增下标，以保存的同一来源对每个目的槽执行元素类型的拷贝构造计划，包含首尾两项。元素 0 从不作为后续来源。

列表协议由 `TypeChecker` 生成 `HirStmtExpr`，在创建构建器后按相同方式求值一次来源。按值传参把上述目的槽换为本次调用的形参，按只读引用传参则使各次 `__list_push__` 绑定同一地点或临时。用循环表示重复调用，零次时只做来源求值与相应清理，之后执行 `__list_finish__`。协议调用无需设置 `IsRepeat`。

> [!NOTE]
> - 解构赋值、联合体直接成员赋值与隐式基类切片的构建步骤见 [Sema 降级挂钩](../sema/check.md#arch-sema-hir-hooks)。
> - `HirStmtExpr` 的求值与清理契约固定为：先按序执行 `Block` 中全部语句，再求值 `ResultExpr`（写出到目标槽或结果寄存器），最后按[作用域清理约定](#arch-hir-stmts)退出 `Block`，确保 `ResultExpr` 可安全读取 `Block` 内声明的局部槽。
> - `HirConstructExpr`、`HirCallExpr` 与 `HirMakeClosureExpr` 均同时支持局部目标槽（`DestinationSlot` / `SretDestSlot`）与任意地点表达式（`DestinationPlaceExpr` / `SretDestPlaceExpr`），以保证 `#[nonmovable]` 对象在结构体字段、数组元素、元组分量、联合体活跃字段与闭包捕获槽中均直接就地构造。

```cpp
namespace ink::hir
{
    enum class HirExprKind : std::uint8_t
    {
        ConstVal,
        SlotRef,
        GlobalRef,
        FuncRef,
        FieldAccess,
        TupleElement,
        ArrayOrSliceIndex,
        SliceRange,
        Deref,
        BindRef,
        AddressOf,
        MoveSlot,
        UnaryArith,
        BinaryArith,
        ShortCircuitLogical,
        Cast,
        CheckCast,
        Call,
        Construct,
        HeapNew,
        PlacementNew,
        HeapDelete,
        PtrTake,
        ExplicitDeinit,
        MakeClosure,
        DynamicReflectQuery,
        EvalQuote,
        ConstructMetaType,
        MetaTypeIs,
        ComptimeTypeQuery,
        CompileDiag,
        Conditional,
        StmtExpr,
        Trap,
    };

    enum class HirUnaryOpKind : std::uint8_t
    {
        Plus,
        Negate,
        BitNot,
        LogicalNot,
    };

    enum class HirBinaryOpKind : std::uint8_t
    {
        Add, // 对 string 表达内建字符串拼接
        Sub,
        Mul,
        Div,
        Mod,
        BitAnd,
        BitOr,
        BitXor,
        Shl,
        Shr,
        Eq, // 对 string 表达 UTF-8 按字节相等比较
        Ne,
        Lt, // 对 string 表达 UTF-8 按字节序比较
        Le,
        Gt,
        Ge,
    };

    enum class DynamicReflectQueryKind : std::uint8_t
    {
        TypeOf,
        SizeOf,
        AlignOf,
    };

    enum class ComptimeTypeQueryKind : std::uint8_t
    {
        TypeInfo,
        DeclShape,
        RuntimeTypeInfo,
        IsUnmanaged,
        IsMovable,
        IsCopyConstructible,
        IsCopyAssignable,
        HasEq,
        HasLt,
        HasLe,
        HasGt,
        HasGe,
    };

    enum class MetaTypeConstructKind : std::uint8_t
    {
        Pointer,
        Reference,
        Slice,
        Array,
        Tuple,
        Function,
        CodeFragment,
        NominalOrAliasInstance, // 编译期动态泛型实例化（如 Box[T]、Alias[T]）
    };

    // 与 docs/semantic/10-reflection.md#reflect-runtime 全部 50 个运行期反射方法及句柄判等（共 51 项）一一对应（SSOT）。
    enum class HirRuntimeReflectOpKind : std::uint16_t
    {
        // RuntimeTypeInfo (16)
        TypeInfoName,
        TypeInfoKind,
        TypeInfoSize,
        TypeInfoAlign,
        TypeInfoBaseType,
        TypeInfoDirectInterfaces,
        TypeInfoAllInterfaces,
        TypeInfoFields,
        TypeInfoMethods,
        TypeInfoTagStorageIsSigned,
        TypeInfoVariants,
        TypeInfoTags,
        TypeInfoFindField,
        TypeInfoFindMethod,
        TypeInfoFindMethodInInterface,
        TypeInfoFindTag,
        // RuntimeFieldInfo (16)
        FieldName,
        FieldOffset,
        FieldSize,
        FieldAlign,
        FieldType,
        FieldIsPublic,
        FieldIsConst,
        FieldIsMutable,
        FieldIsPacked,
        FieldIsRef,
        FieldTags,
        FieldFindTag,
        FieldGetPtr,
        FieldGetMutPtr,
        FieldRawPtrConst,
        FieldRawPtrMut,
        // RuntimeMethodInfo (8)
        MethodSourceInterface,
        MethodName,
        MethodIsPublic,
        MethodIsStatic,
        MethodIsVirtual,
        MethodParamCount,
        MethodTags,
        MethodFindTag,
        // RuntimeVariantInfo (6)
        VariantName,
        VariantIsSigned,
        VariantSignedVal,
        VariantUnsignedVal,
        VariantTags,
        VariantFindTag,
        // RuntimeTagInfo (4)
        TagName,
        TagType,
        TagRawData,
        TagAsPtr,
        // 跨模块规范身份判等 (1)
        HandleEqual,
    };

    enum class HirAtomicOpKind : std::uint16_t
    {
        Load,
        Store,
        Swap,
        CompareExchange,
        FetchAdd,
        FetchSub,
        FetchAnd,
        FetchOr,
        FetchXor,
        Fence,
    };

    enum class HirMutexOpKind : std::uint16_t
    {
        Init,
        Destroy,
        Lock,
        TryLock,
        Unlock,
    };

    // 与 WellKnownItemKind（sema/session.md#arch-sema-core-items）及 FunctionEmitter（codegen/emit.md#arch-codegen-functions）对齐。
    // runtimeSizeOf/runtimeAlignOf 与 ptrAddr/(*T).fromAddr 已由 DynamicReflectQuery 与 HirCastKind 表达，不在此重复。
    enum class HirIntrinsicKind : std::uint8_t
    {
        None,
        PtrAdd,
        PtrByteOffset,
        PtrAlignUp,
        SliceFromRawParts,
        MutSliceFromRawParts,
        IndexUnchecked,
        CharFromU32,
        Swap,
        DefaultInitElement,
        CopyInitElement,
        FloatToString,
        RawAlloc,
        RawFree,
        RawAllocArray,
        RawFreeArray,
        ReadFile,
        ReadFileBytes,
        AttrInfoAsRecord,
        RuntimeReflectOp,
        AtomicOp,
        MutexOp,
    };

    // 显式整数编码即运行期 __ink_trap(kind_code) 的单一事实来源映射。
    enum class HirTrapKind : std::uint32_t
    {
        Unreachable = 0,
        DivideByZero = 1,
        BoundsCheck = 2,
        NullDeref = 3,
        NullFuncCall = 4,
        NullFuncPtrToFunc = 5,
        FromRawPartsNull = 6,
        CheckCastFailed = 7,
        CapacityOverflow = 8,
        OutOfMemory = 9,
        AlignmentViolation = 10,
        ContractAssertion = 11,
    };

    enum class HirCastKind : std::uint8_t
    {
        IntExtendOrTrunc,
        FloatExtendOrTrunc,
        IntToFloat,
        FloatToIntSaturating,
        BoolToInt,
        CharToInt,
        U8ToChar,
        EnumToInt,
        BitCast,
        PtrToAddr,
        AddrToPtr,
        ExtractPtrData,
        PtrBitCast,
        ImplicitAddConst, // *T -> *const T、&T -> &const T、mut_slice[T] -> slice[T]（编译期合法）
        ExplicitConstCast, // constCast（编译期禁止，报 INK-S0901）
        ClassPtrOrRefUpcast,
        ClassValueSliceCopy,
        MakeInterfaceFatPtr,
        ParentInterfaceUpcast,
        DynamicTypeTestIs, // 表达式类型为 bool；被测目标类型单独保存在 HirCastExpr::TestedTargetType
        DynamicCastPtr,
        FuncNameToFuncValue,
        FuncPtrToFuncValue,
        ClosureToFuncPtr, // 无捕获闭包转单槽 func_ptr
        EraseClosureToFuncValue,
        ArrayToSliceView,
    };

    enum class HirCallDispatchKind : std::uint8_t
    {
        DirectStatic,
        ClassVirtualSlot,
        InterfaceVirtualSlot,
        IndirectTwoSlotFunc,
        IndirectSingleSlotFuncPtr,
        CompilerIntrinsic,
    };

    enum class ConstructTargetKind : std::uint8_t
    {
        CompleteObject,
        BaseSubobject,
        DelegatedSelf,
    };

    enum class ConstructInitKind : std::uint8_t
    {
        UserConstructorCall,
        AggregateFieldList,
        ActiveUnionField,
        SynthesizedMemberwiseCopy,
        UserCopyCtorCall,
        ArrayElementsOrRepeat,
        DirectValueInit, // 用于 new i32(42)、new[p] type(i32) 与元组就地构造
    };

    struct ConstructPlan
    {
            ConstructTargetKind TargetKind = ConstructTargetKind::CompleteObject;
            ConstructInitKind InitKind = ConstructInitKind::AggregateFieldList;
            TypeId ConstructedType;
            ResolvedMethodRef SelectedCtorOrCopy;
            std::uint32_t ActiveUnionFieldIndex = 0;
            bool InstallTargetVptr = false;
            std::span<const ResolvedMethodRef> InitHooksToRun;
    };

    class HirExpr
    {
        public:
            constexpr HirExprKind kind() const noexcept
            {
                return Kind;
            }

            constexpr TypeId type() const noexcept
            {
                return ExprType;
            }

            constexpr PlaceCategory category() const noexcept
            {
                return Category;
            }

            constexpr bool isUnalignedPacked() const noexcept
            {
                return IsUnalignedPacked;
            }

            constexpr core::SourceId source() const noexcept
            {
                return Source;
            }

            constexpr core::SourceRange span() const noexcept
            {
                return Span;
            }

        protected:
            friend class HirArena;

            constexpr HirExpr(HirExprKind Kind, TypeId ExprType, PlaceCategory Category, bool IsUnalignedPacked, core::SourceId Source, core::SourceRange Span) noexcept
                : Kind(Kind),
                  Category(Category),
                  IsUnalignedPacked(IsUnalignedPacked),
                  ExprType(ExprType),
                  Source(Source),
                  Span(Span)
            {
            }

        private:
            HirExprKind Kind;
            PlaceCategory Category;
            bool IsUnalignedPacked;
            TypeId ExprType;
            core::SourceId Source;
            core::SourceRange Span;
    };

    struct HirQuoteArg
    {
            bool IsDynamicIdent = false; // false 为 $(...) 插值实参，true 为 $#(...) 动态标识符名实参
            const class HirExpr* Expr = nullptr;
    };

    class HirConstValExpr final : public HirExpr
    {
        public:
            using HirExpr::HirExpr;
            ConstValId Value;
    };

    class HirSlotRefExpr final : public HirExpr
    {
        public:
            using HirExpr::HirExpr;
            LocalSlotId Slot;
    };

    class HirGlobalRefExpr final : public HirExpr
    {
        public:
            using HirExpr::HirExpr;
            DefId GlobalDef;
            const MonomorphKey* HostInstance = nullptr;
    };

    class HirFuncRefExpr final : public HirExpr
    {
        public:
            using HirExpr::HirExpr;
            DefId FuncDef;
            const MonomorphKey* InstanceKey = nullptr;
    };

    class HirFieldAccessExpr final : public HirExpr
    {
        public:
            using HirExpr::HirExpr;
            const HirExpr* Base = nullptr;
            std::uint32_t FieldIndex = 0; // 名义类型索引 NominalTypeInfo::Fields；匿名闭包索引 SemType::ClosureCaptures
    };

    class HirTupleElementExpr final : public HirExpr
    {
        public:
            using HirExpr::HirExpr;
            const HirExpr* Base = nullptr;
            std::uint32_t ElementIndex = 0;
    };

    class HirArrayOrSliceIndexExpr final : public HirExpr
    {
        public:
            using HirExpr::HirExpr;
            const HirExpr* Base = nullptr;
            const HirExpr* IndexExpr = nullptr;
            bool Unchecked = false;
    };

    class HirSliceRangeExpr final : public HirExpr
    {
        public:
            using HirExpr::HirExpr;
            const HirExpr* Base = nullptr;
            const HirExpr* StartExpr = nullptr;
            const HirExpr* EndExpr = nullptr;
            bool Inclusive = false;
    };

    class HirDerefExpr final : public HirExpr
    {
        public:
            using HirExpr::HirExpr;
            const HirExpr* PtrExpr = nullptr;
    };

    class HirBindRefExpr final : public HirExpr
    {
        public:
            using HirExpr::HirExpr;
            const HirExpr* TargetPlace = nullptr; // 将地点表达式绑定为 &T 或 &const T
            bool IsConstRef = false;
    };

    class HirMoveSlotExpr final : public HirExpr
    {
        public:
            using HirExpr::HirExpr;
            LocalSlotId Slot;
            // 空路径表示整槽。部分移出的数组下标与清理排除路径均保留目标 usize 全宽。
            std::span<const PartialMoveStep> PartialMovePath;
    };

    class HirAddressOfExpr final : public HirExpr
    {
        public:
            using HirExpr::HirExpr;
            const HirExpr* PlaceExpr = nullptr;
            bool IsDirectUnionFieldAddr = false; // 区分 new[&u.f] / new[std.builtin.addrOf(u.f)] 与经指针变量中转的 new[p]
    };

    class HirUnaryArithExpr final : public HirExpr
    {
        public:
            using HirExpr::HirExpr;
            HirUnaryOpKind Op = HirUnaryOpKind::Plus;
            const HirExpr* Operand = nullptr;
    };

    class HirBinaryArithExpr final : public HirExpr
    {
        public:
            using HirExpr::HirExpr;
            HirBinaryOpKind Op = HirBinaryOpKind::Add;
            const HirExpr* Lhs = nullptr;
            const HirExpr* Rhs = nullptr;
    };

    class HirShortCircuitLogicalExpr final : public HirExpr
    {
        public:
            using HirExpr::HirExpr;
            bool IsLogicalOr = false;
            const HirExpr* Lhs = nullptr;
            const HirExpr* Rhs = nullptr;
    };

    class HirCastExpr final : public HirExpr
    {
        public:
            using HirExpr::HirExpr;
            HirCastKind CastKind = HirCastKind::IntExtendOrTrunc;
            const HirExpr* Operand = nullptr;
            TypeId TestedTargetType; // DynamicTypeTestIs 保存被测目标类型（ExprType 恒为 bool）
    };

    class HirCheckCastExpr final : public HirExpr
    {
        public:
            using HirExpr::HirExpr;
            const HirExpr* Operand = nullptr;
            TypeId TargetType;
    };

    // 供 HirBuilder::buildCall 接收的纯聚合描述子（避免外部构造受保护基类 HirCallExpr）。
    struct HirCallDesc
    {
            TypeId ResultType;
            PlaceCategory Category = PlaceCategory::Rvalue;
            bool IsUnalignedPacked = false;
            core::SourceRange Span;
            HirCallDispatchKind Dispatch = HirCallDispatchKind::DirectStatic;
            HirIntrinsicKind Intrinsic = HirIntrinsicKind::None;
            std::uint16_t IntrinsicSubOp = 0; // RuntimeReflectOp / AtomicOp / MutexOp 的子操作码
            TypeId IntrinsicTargetType; // 泛型反射与元素原语（如 findMethod[I]、getPtr[T]、DefaultInitElement）的目标类型
            DefId DirectCallee;
            const MonomorphKey* CalleeInstance = nullptr;
            std::uint32_t VirtualSlotIndex = 0;
            TypeId TargetInterfaceType;
            const HirExpr* IndirectCalleeOrReceiver = nullptr;
            std::span<const HirExpr* const> OrderedEvalArgs;
            std::span<const std::uint32_t> ParamToEvalOrderMap; // 0 基索引对齐 SemFuncSig::Params（不含接收者）
            std::span<const std::uint32_t> VariadicEvalIndices;
            LocalSlotId SretDestSlot;
            const HirExpr* SretDestPlaceExpr = nullptr; // 非空时直接就地构造到指定字段/数组元素/元组/联合体/捕获地点
            ConstructTargetKind SretTargetKind = ConstructTargetKind::CompleteObject;
    };

    class HirCallExpr final : public HirExpr
    {
        public:
            using HirExpr::HirExpr;
            HirCallDispatchKind Dispatch = HirCallDispatchKind::DirectStatic;
            HirIntrinsicKind Intrinsic = HirIntrinsicKind::None;
            std::uint16_t IntrinsicSubOp = 0;
            TypeId IntrinsicTargetType;
            DefId DirectCallee;
            const MonomorphKey* CalleeInstance = nullptr;
            std::uint32_t VirtualSlotIndex = 0;
            TypeId TargetInterfaceType;
            const HirExpr* IndirectCalleeOrReceiver = nullptr;
            std::span<const HirExpr* const> OrderedEvalArgs;
            std::span<const std::uint32_t> ParamToEvalOrderMap;
            std::span<const std::uint32_t> VariadicEvalIndices;
            LocalSlotId SretDestSlot;
            const HirExpr* SretDestPlaceExpr = nullptr;
            ConstructTargetKind SretTargetKind = ConstructTargetKind::CompleteObject;
    };

    class HirConstructExpr final : public HirExpr
    {
        public:
            using HirExpr::HirExpr;
            ConstructPlan Plan;
            LocalSlotId DestinationSlot;
            const HirExpr* DestinationPlaceExpr = nullptr; // 非空时直接就地构造到目标地点
            bool IsRepeat = false; // 区分 [sideEffect(); 0] 与空数组字面量
            std::span<const HirExpr* const> OrderedEvalArgs;
            std::span<const std::uint32_t> ParamToEvalOrderMap;
    };

    class HirHeapNewExpr final : public HirExpr
    {
        public:
            using HirExpr::HirExpr;
            ConstructPlan Plan;
            std::span<const HirExpr* const> OrderedEvalArgs;
            std::span<const std::uint32_t> ParamToEvalOrderMap;
    };

    class HirPlacementNewExpr final : public HirExpr
    {
        public:
            using HirExpr::HirExpr;
            ConstructPlan Plan;
            const HirExpr* PlacementAddress = nullptr;
            bool IsDirectUnionFieldAddr = false;
            std::span<const HirExpr* const> OrderedEvalArgs;
            std::span<const std::uint32_t> ParamToEvalOrderMap;
    };

    class HirHeapDeleteExpr final : public HirExpr
    {
        public:
            using HirExpr::HirExpr;
            const HirExpr* PtrExpr = nullptr;
    };

    class HirPtrTakeExpr final : public HirExpr
    {
        public:
            using HirExpr::HirExpr;
            const HirExpr* PtrExpr = nullptr;
    };

    class HirExplicitDeinitExpr final : public HirExpr
    {
        public:
            using HirExpr::HirExpr;
            const HirExpr* PlaceExpr = nullptr;
    };

    class HirMakeClosureExpr final : public HirExpr
    {
        public:
            using HirExpr::HirExpr;
            LocalSlotId DestinationSlot;
            const HirExpr* DestinationPlaceExpr = nullptr; // 非空时直接就地构造到目标地点（支持 #[nonmovable] 捕获闭包）
            std::span<const HirExpr* const> CaptureInits;
    };

    class HirDynamicReflectQueryExpr final : public HirExpr
    {
        public:
            using HirExpr::HirExpr;
            DynamicReflectQueryKind QueryKind = DynamicReflectQueryKind::TypeOf;
            const HirExpr* Operand = nullptr;
    };

    class HirEvalQuoteExpr final : public HirExpr
    {
        public:
            using HirExpr::HirExpr;
            frontend::ast::CodeSlotKind SlotKind = frontend::ast::CodeSlotKind::Expr;
            std::uint32_t QuoteTemplateId = 0; // 会话全局 ID（.inkmeta 反序列化 CheckedHirEvalBody 时由 LocalRef 重映射分配，无跨包冲突）
            std::span<const HirQuoteArg> OrderedArgs; // 按源码深度优先出现顺序统一排列 $(...) 与 $#(...)，与 TokenCursor 回放分配的 SubstitutionIndex 一一对应
    };

    class HirConstructMetaTypeExpr final : public HirExpr
    {
        public:
            using HirExpr::HirExpr;
            MetaTypeConstructKind ConstructKind = MetaTypeConstructKind::Pointer;
            bool IsConstQual = false; // 仅 Pointer/Reference 有效
            bool IsMutSlice = false; // 仅 Slice 有效（true 为 mut_slice，false 为 slice）
            bool IsCVariadic = false; // 仅 Function 有效
            DefId TemplateDef; // 仅 NominalOrAliasInstance 有效
            const HirExpr* ParentMetaTypeExpr = nullptr; // 嵌套泛型路径（如 Outer[T].Inner[U]）的外层元类型表达式
            AbiKind FuncAbi = AbiKind::Ink;
            frontend::ast::FuncTypeSpelling FuncSpelling = frontend::ast::FuncTypeSpelling::Func;
            // Function 时 [0..N-2] 为形参类型、末项为返回类型；CodeFragment 时第 0 项为 CodeKind 表达式；NominalOrAliasInstance 时配合 ParamIndexMap 支持命名/默认实参
            std::span<const HirExpr* const> TypeOrValueOperands;
            std::span<const std::uint32_t> ParamIndexMap; // 空表示按位置 0..K-1 对应；非空表示第 i 个操作数绑定到目标模板参数下标（未覆盖项取模板默认值）
    };

    class HirMetaTypeIsExpr final : public HirExpr
    {
        public:
            using HirExpr::HirExpr;
            const HirExpr* LhsTypeExpr = nullptr;
            const HirExpr* RhsTypeExpr = nullptr;
    };

    class HirComptimeTypeQueryExpr final : public HirExpr
    {
        public:
            using HirExpr::HirExpr;
            ComptimeTypeQueryKind QueryKind = ComptimeTypeQueryKind::TypeInfo;
            const HirExpr* TypeExpr = nullptr;
            std::uint32_t QueryingModuleIndex = 0; // 捕获 HIR 构建时的查询模块索引，保证跨模块 quote 拼接后可见性敏感查询（isCopyConstructible/hasEq 等）语义准确
    };

    class HirCompileDiagExpr final : public HirExpr
    {
        public:
            using HirExpr::HirExpr;
            bool IsWarning = false;
            const HirExpr* MessageExpr = nullptr;
    };

    class HirConditionalExpr final : public HirExpr
    {
        public:
            using HirExpr::HirExpr;
            const HirExpr* Cond = nullptr;
            const HirExpr* ThenExpr = nullptr;
            const HirExpr* ElseExpr = nullptr;
    };

    class HirStmtExpr final : public HirExpr
    {
        public:
            using HirExpr::HirExpr;
            const HirBlockStmt* Block = nullptr;
            const HirExpr* ResultExpr = nullptr;
    };

    class HirTrapExpr final : public HirExpr
    {
        public:
            using HirExpr::HirExpr;
            HirTrapKind TrapKind = HirTrapKind::Unreachable;
    };
} // namespace ink::hir
```

> [!NOTE]
> `OrderedEvalArgs` 按[求值顺序](../../semantic/01-basic-concepts.md#basic-exec-order)排列。`ParamToEvalOrderMap` 以固定形参下标索引，`VariadicEvalIndices` 以 C 变参尾部的位置索引，两表的值均为 `OrderedEvalArgs` 的零基下标，互不重叠且合计覆盖全部实参。接收者独立保存。尾部每项指向[提升后](../sema/check.md#arch-sema-overload)的表达式，无尾参时列表为空。`buildCall` 将两表复制到 arena；[调用点封送](../codegen/abi.md#arch-codegen-abi)从已求值项取值，不再执行表达式。例如 `f(b = expr1(), a = expr2())` 的固定映射为 `[1, 0]`。
