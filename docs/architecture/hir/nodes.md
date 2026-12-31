# `ink::hir` 模块容器、语句与表达式节点

- **源码路径**：`src/include/ink/hir/`（`hir_module.h`、`hir_stmt.h`、`hir_expr.h`）、`src/lib/hir/`
- **关联规范**：[`place-category`](../../semantic/03-memory-and-ownership.md#place-category)、[`drop-order`](../../semantic/04-calls-and-lifecycle.md#drop-order)、[`init-complete`](../../semantic/04-calls-and-lifecycle.md#init-complete)、[`flow-switch`](../../semantic/05-expressions-and-flow.md#flow-switch)、[`basic-exec-order`](../../semantic/01-basic-concepts.md#basic-exec-order)

---

### arch-hir-containers

**包、模块、函数体与局部槽位（`HirModule`、`HirFuncBody`）** `[DONE]`

每个已完成检查的具体函数（普通函数、具体方法、单态化函数实例、Lambda 调用入口、`#[init]` 钩子、`Wrap` 包装体与原实现及合成生命周期方法）对应一个 `HirFuncBody`。函数体内所有形参、接收者、闭包环境、[逻辑返回槽](types.md#返回槽与物理返回方式)（`SretTarget`）、局部变量、脱糖产生的语句级临时对象以及作用域临时对象统一登记在 `LocalSlots` 表中；[流分析](../sema/flow.md#arch-sema-move-drop)为需要运行期区分初始化状态或条件清理的槽分配 `DropFlagId`。标志编号以 `DropFlagCount` 为上界。

`HirFuncBody` 继承自 `HirFunctionHeader`，具有明确的两阶段生命周期：[`HirBuilder::sealBeforeFlow`](builder.md#arch-hir-builder) 产出可变视图 [`MutableHirFuncBody`](builder.md#arch-hir-builder)（槽位与作用域头托管于 `HirBuilder` 的稳定 `std::deque`，块/`switch`/`for` 语句切片默认直接存于 `HirArena` 并按需延迟物化至 `MutatedStatements`，赋值与返回节点经 `MutableAssignNodes`/`MutableReturnNodes` 免 `const_cast` 回填），供 [`FlowAnalyzer`](../sema/flow.md#arch-sema-move-drop) 回填 `AssignmentMode`、`AssignmentPlan`、`ReturnTransferKind`、`DropFlag`、条件清理动作与循环重入重置；流分析完成后调用 [`HirBuilder::finalizeAfterFlow`](builder.md#arch-hir-builder) 将所有切片冻结为 `HirArena` 中的只读 `const HirFuncBody*`，此后不得再修改。

`HirCleanupAction` 的 `Inactive` 仅省去机器端清理指令。为[编译期求值](../sema/comptime.md#arch-sema-comptime)保留原动作的 `TargetSlot`、[清理条件与排除路径](#临时对象的清理条件)、源码范围和[动作位置](#arch-hir-stmts)。语句和条件临时同样保留逻辑清理登记，解释器按实际执行路径查询槽位账本。

`HirGlobalVar::InitKind` 使用下列 `GlobalInitKind`。当且仅当 `IsLinkImport` 为真时取 `ExternImport`，其 `MaterializedInit` 无效、`DynamicInitBody` 为空。初始化类别由[全局初始化查询](../sema/query.md#arch-sema-global-init)给出。按[退出清理](../../semantic/01-basic-concepts.md#basic-global-init)计算 `NeedsExitDestructor = !IsLinkImport && !HasTrivialDrop`。此标志记录语义责任，优化省略不改写它。

`HirModule::DynamicInitEntries` 按[本模块动态初始化全序](../sema/emission.md#arch-sema-init-order)保存 `HirDynamicInitEntry`。`(TargetDecl, InstanceKey)` 对应 `HirGlobalVar` 的 `(GlobalDef, HostInstanceKey)`，只引用 `DynamicRuntime` 项。`ExpandedOrder` 为本模块内唯一序号。

[实例私有产物](../sema/expand.md#arch-sema-decorators)另用 `HirInstanceStartupPlan`。每个宿主的 `CanonicalModulePath` 是定义模块路径，`HostPathBytes` 是[独立编码的完整宿主声明路径](../../semantic/09-layout-and-ffi.md#ffi-type-key)。`Actions` 按[动作序号](../sema/emission.md#arch-sema-init-order)排列。`TargetDecl` 绑定本包内具体声明，`MangledActionSymbol` 指向无参启动入口。`Priority` 有值时入口为钩子，否则为动态初始化体。

`HirFuncBody::WrapLayerDepth` 记录 [`ffi-shared-definition`](../../semantic/09-layout-and-ffi.md#ffi-shared-definition) 的层号。

#### arch-hir-origin

**函数体内的源码起源**

`HirFuncBody`、`HirLocalSlot`、`HirCleanupAction`、`HirStmt` 和 `HirExpr` 的 `Origin` 引用[会话起源表](../sema/session.md#arch-sema-session)。`Source` 和 `Span` 是该记录的文件与范围，冻结和装载时核对一致。起源包含展开父链，同一偏移或同一文件范围都不足以判定起源相同。流分析新建动作和节点时，槽清理继承原槽起源，`defer` 继承登记语句起源，其余辅助节点继承触发操作的起源。动作变为 `Inactive` 时仍保留原起源。

```cpp
namespace ink::hir
{
    struct HirOriginId
    {
            std::uint32_t Index = 0;

            constexpr bool operator==(const HirOriginId& Other) const noexcept = default;
    };

    using LocalSlotId = core::IndexId<struct LocalSlotIdTag>;
    using DropFlagId = core::IndexId<struct DropFlagIdTag>;
    using CleanupScopeId = core::IndexId<struct CleanupScopeIdTag>;

    enum class LocalSlotKind : std::uint8_t
    {
        Param,
        ReceiverSelf,
        ClosureEnv,
        SretTarget,
        LocalVar,
        StmtTemporary,
        ScopeTemporary,
        AwaitTask,
        OuterComptimeVar, // 合成求值体引用外层词法块持久 comptime var 或 comptime const 槽（通过 OuterComptimeVarKey 绑定到 ComptimeEvaluator::PersistentComptimeVarAllocIds）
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
            core::SourceId Source;
            std::uint64_t OuterComptimeVarKey = 0; // 仅 OuterComptimeVar 有效（与 ComptimeEvaluator::PersistentComptimeVarAllocIds 64 位键严格一致）
            std::uint64_t AllowLintMask = 0;
            CleanupScopeId DeclarationScope;
            core::SourceRange Span;
            HirOriginId Origin;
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
            DropFlagId ConditionFlag;
            std::span<const PartialMovePath> PartialMoveExclusions; // 支持单次解构从同一临时宿主移出多个分量
    };

    enum class CleanupActionKind : std::uint8_t
    {
        DropSlotUnconditional,
        DropSlotIfFlagged,
        DropSlotWithPartialExclusion,
        DeferStmtBlock,
        Inactive,
    };

    struct HirCleanupAction
    {
            CleanupActionKind Kind = CleanupActionKind::DropSlotUnconditional;
            LocalSlotId TargetSlot;
            DropFlagId ConditionFlag;
            std::span<const PartialMovePath> PartialMoveExclusions;
            const class HirBlockStmt* DeferBody = nullptr;
            core::SourceId Source;
            core::SourceRange Span;
            HirOriginId Origin;
    };

    enum class CleanupScopeFlags : std::uint8_t
    {
        None = 0U,
        LoopBody = 1U << 0U,
        DeferBoundary = 1U << 1U,
    };

    struct HirCleanupScopeMeta
    {
            CleanupScopeId Id;
            CleanupScopeId Parent;
            bool IsLoopBodyScope = false;
            bool IsDeferBoundary = false;
    };

    struct HirCleanupScope : HirCleanupScopeMeta
    {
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
        MemberwiseMoveAssign,
        DropInPlace,
        DynamicGlobalInit,
    };

    enum class SuspendCleanupKind : std::uint8_t
    {
        Scope,
        Temporary,
        PendingArg,
        ArgumentStorage,
        InitializedPart,
        Allocation,
    };

    struct HirSuspendCleanup
    {
            SuspendCleanupKind Kind;
            CleanupScopeId Scope;
            std::uint32_t DeferEnd = 0;
            StmtTemporaryCleanup Value;
            PartialMovePath Part;
    };

    struct HirSuspendPoint
    {
            bool IsReachable = false;
            std::span<const LocalSlotId> LiveSlots;
            std::span<const DropFlagId> LiveFlags;
            std::span<const class HirExpr* const> SavedPlaces;
            std::span<const LocalSlotId> PendingArgs;
            std::span<const HirSuspendCleanup> Cleanup;
    };

    enum class CoroutineKind : std::uint8_t
    {
        Async,
        Generator,
        AsyncGenerator,
    };

    struct HirCoroutineInfo
    {
            CoroutineKind Kind = CoroutineKind::Async;
            TypeId BodyResultType;
            TypeId ElementType;

            constexpr bool isAsync() const noexcept;
            constexpr bool isGenerator() const noexcept;
    };

    enum class ReservationKind : std::uint8_t
    {
        Receiver,
        Argument,
        Allocation,
    };

    struct HirReservation
    {
            const HirExpr* Owner = nullptr;
            ReservationKind Kind;
            std::optional<std::uint32_t> EvalIndex;
            LocalSlotId Slot;
    };

    struct HirCoroutinePlan : HirCoroutineInfo
    {
            ResolvedMethodRef HandleCtor;
            std::span<const HirReservation> Reservations;
            std::span<const HirSuspendPoint> SuspendPoints;
    };

    struct HirFunctionHeader
    {
            DefId OwnerDef;
            const MonomorphKey* InstanceKey = nullptr;
            SemFuncSig Signature;
            bool IsComptimeOnly = false;
            bool IsNoReturn = false;
            bool IsDelegatingConstructor = false;
            bool HasClosureEnvParam = false;
            std::uint64_t InheritedAllowLintMask = 0;
            core::SourceId Source;
            core::SourceRange Span;
            HirOriginId Origin{};
            std::uint32_t WrapLayerDepth = 0; // 包装层深见 ffi-shared-definition
            SynthLifecycleTag SynthTag = SynthLifecycleTag::None;
            InlineHintKind InlineHint = InlineHintKind::None; // 承载函数、方法与 LambdaExpr 的 #[inline(...)] 提示
            bool IsCold = false; // 承载函数、方法与 LambdaExpr 的 #[cold] 标记
    };

    struct HirFuncBody : HirFunctionHeader
    {
            const HirCoroutinePlan* CoroutinePlan = nullptr;
            std::span<const HirLocalSlot> LocalSlots;
            std::uint32_t DropFlagCount = 0;
            CleanupScopeId ParamCleanupScope; // RootBlock->Scope 的父作用域，拥有形参的清理计划见 arch-sema-move-drop
            std::span<const HirCleanupScope> CleanupScopes;
            const class HirBlockStmt* RootBlock = nullptr;
            bool IsFinalized = false;
    };

    enum class GlobalInitKind : std::uint8_t
    {
        StaticMaterialized, // 满足 basic-global-init 静态初始化条件，加载时直接就绪
        DynamicRuntime,     // DynamicInitBody 写入已预置零字节的槽
        ExternImport,
    };

    struct HirGlobalVar
    {
            static constexpr std::uint32_t InvalidFieldOrdinal = 0xFFFF'FFFFU;

            DefId GlobalDef;
            const MonomorphKey* HostInstanceKey = nullptr;
            std::uint32_t DirectFieldOrdinal = InvalidFieldOrdinal; // 仅名义类型（class/struct/union/enum）运行期 static 字段有效，供 SymbolMangler 编码稳定名称
            TypeId Type;
            std::uint64_t ExplicitAlign = 0;
            GlobalInitKind InitKind = GlobalInitKind::StaticMaterialized;
            bool IsConst = false;
            bool HasInteriorMutability = false;
            bool IsLinkImport = false;
            bool IsLinkExport = false;
            bool NeedsExitDestructor = false;
            AbiKind LinkAbi = AbiKind::Ink;
            ConstValId MaterializedInit; // InitKind == StaticMaterialized 时有效
            const HirFuncBody* DynamicInitBody = nullptr; // InitKind == DynamicRuntime 时有效（SynthTag == DynamicGlobalInit）
    };

    struct HirDynamicInitEntry
    {
            DefId TargetDecl;
            const MonomorphKey* InstanceKey = nullptr;
            std::uint32_t ExpandedOrder = 0;
    };

    struct HirInitHookEntry
    {
            DefId HookFuncDef;
            std::uint32_t OwnerModuleIndex = 0;
            std::int64_t Priority = 0;
            std::uint32_t ExpandedOrder = 0;
    };

    struct HirInstanceAction
    {
            DefId TargetDecl;
            std::uint32_t ExpandedOrder = 0;
            std::string MangledActionSymbol;
            std::optional<std::int64_t> Priority;
    };

    struct HirInstanceStartupPlan
    {
            std::string CanonicalModulePath;
            std::vector<std::uint8_t> HostPathBytes;
            std::vector<HirInstanceAction> Actions;
    };

    class HirModule final
    {
        public:
            explicit HirModule(std::uint32_t ModuleId, std::string CanonicalPath);

            std::uint32_t moduleId() const noexcept;
            std::string_view canonicalPath() const noexcept;

            void addConcreteFunction(const HirFuncBody* Body);
            void addGlobalVar(const HirGlobalVar& Global);
            void addDynamicInitEntry(const HirDynamicInitEntry& Entry);
            void addInitHook(const HirInitHookEntry& Hook);

            std::span<const HirFuncBody* const> functions() const noexcept;
            std::span<const HirGlobalVar> globals() const noexcept;
            std::span<const HirDynamicInitEntry> dynamicInitEntries() const noexcept;
            std::span<const HirInitHookEntry> initHooks() const noexcept;

        private:
            std::uint32_t ModuleIndex = 0;
            std::string CanonicalModulePath;
            std::vector<const HirFuncBody*> Functions;
            std::vector<HirGlobalVar> Globals;
            std::vector<HirDynamicInitEntry> DynamicInitEntries;
            std::vector<HirInitHookEntry> InitHooks;
    };
} // namespace ink::hir
```

---

### arch-hir-async

**协程体与挂起点** `[DONE]`

[声明检查](../sema/check.md#arch-sema-async)生成的 `HirFuncBody::Signature` 始终供调用方使用。仅[异步函数体](../../semantic/11-coroutines-and-async.md#async-declaration)和[生成器体](../../semantic/11-coroutines-and-async.md#async-generators)具有非空 `CoroutinePlan`，即使 `SuspendPoints` 为空。计划中的 `IsAsync` 和 `IsGenerator` 取本层实现标记，`HandleCtor` 引用[已选构造入口](../sema/session.md#arch-sema-task-items)及具体实例键。`BodyResultType` 决定函数体的逻辑结果槽和 `HirReturnStmt` 检查。生成器取 `void`，另以 `ElementType` 表示产出目标类型，其他协程的 `ElementType` 无效。调用均沿用 `HirCallExpr`。

[有捕获的异步闭包](../../semantic/11-coroutines-and-async.md#async-closure-env)入口的 `LocalSlotKind::ClosureEnv` 是具体闭包类型的只读拥有槽，`IsReferenceBinding = false`，登记在 `ParamCleanupScope` 的接收者位置。同步闭包的环境仍为借用。直接调用将已选的环境拷贝或移动表达式放在 `IndirectCalleeOrReceiver`，不占用 `OrderedEvalArgs` 的序号。默认值中的捕获投影引用该次接收者槽。

[`HirAwaitExpr`](#arch-hir-exprs) 的 `Operand` 是[等待操作](../../semantic/11-coroutines-and-async.md#async-await)选定的拥有表达式，`TaskSlot` 是承接它的 `LocalSlotKind::AwaitTask` 独占槽。`Origin` 保留显式等待或 [`for await`](../../semantic/11-coroutines-and-async.md#async-for-await) 的等待关键字起源。结果的 `TypeId` 和 `PlaceCategory` 按[检查结果](../sema/check.md#arch-sema-async)填写。引用结果去除引用外壳，保留可写或只读地点类别。输出存储类型从等待槽的任务实参取得，见[结果通道](../codegen/abi.md#arch-codegen-task-abi)。`TaskSlot` 配置独立的 `DropFlagId`，清理由[协程发射器](../codegen/emit.md#arch-codegen-async)单独处理，不能再挂入一般临时清理表。

[`HirGeneratorNextExpr`](#arch-hir-exprs) 仅作为[异步取项适配器](../sema/check.md#arch-sema-generators)的 `HirReturnStmt` 操作数。`SelfSlot` 指向借用接收者形参，`TaskCtor` 构造返回任务，`EmptyCtor` 和 `ValueCtor` 分别构造无值与有值结果。此节点无挂起编号，所在函数没有 `CoroutinePlan`。其[发射](../codegen/emit.md#生成器与执行器的连接)独立于生成器体。

[`HirYieldStmt`](#arch-hir-stmts) 的 `Value` 是按[产出规则](../../semantic/11-coroutines-and-async.md#async-yield)完成按值绑定的表达式，不使用 `HirReturnStmt::TransferKind`。`StmtTemporaries` 只登记本次产出语句的临时清理。该表达式内部的等待点分别保留自己的清理进度。

**跨挂起点的预留槽**。构建器向 `HirCoroutinePlan::Reservations` 登记每笔可能跨挂起点的存储。`Owner` 引用本体中的调用或构造节点（含两种 `new`），不增加求值边。用 `(Owner, Kind, EvalIndex)` 查找唯一的 `Slot`。循环每轮重新开始该笔预留。各分支按实际经过的求值边推进，不因参数重排改变槽号。

- `Receiver` 对应按值接收者（含直接调用的拥有环境），`Argument` 对应拥有实参，只有后者使用 `OrderedEvalArgs` 的零基 `EvalIndex`。开始准备该项时预留目标，整值初始化成功时标为完成，实际进入被调入口时交接。直接构造到字段的操作沿用宿主及子路径，不重复登记实参。借用地点见下文 `SavedPlaces`。
- `Allocation` 仅对应 `HirHeapNewExpr`，`Slot` 保存取得的原始分配地址，构造成功交付指针时结束。就地构造沿用外部地点。

[挂起分析](../sema/flow.md#arch-sema-suspend)沿这些边生成下列挂起点记录。冻结时逐路径核对槽的类型、来源和活动区间。可继续执行的路径不得重复交接，取消路径按当前进度清理尚未交接的部分。用嵌套的同型构造、按名重排和首项完成后等待的普通 `new` 验证各自归还的地址。

`HirAwaitExpr` 和 `HirYieldStmt` 共用当前函数内的 `SuspendPoints`。每个静态挂起点的 `SuspendId` 是唯一的零基下标。循环重用编号，模板展开产生的不同节点分别编号。[挂起分析](../sema/flow.md#arch-sema-suspend)在槽与标志编号确定后填充 `HirSuspendPoint`。静态不可达的节点保留编号，`IsReachable` 为假，其余切片为空。等待点保存等待槽已接管任务且结果未写入时的状态。产出点保存本次交付和语句临时清理完成后的状态，不含已交出的元素。

- `LiveSlots` 和 `LiveFlags` 以编号引用[槽表](#arch-hir-containers)与条件标志，覆盖恢复路径、清理路径和两者依赖的存储，包括等待槽、已保存的子表达式结果、借用根、条件标志及部分移出的动态下标。`SavedPlaces` 引用已完成定位的表达式，只标识待保留的地址与附随信息，不产生新的求值边。这三组引用分别去重。

[双槽间接调用](../../semantic/04-calls-and-lifecycle.md#closure-fn-value)的 `IndirectCalleeOrReceiver` 表示函数值地点或承接右值的拥有槽。实参含挂起点时按 `SavedPlaces` 保留已定位的地点及所需宿主，恢复后不重新定位，也不从帧中取实参绑定前的入口或捕获指针。显式移动取得的双槽临时在交接前按拥有临时保活，见[调用节点](#arch-hir-exprs)。单槽函数指针保存的是已求得的指针值。[内置字符串拼接与比较](../../semantic/05-expressions-and-flow.md#op-builtin-eq-string)的左操作数跨右侧挂起时同样保留地点或临时宿主。
- `PendingArgs` 按开始准备各槽的顺序列出尚未交给被调方的实参拥有槽，包括仍在构造的目标。
- `Cleanup` 按[取消时的执行顺序](../../semantic/11-coroutines-and-async.md#async-cleanup)记录外层待执行动作。`Scope` 项用 `Scope` 与 `DeferEnd` 选择[词法清理前缀](#arch-hir-stmts)，值清理项用 `Value` 沿用[清理条件与排除路径](#临时对象的清理条件)。`Temporary` 包括语句与条件临时。`InitializedPart` 以 `Part` 记录已完成的子对象路径。清理项和普通退出路径共享同一绑定与标志，不重复占有资源。
- `ArgumentStorage` 在实参槽预留时登记，`PendingArg` 在整值完成时登记，二者用 `Value.Slot` 对应同一实参，进入调用时同时交接。是否需要释放实参存储由[目标 ABI](../codegen/abi.md#arch-codegen-task-abi)决定。`Allocation` 清理项对应同名预留记录。两类存储动作仅用 `Value.Slot` 定位，不按整值的初始化标志或排除路径过滤。

[构建器](builder.md#arch-hir-builder)冻结前核对节点与编号一一对应，拒绝越界、引用其他函数的槽、缺失清理依赖与重复登记。帧偏移、基本块和调度表均不进入 HIR。

### arch-hir-stmts

**结构化语句与词法清理链（`HirStmt`）** `[DONE]`

`HirCleanupScope::Actions` 按注册顺序保存，`ActionIndex` 是该序列中稳定的零基下标，替换动作不改变编号。仅退出时按 [`drop-order`](../../semantic/04-calls-and-lifecycle.md#drop-order) 逆序执行已生效的动作。[元数据](../inkmeta/schema.md#arch-inkmeta-bodies)往返必须保留编号。`StmtTemporaries` 及 `CondTemporaries` 与词法动作分开登记，同一清理不重复挂载。拥有形参的绑定与局部槽标志变化见[流分析](../sema/flow.md#arch-sema-move-drop)。

**词法清理前缀**。同一作用域内的 `DeferReg` 按 `ActionIndex` 递增出现，分支和循环体各有自己的作用域。每次进入作用域时前缀终点为 0。遇到 `DeferReg` 时，终点推进至 `size_t(ActionIndex) + 1`。退出时逆序遍历混合动作表，只跳过下标不在此前缀内的 `DeferStmtBlock`。其他动作仍按各自槽状态和条件处理，不能据此前缀截掉析构。不同前缀的退出边在合流前分别完成清理。该位置由结构化语句推导，无需为每条 `defer` 分配运行时标志或序列化前缀。

#### 临时对象的清理条件

`StmtTemporaryCleanup` 和 `HirCleanupAction` 均用 `ConditionFlag` 表示本次是否有活值，用 `PartialMoveExclusions` 记录[部分移出](../../semantic/03-memory-and-ownership.md#mem-raii-move)的路径。两者互相独立。将临时提升为 `ScopeTemporary` 时，两项随同一登记移到目标作用域，保留原构造分支的置位操作，不再于语句尾清理。

[借用转换](../../semantic/05-expressions-and-flow.md#iter-for-in)需要当轮拥有的 `Item` 时，把承接值的独立槽登记在循环体该轮作用域，先于迭代绑定登记，退出该轮后再复用。`for await` 的等待槽不代替该槽。对[编译期平铺循环](../../semantic/08-comptime-and-metaprog.md#ct-for)需要延寿的右值宿主，登记到展开项所在的外层块，同一源临时只登记一次，各次展开新增的临时分别登记。两种情况下均从原清理表移除对应项，检查 `continue`、提前返回和跨等待取消时没有提前或重复释放。

对短路右侧和条件分支内的临时，每次开始求值所属语句或条件前将该次的 `ConditionFlag` 清零。`TypeChecker` 在实际构造分支的 `HirStmtExpr` 中，紧随初始化完成点插入 `HirSetDropFlagStmt(ConditionFlag, true)`。`HirMoveSlotExpr::PartialMovePath` 为空时移出整槽，清零对应标志。非空时仅将该路径加入宿主的清理排除项，保留宿主的绑定状态和标志。赋值的独立源槽按[赋值计划](../sema/flow.md#2-赋值模式判定与-dropflag-按需分配)维护。

对[双槽显式移动调用](#arch-hir-exprs)，为承接被调值的独立临时登记 `ConditionFlag`，即使源码调用无条件执行也需要该标志。临时初始化完成时置真，按[分派结果](../codegen/emit.md#异步闭包分派桩)决定是否在调用入口清零。原绑定的移出标志与这个临时的标志分开维护。

[解释器](../sema/comptime.md#arch-sema-comptime)和[后端](../codegen/emit.md#核心降低规则)在每个实际退出点按以下顺序处理一项临时清理。

1. 有效标志为假时跳过整项，连排除路径的动态下标也不读取。为真时先清零。无标志的项直接进入下一步。
2. 按 [`drop-raii-aggregate`](../../semantic/04-calls-and-lifecycle.md#drop-raii-aggregate) 逆序清理剩余子对象，递归跳过排除路径指向的子树。动态下标使用移出时保存的值。无排除项时执行完整清理。作用域动作种类由[流分析](../sema/flow.md#arch-sema-move-drop)选定，`Inactive` 沿用[逻辑清理登记](#arch-hir-containers)。

例如 `switch (c && probe(makePair()[0])) { default: {} }` 中，假定 `makePair()` 返回 `tuple[func() -> void, Guard]`，`probe` 按值取得函数值并返回 `bool`。检查[判别临时](../../semantic/05-expressions-and-flow.md#flow-switch)在正常退出、`break` 和提前 `return` 时的清理。仅当 `c` 为真时构造元组，退出时只析构剩余的 `Guard` 一次。

#### 语句节点

`HirStmt` 保存结构化语句。仅供运行期使用的节点见[协程计划](#arch-hir-async)。

| `HirStmtKind` | 语义与关键字段 |
| --- | --- |
| `Block` | 关联 `CleanupScopeId`、可选可跳出目标 `BreakTargetId` 与 `std::span<const HirStmt* const>`。块体 `comptime for` 采用双层可跳出块编码：外层总包装块携带 `OuterBreakTargetId`（响应 `break` 跳出整组展开块），每次迭代的子块各自携带独立的 `IterContinueTargetId`（响应 `continue` 仅跳出当次迭代并落入下一展开块）。正常到达块尾时退出当前清理作用域 |
| `SlotInit` | 将 `InitValue` 就地写入 `Slot`，执行该槽初始化标志更新与 `StmtTemporaries` 清理 |
| `Assign` | `Target` 和 `Value` 是单次求值的输入。[类型检查](../sema/check.md#arch-sema-hir-hooks)保留来源和定位信息，[流分析](../sema/flow.md#arch-sema-move-drop)补全 `AssignmentPlan`。封口时 `Mode` 仍为 `Undetermined` 或缺少可达分支的操作时触发 [`INK-S9905`](../sema/diagnostics.md#ice-诊断码表) |
| `Expr` | 求值独立表达式，在语句末尾按 [`escape-lifetime`](../../semantic/03-memory-and-ownership.md#escape-lifetime) 逆序清理本语句挂载的 `StmtTemporaries`，适用[临时对象的清理条件](#临时对象的清理条件) |
| `SetDropFlag` | 显式写入 `(Flag, Value)`。用于循环重入和短路等额外标记，普通槽状态转换直接由[对应操作](../sema/flow.md#arch-sema-move-drop)完成 |
| `If` | 条件表达式 `Cond`、`CondTemporaries`、`ThenBlock` 与可选 `ElseBlock`。[分支头的构建](builder.md#分支头的构建)复用 `Block` |
| `Switch` | 外围 `InitScope`、可选多条 `InitStmts`、判别值作用域 `ScrutineeScope`（`InitScope` 的子作用域，以 `ScopeTemporary` 托管 `Scrutinee` 产生的全部临时对象，确保分支内提前 `return`/`break`/`continue` 沿作用域链自动析构而不泄漏）、判别值 `Scrutinee`、`IsStringSwitch`、`CasesCoverFullDomain`（供发散分析判断无 `default` 的全覆盖 `switch`）、由 `HirSwitchPattern`（单值 / 闭区间；半开区间由 [`SwitchChecker`](../sema/check.md#arch-sema-typecheck) 归一化）组成的 `HirSwitchArm[]` 与可选 `DefaultBlock` |
| `While` / `DoWhile` | 循环外围 `OuterScope`、循环条件 `Cond`、`CondTemporaries`、`CondIsLiteralTrue` 标记与循环体 `BodyBlock`（自建 `IsLoopBodyScope = true` 的内层清理作用域） |
| `ForClassic` | 外围 `InitScope`、可选多条 `InitStmts`（支持多绑定 `VarDecl` 与 `SimpleStmtList`）、可选 `Cond`、`CondTemporaries`、`CondIsLiteralTrue`、循环体 `BodyBlock`（含当轮清理作用域）与独立 `StepBlock`。`BodyBlock` 内的 `continue` 先沿作用域链清理至对应 `BodyBlock` 再进入 `StepBlock` |
| `Yield` | 见[产出与挂起记录](#arch-hir-async) |
| `Return` | 记录当前点 `FromScope`、可选返回值表达式 `Value`、`TransferKind`（`DirectOrCopy` 或 `ImplicitMove`，由 [`FlowAnalyzer`](../sema/flow.md#arch-sema-move-drop) 回填）、按需记录的 `CopyCtorMethod` 与 `StmtTemporaries`。按 [`drop-order`](../../semantic/04-calls-and-lifecycle.md#drop-order) 顺序完成求值、拷贝/移入返回槽、语句临时清理、词法作用域与 `ParamCleanupScope` 逆序清理及返回 |
| `Break` / `Continue` | 记录当前点 `FromScope` 与目标循环、`switch` 或可跳出块的 `TargetScope` 与 `TargetLoopOrSwitchId`。执行器与代码生成器均沿父链从 `FromScope` 逆序执行清理直至 `TargetScope`（不含 `TargetScope` 自身） |
| `DeferReg` | 携带 `(CleanupScopeId, ActionIndex)`，对应当前作用域的 `DeferStmtBlock`，用于推进上述词法清理前缀 |
| `RollbackClassVptr` | 按[合成析构入口](../sema/check.md#arch-sema-hir-hooks)的位置要求，将 `SelfSlot` 指向对象的首槽 `vptr` 覆写为 `TargetBaseClass` 静态虚表地址 |
| `Unreachable` | 置于发散调用或静态不可达路径末尾，对应 `ComptimeEvaluator` 内部断言与 LLVM `unreachable` |

#### arch-hir-assignment-plan

**赋值计划的字段约束**

- `OriginalSourceType` 与 `OriginalSourceCategory` 保留赋值要求的最外层隐式转换之前的类型与地点。`Value` 包含共用转换，按值上转的切片操作只在 `Plan.Init` 中编码。`BorrowsOwnedSubobject` 仅标识[合成移动赋值](../sema/types.md#arch-sema-nominal-hierarchy)中由外层拥有槽借出的源投影。
- `FirstOrRebuildInit` 只填 `Init`，`Update` 只填更新树，`ConditionalInitOrUpdate` 同时填两项和有效的 `TargetDropFlag`。其余需维护活跃状态的写入也携带相应标志。未选中的操作保留 `None`。
- `Unreachable` 表示[流分析](../sema/flow.md#arch-sema-move-drop)已确认没有正常路径到达**写入点**。`Init` 和 `Update.Kind` 均为 `None`，不绑定操作入口或写入标志。保留通过类型检查的操作数和写入前可达的求值、临时槽及其清理。解释、发射和可达性收集只处理实际可达的前缀。冻结及[读回](../inkmeta/schema.md#arch-inkmeta-validate)时按同一控制流判定核对该模式，不能用它替代未完成的分析。
- 直接拷贝名义类型时记录 `CopyCtorMethod`。数组或元组拷贝所需的子项入口按类型递归取自已解析的 [`NominalTypeInfo`](types.md#arch-hir-types)，不重新选择方法。`AssignmentUpdate.Method` 仅用于 `CopyAssign` 和 `MoveAssign`，保存实际的声明和实例键，含合成入口。`Elementwise` 的 `Elements` 对数组保存一份元素计划，对元组按分量顺序保存子计划。内置操作由操作种类和目标类型确定。
- `OwnedSourceSlot` 引用已登记的独立右值槽。借用外部地点、借用外层拥有槽或全部路径均能直接在目标构造时无须另建此槽。选址见[赋值结果槽](#arch-hir-assign-result)。
- [解构赋值](../../semantic/03-memory-and-ownership.md#place-category)的目标定位用[独立的前置序列](../sema/check.md#arch-sema-hir-hooks)表示，写回引用保存的地点或下标调用实参。值叶用有序初始化语句取得拥有快照，写回的 `Value` 引用已取得的槽。按原类别选 `Update`，不能根据暂存槽的地点重选。可直接落到最终槽的首次初始化只登记一次初始化和清理，不另生成同槽回写。其余快照在独立槽登记，按已选转交路径更新活性。借用叶和忽略叶不生成值快照。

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
        Yield,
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
        Update,
        ConditionalInitOrUpdate,
        Unreachable,
    };

    enum class AssignmentInitKind : std::uint8_t
    {
        None,
        Direct,
        Copy,
        ClassValueSliceCopy,
    };

    enum class AssignmentUpdateKind : std::uint8_t
    {
        None,
        CopyAssign,
        MoveAssign,
        Elementwise,
        BuiltinCopy,
        BuiltinMove,
        TrivialBitwiseStore,
        UnalignedPackedScalarOp,
    };

    struct AssignmentUpdate
    {
            AssignmentUpdateKind Kind = AssignmentUpdateKind::None;
            ResolvedMethodRef Method;
            std::span<const AssignmentUpdate> Elements;
    };

    struct AssignmentPlan
    {
            AssignmentInitKind Init = AssignmentInitKind::None;
            ResolvedMethodRef CopyCtorMethod;
            AssignmentUpdate Update;
            LocalSlotId OwnedSourceSlot;
            DropFlagId TargetDropFlag;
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

            constexpr HirOriginId origin() const noexcept
            {
                return Origin;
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

            constexpr HirStmt(HirStmtKind Kind, core::SourceId Source, core::SourceRange Span, HirOriginId Origin) noexcept
                : Kind(Kind),
                  Source(Source),
                  Span(Span),
                  Origin(Origin)
            {
            }

        private:
            HirStmtKind Kind;
            core::SourceId Source;
            core::SourceRange Span;
            HirOriginId Origin;
    };

    // 具体语句节点子类均以私有 friend class HirArena; using HirStmt::HirStmt; 仅允许经 HirArena::create 构造。
    class HirBlockStmt final : public HirStmt
    {
        public:
            CleanupScopeId Scope;
            std::uint32_t BreakTargetId = 0; // 非零时允许运行期 break/continue 跳出（展开后的块体 comptime for）
            std::span<const HirStmt* const> Statements;

        private:
            friend class HirArena;
            using HirStmt::HirStmt;
    };

    class HirSlotInitStmt final : public HirStmt
    {
        public:
            LocalSlotId Slot;
            const class HirExpr* InitValue = nullptr;
            std::span<const StmtTemporaryCleanup> StmtTemporaries;
            bool RetainDirectBorrow = false;

        private:
            friend class HirArena;
            using HirStmt::HirStmt;
    };

    class HirAssignStmt final : public HirStmt
    {
        public:
            AssignmentMode Mode = AssignmentMode::Undetermined;
            const class HirExpr* Target = nullptr;
            const class HirExpr* Value = nullptr;
            TypeId OriginalSourceType;
            bool BorrowsOwnedSubobject = false;
            AssignmentPlan Plan;
            std::optional<HirBinaryOpKind> CompoundOp; // 非空表示复合赋值脱糖结果；FlowAnalyzer 据此禁止右侧移动直接左值目标
            bool isCompoundAssign() const noexcept { return CompoundOp.has_value(); }
            PlaceCategory OriginalSourceCategory = PlaceCategory::Rvalue; // 解构赋值保留源分量原始地点分类
            std::span<const StmtTemporaryCleanup> StmtTemporaries;

        private:
            friend class HirArena;
            using HirStmt::HirStmt;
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

    class HirYieldStmt final : public HirStmt
    {
        public:
            using HirStmt::HirStmt;
            const class HirExpr* Value = nullptr;
            std::uint32_t SuspendId = 0;
            std::span<const StmtTemporaryCleanup> StmtTemporaries;
    };

    class HirReturnStmt final : public HirStmt
    {
        public:
            using HirStmt::HirStmt;
            CleanupScopeId FromScope;
            const class HirExpr* Value = nullptr;
            ReturnTransferKind TransferKind = ReturnTransferKind::DirectOrCopy;
            ResolvedMethodRef CopyCtorMethod;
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

#### arch-hir-assign-result

**赋值结果槽**

没有可达写入的情况见[赋值计划](#arch-hir-assignment-plan)。下述选址用于有初始化分支的计划。

`Plan.Init == Direct` 且 `Value` 可转发同型构造结果时，`HirAssignStmt` 向右侧传递[逻辑目的地](#arch-hir-exprs)。按 [`mem-raii-assign`](../../semantic/03-memory-and-ownership.md#mem-raii-assign) 选址。动态选址时，直接接收该结果槽的构造或调用节点不另填固定的 `DestinationSlot`、`SretDestSlot` 或对应的地点表达式。沿同型结果分支转发目的地，逐字段构造使用其字段投影。独立求值的实参沿用自己的目的地。命中的结果分支读取 `TargetDropFlag`，为假时使用已定位的 `Target`，为真时使用 `OwnedSourceSlot`。即使最终模式恒为 `FirstOrRebuildInit`，也要保留构造开始时可能用到的独立槽。

右侧完成后，`ConditionalInitOrUpdate` 以此时的 `TargetDropFlag` 选择操作。每条正常路径保留实际选中的目的地，供 `Init` 区分已在目标构造和仍需从源槽初始化的结果。仅当两次判定间标志不变时才可复用选址时的判定。

**回归检查**。取可移动的 `T`，让 `make()` 直接返回 `T()`，用 `__init__` 观察构造地址，用自定义 `__move_assign__` 和 `__deinit__` 记录调用次数。对 `var x: T; if (c) { x = make(); } x = make();` 在编译期解释器中跟踪逻辑分配，在运行期比对地址。两条路径的最后一次 `make()` 都只执行一次。

| `c` | 最后一次构造的位置 | 赋值方法次数 | 末句清理 | 退出作用域 |
| --- | --- | --- | --- | --- |
| `false` | `x` | 0 | 无 | 析构 `x` 一次 |
| `true` | 独立槽 | 1 | 析构独立右值一次 | 析构 `x` 一次 |

另对已初始化的 `x` 测试 `x = if (c) transform(move(x)) else make();` 和 [`Pair` 逐字段构造](../../semantic/03-memory-and-ownership.md#mem-raii-assign)，覆盖分支内移出和选址后移出。

---

### arch-hir-exprs

**定型表达式、地点分类与两阶段构造计划（`HirExpr`）** `[DONE]`

每个 `HirExpr` 节点头部统一携带以下信息：规范类型 `Type`（`TypeId`）、[地点分类](../../semantic/03-memory-and-ownership.md#place-category) `Category`（`MutablePlace` / `ConstPlace` / `Rvalue`）、[打包结构体未对齐传播标记](../../semantic/09-layout-and-ffi.md#layout-packed) `IsUnalignedPacked`、来源文件 `Source`（支持跨模块 `quote`/`@decorator` 展开后的精确诊断与 [`readFile`](../../semantic/08-comptime-and-metaprog.md#ct-limits-io) 基准路径解析）、`Span` 和[起源引用](#arch-hir-origin)。

`HirComptimeTypeQueryExpr` 用 `QueryingModuleIndex` 保存查询发生处，用 `TemplateDefModuleIndex` 保存适用时的模板定义模块。`TypeExpr` 在实际求值时给出规范受查类型。协议能力操作的键映射见[查询缓存](../sema/query.md#查询种类与键定义)，模块编号的持久化见[定型函数体](../inkmeta/schema.md#arch-inkmeta-bodies)。

`HirConditionalExpr` 以节点头部的 `Category` 区分两种合流结果。地点形式的正常入边传递选中的存储位置（含接口视图所需的表信息），不创建拥有结果的临时槽。值形式允许各分支共用同一最终目的槽。发散边不提供合流输入。[`buildConditional`](builder.md#arch-hir-builder) 保存[类型检查](../sema/check.md#arch-sema-typecheck)传入的结果类别和对齐标记。

按 [`mem-raii-move`](../../semantic/03-memory-and-ownership.md#mem-raii-move) 选定移出方式后，绑定移出和临时宿主的部分移出用 `HirMoveSlotExpr` 表示，携带槽号与[移出路径](#临时对象的清理条件)。手动移出用 `HirMovePlaceExpr` 表示，`PlaceExpr` 保存定型后的可写地点，结果为同型 `Rvalue`。即使能把地址追溯到局部槽，也保留该节点种类，不生成清理排除路径。用 `move(x)` 和 `move(*(&x))` 对照检查构建与[定型体回读](../inkmeta/schema.md#arch-inkmeta-bodies)后的节点。

`HirCastExpr` 的 `ClosureToFuncPtr` 以 `Operand` 的具体闭包类型和转换结果类型保留[单槽入口](../sema/types.md#闭包的单槽入口)所需的两个输入。无捕获闭包到 Ink `func_ptr` 与非 Ink ABI 裸函数指针均用此节点。

`HirCallDesc::IsExplicitCalleeMove` 原样传给 `HirCallExpr`。仅在 `IndirectTwoSlotFunc` 分派中标记[显式移动调用](../../semantic/11-coroutines-and-async.md#async-closure-env)，此时 `IndirectCalleeOrReceiver` 必须提供独立的拥有值。该位决定是否查询[接管入口](../../semantic/09-layout-and-ffi.md#layout-pointer-abi)，不产生第二次移出。其他分派置假，直接调用的交接由[接收者表达式](#arch-hir-async)给出。

## 两阶段构造计划（`ConstructPlan`）

`ConstructPlan` 分别记录目标槽角色 `TargetKind` 与初始化操作 `InitKind`。内部 `self.__construct__(...)` 使用 `DelegatedSelf`，与外部调用选择了委托构造器的 `CompleteObject` 分开表示。`InstallTargetVptr` 与 `InitHooksToRun` 由[构造完成点计划](../sema/flow.md#arch-sema-construction)分别确定。解释器与代码生成器只消费这两个字段，不从目标槽角色或被调方的 `IsDelegatingConstructor` 反推收尾动作。

用户基类拷贝直接接入外层目的地时，调用的 `SretTargetKind` 记录外层的子对象角色，方法内仍按自身完整结果执行构造计划。[结果交接](../../semantic/04-calls-and-lifecycle.md#init-complete)以该次正常返回为界，外层的最派生就绪点由外层计划提供。即便复用同一地址，也不能合并这两个完成点或重复执行基类钩子。

#### arch-hir-element-init

**动态数组的元素初始化** `[DONE]`

[`allocArray`](../../std/memory.md#动态堆数组) 的单参重载实例化时，`TypeChecker` 把公开零参就地构造的已选操作降为 `HirCallDesc::ElementInit`。`buildCall` 将其作为 `HirCallExpr` 的独立子表达式保留。仅 `DefaultInitElement` 要求此字段非空，结果类型必须等于 `IntrinsicTargetType`。它不占用 `OrderedEvalArgs`，不参与参数重排。双参重载的 `CopyInitElement` 沿用已定型的元素拷贝入口。

- 子树使用定型常量、[构造计划](#两阶段构造计划constructplan)及 `HirStmtExpr` 表示所选操作、默认实参、字段默认式、嵌套分量、初始化钩子和本次清理。普通结构体的[合成构造](../sema/types.md#arch-sema-nominal-hierarchy)也在此展开。子树与宿主循环一起通过流分析，按普通子节点冻结和序列化。不能要求仅由类型重新查找构造器。
- 执行原语时先求出当前元素槽，作为唯一逻辑目的地传入子树。各次执行重新建立临时和清理状态，成功后才把元素记为已构造。`len == 0` 时仍检查子树，循环不执行。以字段默认式 `tick()` 回归，长度为 2 时在两个最终地址分别调用，不能复用第一个结果。
- 若子项为定长数组，`HirConstructExpr` 取 `ArrayElementsOrRepeat` 并置 `IsElementDefault`，与 [`IsRepeat`](#重复序列的来源与目标槽) 互斥。`OrderedEvalArgs` 仅保存一个元素初始化子树，`ParamToEvalOrderMap` 为空。以目标类型给出的长度按序对各分量递归执行，长度为零时不求值该子树。该表示不按数组长度复制 HIR 节点。

## 重复序列的来源与目标槽

按 [`op-collection-literal`](../../semantic/05-expressions-and-flow.md#op-collection-literal) 降级内置数组的重复序列时，使用 `ConstructInitKind::ArrayElementsOrRepeat` 并将 `HirConstructExpr::IsRepeat` 置位，`N` 从目标数组类型读取。`OrderedEvalArgs` 只存一个已定型的来源表达式（含所需转换），`ParamToEvalOrderMap` 为空。解释器和 AOT 按以下方式消费这一节点。

- `N == 0` 仍执行该操作数。独立结果临时的清理放在求值后立即执行，并从语句尾清理中排除。原地点及其他临时沿用各自的清理登记。
- `N == 1` 把元素 0 作为唯一初始化目标传入来源表达式。地点走拷贝构造，右值沿用普通直接初始化路径，把逻辑目的槽交给嵌套构造或调用。
- `N >= 2` 只保存一次地点地址或一个拥有结果的临时槽。循环按递增下标，以保存的同一来源对每个目的槽执行元素类型的拷贝构造计划，包含首尾两项。元素 0 从不作为后续来源。

列表协议沿用[集合字面量的协议降级](../sema/check.md#arch-sema-desugar)，仅在逐项插入位置展开重复序列。先求值一次来源。单次调用复用普通列表元素的实参降低，按值时直接传入形参目的槽。多次调用生成循环，按值时逐次初始化形参，按只读引用时各次 `__list_push__` 绑定同一地点或临时。零次时只做来源求值与相应清理。协议调用无需设置 `IsRepeat`。

两种路径在 `N > 0` 时均将仍存活的来源临时登记到[寿命规则](../../semantic/03-memory-and-ownership.md#escape-lifetime)选定的外围语句或延寿作用域，合成循环和协议块仅借用该槽。其[清理顺序](../../semantic/04-calls-and-lifecycle.md#drop-order)不因插入这些块而改变。


列表与映射的展开来源按[逐项规则](../../semantic/05-expressions-and-flow.md#op-collection-literal)区分拥有元素与借用元素。映射的键和值分别处理。仅按选定的移动路径消费对应槽，引用传递保留来源，普通拷贝不移出。后端不根据容器是否为临时值推断全部展开元素可移出。
映射构造保留各次实际插入的顺序和完整实参序列，不能因两个常量键相同就删除一次调用或消去其副作用。[重复键处理](../../semantic/05-expressions-and-flow.md#op-collection-literal)留给所选入口。

## 内建操作的实参

`HirCallExpr` 的 `CompilerIntrinsic` 分支保留按普通调用规则降低的拥有实参、借用实参及其与形参的映射。即使直接内联元数据扫描，也要让发射器能据此生成[内建调用的形参清理](../codegen/emit.md#内建调用的形参清理)。

**完整缓冲区元素搬出**。通过[来源与作用域检查](../../semantic/03-memory-and-ownership.md#mem-buffer-take)后，用 `Dispatch = CompilerIntrinsic` 和 `Intrinsic = TakeBufferElement`。`DirectCallee` 与 `CalleeInstance` 标识经绑定的私有入口及其实例，`IntrinsicTargetType` 与结果类型均为实例的 `T`。`IntrinsicSubOp` 为零，`ElementInit`、接收者和变参序列为空。`OrderedEvalArgs` 按源顺序各求值一次，按 `ParamToEvalOrderMap` 分别取得完整 `mut_slice[T]` 和 `usize` 下标。结果交给普通逻辑目的地。切片仍指向原分配，不把搬空的元素记作切片变量本身移出。

定型调用只在来源证明成立后生成。重放模板须重新证明，读取定型体按[结构校验](../inkmeta/schema.md#arch-inkmeta-validate)复核入口、调用者归属、实例与操作数。[解释器](../sema/comptime.md#arch-sema-comptime)核验实际分配、下标和槽活性。[原生发射](../codegen/emit.md#核心降低规则)沿用库保证的动态前提，不能把 `HirMovePlaceExpr` 改写为该调用。

## 原子操作子码

`HirCallDesc::IntrinsicSubOp` 与 `HirCallExpr::IntrinsicSubOp` 在 `Intrinsic == AtomicOp` 时只接受下方 `HirAtomicOpKind` 的值。[`Atomic[T]`](../../std/memory.md#原子值) 的 `exchange` 对应 `Swap`，`compareExchange` 与 `compareExchangeObserved` 共用 `CompareExchange`，[`atomicThreadFence`](../../std/memory.md#内存序与线程栅栏) 对应 `Fence`。内部子码不增加公开方法。

[并发模块](../sema/session.md#arch-sema-core-items)在调用私有原语前按[接口约定](../../std/memory.md#原子值)将比较交换的单序调用归一为双序形式。私有 `CompareExchange` 原语统一产生 `tuple[bool, T]`。`compareExchange` 在库内投影第 0 项，`compareExchangeObserved` 转交整个结果。`CompareExchange` 的最后两个形参依次是成功序和失败序，`Fence` 只有一个内存序形参，其余原子子码以一个内存序形参结尾。序值用 [`MemoryOrder`](../../std/memory.md#内存序与线程栅栏) 类型的普通实参表达，沿用[调用实参映射](#arch-hir-exprs)，不把枚举值编码进子码。`MutexOp` 使用 `HirMutexOpKind`，不带序参数。

> [!NOTE]
> - 解构赋值与隐式基类切片的构建步骤见 [Sema 降级挂钩](../sema/check.md#arch-sema-hir-hooks)。
> - `HirStmtExpr` 的求值与清理契约固定为：先按序执行 `Block` 中全部语句，再求值 `ResultExpr`（写入目标槽或保留求得的值），最后按[作用域清理约定](#arch-hir-stmts)退出 `Block`，确保 `ResultExpr` 可安全读取 `Block` 内声明的局部槽。
> - `HirConstructExpr`、`HirCallExpr` 与 `HirMakeClosureExpr` 的逻辑目的地可以是局部槽（`DestinationSlot` / `SretDestSlot`），也可以是字段、数组元素、元组分量、联合体活跃字段或闭包捕获等地点（`DestinationPlaceExpr` / `SretDestPlaceExpr`）。保留地点的未对齐标记，物理返回槽按[返回分类](types.md#返回槽与物理返回方式)和[目的地址对齐](../codegen/emit.md#结果槽地址与对齐)落实。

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
        Await,
        GeneratorNext,
        Construct,
        HeapNew,
        PlacementNew,
        HeapDelete,
        MovePlace,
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
        IsMoveAssignable,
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
        TakeBufferElement,
        SliceLength,
        StringFromUtf8,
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
        NegativeShift = 12,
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
        ClosureToFuncPtr, // 无捕获闭包转单槽函数指针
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
        DirectValueInit, // 含同型右值透传、new i32(42)、new[p] type(i32) 与元组就地构造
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

            constexpr HirOriginId origin() const noexcept
            {
                return Origin;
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

            constexpr HirExpr(HirExprKind Kind, TypeId ExprType, PlaceCategory Category, bool IsUnalignedPacked, core::SourceId Source, core::SourceRange Span, HirOriginId Origin) noexcept
                : Kind(Kind),
                  Category(Category),
                  IsUnalignedPacked(IsUnalignedPacked),
                  ExprType(ExprType),
                  Source(Source),
                  Span(Span),
                  Origin(Origin)
            {
            }

        private:
            HirExprKind Kind;
            PlaceCategory Category;
            bool IsUnalignedPacked;
            TypeId ExprType;
            core::SourceId Source;
            core::SourceRange Span;
            HirOriginId Origin;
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
            // 路径与清理标志的关系见“临时对象的清理条件”。数组下标保留目标 usize 全宽。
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

    enum class HirLogicalOpKind : std::uint8_t
    {
        And,
        Or,
    };

    enum class IndirectCallKind : std::uint8_t
    {
        TwoSlotFunc,
        TwoSlotFuncExplicitMove,
        SingleSlotFuncPtr,
    };

    enum class ConstructArrayMode : std::uint8_t
    {
        Elements,
        Repeat,
        ElementDefault,
    };

    // 统一表达逻辑构造/返回目的地（空、局部槽或地点表达式），具体表达式子类均以私有 friend class HirArena 构造。
    struct HirDestination
    {
            std::variant<std::monostate, LocalSlotId, const HirExpr*> Storage;

            static constexpr HirDestination none() noexcept;
            static constexpr HirDestination slot(LocalSlotId Slot) noexcept;
            static constexpr HirDestination place(const HirExpr* PlaceExpr) noexcept;
            constexpr bool isNone() const noexcept;
            constexpr bool isSlot() const noexcept;
            constexpr bool isPlace() const noexcept;
            constexpr LocalSlotId slotId() const noexcept;
            constexpr const HirExpr* placeExpr() const noexcept;
    };

    class HirShortCircuitLogicalExpr final : public HirExpr
    {
        public:
            HirLogicalOpKind Op = HirLogicalOpKind::And;
            const HirExpr* Lhs = nullptr;
            const HirExpr* Rhs = nullptr;

        private:
            friend class HirArena;
            using HirExpr::HirExpr;
    };

    class HirCastExpr final : public HirExpr
    {
        public:
            HirCastKind CastKind = HirCastKind::IntExtendOrTrunc;
            const HirExpr* Operand = nullptr;
            TypeId TestedTargetType; // DynamicTypeTestIs 保存被测目标类型（ExprType 恒为 bool）

        private:
            friend class HirArena;
            using HirExpr::HirExpr;
    };

    class HirCheckCastExpr final : public HirExpr
    {
        public:
            const HirExpr* Operand = nullptr; // 目标类型直接取 HirExpr::type()

        private:
            friend class HirArena;
            using HirExpr::HirExpr;
    };

    struct HirDirectCallTarget
    {
            DefId Callee;
            const MonomorphKey* Instance = nullptr;
    };

    struct HirIndirectCallTarget
    {
            const HirExpr* Callee = nullptr;
            IndirectCallKind Kind = IndirectCallKind::TwoSlotFunc;
            constexpr bool isSingleSlot() const noexcept;
            constexpr bool isExplicitCalleeMove() const noexcept;
    };

    struct HirVirtualCallTarget
    {
            const HirExpr* Receiver = nullptr;
            std::uint32_t SlotIndex = 0;
            std::optional<TypeId> InterfaceType;
    };

    struct HirIntrinsicCallTarget
    {
            HirIntrinsicKind Kind = HirIntrinsicKind::None;
            std::uint16_t SubOp = 0; // RuntimeReflectOp / AtomicOp / MutexOp 的子操作码
            TypeId TargetType; // 泛型反射与元素原语的目标类型
            const HirExpr* ElementInit = nullptr;
            DefId DirectCallee;
            const MonomorphKey* CalleeInstance = nullptr;
    };

    using HirCallTarget = std::variant<HirDirectCallTarget, HirIndirectCallTarget, HirVirtualCallTarget, HirIntrinsicCallTarget>;

    struct HirCallPayload
    {
            HirCallTarget Target;
            std::span<const HirExpr* const> OrderedEvalArgs;
            std::span<const std::uint32_t> ParamToEvalOrderMap; // 0 基索引对齐 SemFuncSig::Params（不含接收者）
            std::span<const std::uint32_t> VariadicEvalIndices;
            HirDestination SretDestination;
            ConstructTargetKind SretTargetKind = ConstructTargetKind::CompleteObject;
            bool IsNoReturn = false;

            const HirDirectCallTarget* directTarget() const noexcept;
            const HirIndirectCallTarget* indirectTarget() const noexcept;
            const HirVirtualCallTarget* virtualTarget() const noexcept;
            const HirIntrinsicCallTarget* intrinsicTarget() const noexcept;
            HirCallDispatchKind dispatch() const noexcept;
            const HirExpr* calleeOrReceiver() const noexcept;
            const HirExpr* elementInit() const noexcept;
    };

    // 供 HirBuilder::buildCall 接收的纯聚合描述子（避免外部构造受保护基类 HirCallExpr）。
    struct HirCallDesc : HirCallPayload
    {
            TypeId ResultType;
            PlaceCategory Category = PlaceCategory::Rvalue;
            bool IsUnalignedPacked = false;
            core::SourceRange Span;
    };

    class HirCallExpr final : public HirExpr, public HirCallPayload
    {
        private:
            friend class HirArena;
            HirCallExpr(const HirCallDesc& Descriptor, core::SourceId Source, HirOriginId Origin);
    };

    class HirAwaitExpr final : public HirExpr
    {
        public:
            using HirExpr::HirExpr;
            const HirExpr* Operand = nullptr;
            LocalSlotId TaskSlot;
            std::uint32_t SuspendId = 0;
    };

    class HirGeneratorNextExpr final : public HirExpr
    {
        public:
            using HirExpr::HirExpr;
            LocalSlotId SelfSlot;
            ResolvedMethodRef TaskCtor;
            ResolvedMethodRef EmptyCtor;
            ResolvedMethodRef ValueCtor;
    };

    struct HirArrayProjection
    {
            std::uint64_t FirstElement = 0;
            std::uint64_t Length = 1;
            bool IsSpread = false;
            std::optional<HirCastKind> ElementCast;
    };

    class HirConstructExpr final : public HirExpr
    {
        public:
            ConstructPlan Plan;
            HirDestination Destination;
            ConstructArrayMode ArrayMode = ConstructArrayMode::Elements;
            std::span<const HirArrayProjection> ArrayProjections;
            std::span<const HirExpr* const> OrderedEvalArgs;
            std::span<const std::uint32_t> ParamToEvalOrderMap;

        private:
            friend class HirArena;
            using HirExpr::HirExpr;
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

    class HirMovePlaceExpr final : public HirExpr
    {
        public:
            using HirExpr::HirExpr;
            const HirExpr* PlaceExpr = nullptr;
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
            HirDestination Destination; // 支持局部槽或直接就地构造到目标地点（含 #[nonmovable] 捕获闭包）
            std::span<const HirExpr* const> CaptureInits;

        private:
            friend class HirArena;
            using HirExpr::HirExpr;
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
            std::span<const HirQuoteArg> OrderedArgs; // 按 TokenCursor 的 SubstitutionIndex 索引，展开后缀由词法模板提供
    };

    struct HirConstructMetaTypeDesc
    {
            MetaTypeConstructKind ConstructKind = MetaTypeConstructKind::Pointer;
            Qualifier Qual = Qualifier::Mut; // Pointer/Reference/Slice 统一使用 Qualifier
            bool IsCVariadic = false;
            DefId TemplateDef;
            const HirExpr* ParentMetaTypeExpr = nullptr;
            AbiKind FuncAbi = AbiKind::Ink;
            frontend::ast::FuncTypeSpelling FuncSpelling = frontend::ast::FuncTypeSpelling::Func;
            std::span<const HirExpr* const> Operands;
            std::span<const std::uint32_t> ParamIndexMap;
            core::SourceRange Span;
    };

    class HirConstructMetaTypeExpr final : public HirExpr
    {
        public:
            MetaTypeConstructKind ConstructKind = MetaTypeConstructKind::Pointer;
            Qualifier Qual = Qualifier::Mut;
            bool IsCVariadic = false; // 仅 Function 有效
            DefId TemplateDef; // 仅 NominalOrAliasInstance 有效
            const HirExpr* ParentMetaTypeExpr = nullptr; // 嵌套泛型路径（如 Outer[T].Inner[U]）的外层元类型表达式
            AbiKind FuncAbi = AbiKind::Ink;
            frontend::ast::FuncTypeSpelling FuncSpelling = frontend::ast::FuncTypeSpelling::Func;
            // Function 时 [0..N-2] 为形参类型、末项为返回类型；CodeFragment 时第 0 项为 CodeKind 表达式；NominalOrAliasInstance 时配合 ParamIndexMap 支持命名/默认实参
            std::span<const HirExpr* const> TypeOrValueOperands;
            std::span<const std::uint32_t> ParamIndexMap; // 空表示按位置 0..K-1 对应；非空表示第 i 个操作数绑定到目标模板参数下标（未覆盖项取模板默认值）

        private:
            friend class HirArena;
            using HirExpr::HirExpr;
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
            std::uint32_t QueryingModuleIndex = 0;
            std::optional<std::uint32_t> TemplateDefModuleIndex;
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
