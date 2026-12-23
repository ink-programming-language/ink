# `ink::hir` 内存池与统一构造器

- **源码路径**：`src/include/ink/hir/hir_arena.h`、`src/include/ink/hir/hir_builder.h`、`src/lib/hir/`

---

### arch-hir-builder

**HIR 内存池与构造器（`HirArena` 与 `HirBuilder`）** `[DONE]`

`HirArena` 采用分块连续线性分配器（Bump-Pointer Arena）持有所有 `HirStmt`、`HirExpr` 和节点数组切片；`create` 与 `copySlice` 通过 `static_assert(std::is_trivially_destructible_v<...>)` 强制所有节点与切片元素平凡析构，随 [`SemaSession`](../sema/session.md#arch-sema-session) 一次性释放。

节点基类授权 `HirArena` 直接调用受保护的构造器。`create<NodeType>` 在自身函数体内用 `::new (allocateBytes(sizeof(NodeType), alignof(NodeType))) NodeType(std::forward<ArgTypes>(Args)...)` 构造，禁止转交无访问权限的通用工厂。`HirBuilder::build*` 从具体节点种类确定标签，`buildBreakOrContinue` 根据 `IsContinue` 选择 `HirJumpStmt` 的两个合法标签。反序列化也通过这些入口构造，外部标签先经[记录校验](../inkmeta/schema.md#arch-inkmeta-bodies)。

`HirBuilder` 封装 `HirArena` 节点分配、当前 `SourceId` 标注（支持跨文件 `quote`/`@decorator` 拼接节点携带各自来源文件）、局部槽与清理作用域栈维护，同时供前端语义脱糖（[`TypeChecker`](../sema/check.md#arch-sema-typecheck)）与元数据反序列化（[`PackageMetadataStore`](../inkmeta/schema.md#arch-inkmeta-reuse)）复用。

- **源码构建路径**：`beginFunction` 自动创建函数顶层 `ParamCleanupScope`，按[槽表](nodes.md#arch-hir-containers)记录逻辑结果。构建期间槽位与清理作用域头暂存于 `std::deque` 稳定缓冲区，各块语句列表、循环/分支初始化语句列表与作用域动作暂存于每节点/每作用域 `std::vector`（注意通过 `blockStatements()` / `scopeActions()` 取得的 `std::span` 为即时视图，不得跨同块 `prependStmtToBlock` 或同作用域 `registerCleanupAction` 调用持有）；`sealBeforeFlow()` 产出可变视图 `MutableHirFuncBody`，借由 `MutableBlockNodes`/`MutableSwitchNodes`/`MutableForNodes`/`MutableAssignNodes`/`MutableReturnNodes` 在零 `const_cast` 下供 [`FlowAnalyzer`](../sema/flow.md#arch-sema-flow) 构造辅助 `HirSetDropFlagStmt` / `HirCastExpr` 并回填 [`AssignmentPlan`](nodes.md#arch-hir-stmts) 与 `AssignmentMode`、`ReturnTransferKind`、`DropFlag`、清理动作及块首/`switch`/`for` `InitStmts` 前插 `SetDropFlag`；递归复制赋值计划的 `Elements` 和补全后的临时清理切片，禁止引用检查器的临时缓冲。流分析完成后调用 `finalizeAfterFlow()` 将全部切片与节点拷贝冻结进 `HirArena`，返回只读 `const HirFuncBody*`。
- **[协程体](nodes.md#arch-hir-async)**。`beginFunction` 有 `Coroutine` 时用它初始化计划并按 `BodyResultType` 选择函数体逻辑结果槽。`setHandleCtor` 绑定句柄构造器，封口时核对所属实例与签名返回类型相同。`registerReservation` 将[预留槽](nodes.md#arch-hir-async)绑定到已建节点。`buildAwait` 和 `buildYield` 在同一表中分配挂起编号并预留记录。`setSuspendPoint` 按编号写回，立即复制所有嵌套切片。封口时检查每项均已写入一次，不把空记录当作不可达项。`finalizeAfterFlow` 将计划随函数体冻结，预留记录和已定位表达式引用指向同一份冻结节点。[求值体恢复](../inkmeta/schema.md#arch-inkmeta-async)不走此路径。
- **[起源](nodes.md#arch-hir-origin)写入**。`beginFunction` 与 `beginDeserializedFunction` 保存函数起源并设置当前位置。切换输入或展开链时用 `setCurrentSource` 同时设置文件与起源，构造节点或分配槽时立即复制。嵌套降级返回后恢复调用处位置。已带位置的动作和流分析补建的节点直接使用各自的起源，不能从最终构建游标补猜。
- **`.inkmeta` 反序列化路径**：调用 `beginDeserializedFunction` 按磁盘 `ScopeCount` 一次性预置清理作用域骨架（避免 `beginFunction` 自动分配 Scope 0 导致编号偏移或前向引用越界），随后通过 `setDeserializedDropFlagCount()` 与 `bindDeserializedSlotDropFlag()` 精确还原跨序 `DropFlagId` 编号及条件清理标志，按后序解码全部 `HirExpr[]`/`HirStmt[]`，再通过 `defineDeserializedCleanupScope()` 填充每个预置作用域的 `Parent`/`Flags`/`Actions`，最后经 `finishDeserializedFunction()` 直接产出只读 `const HirFuncBody*`，确保两条路径内存结构完全一致。

**可变视图的有效期**。每次 `beginFunction` 使用新的构建序号。构建器不可复制或移动，生命周期覆盖所有借用。仅 `sealBeforeFlow` 创建唯一的可变句柄并转入回填阶段。移动句柄清空源端，所有访问先核对构建器、序号、当前草稿与回填阶段，再访问槽或节点。封口或放弃时先撤销写权限，再释放草稿和回填索引。未交付即销毁的有效句柄按放弃处理。失效访问属于内部错误，不得写入已冻结的节点或下一函数。测试移动后访问旧句柄、重复封口、提前失败后复用同一构建器。

#### 分支头的构建

按 [`flow-if-init`](../../semantic/05-expressions-and-flow.md#flow-if-init) 降低运行期 `IfStmt`。每个 `if` 或 `elif` 头通过 `pushCleanupScope` 建立子作用域。先按源码顺序构建头部初始化语句，再用 `buildIf` 保存条件、`CondTemporaries` 和分支块。用 `buildBlock` 把初始化语句及末尾的 [`HirIfStmt`](nodes.md#arch-hir-stmts) 包在该作用域中。下一层 `elif` 在上层头的作用域下递归构建，所得块仅放入上层 `ElseBlock`。最后一层使用源码的 `else` 块，省略时留空。

验收时在前后两个头部分别构造带析构记录的守卫。检查前一条件为真时未构造第二个守卫，为假时在 `elif` 中仍能访问前一绑定。第二个分支正常结束或提前 `return` 时均先清理后一个守卫。

#### 构造接口

```cpp
namespace ink::hir
{
    class HirArena final
    {
        public:
            HirArena() = default;
            ~HirArena();

            HirArena(const HirArena&) = delete;
            HirArena& operator=(const HirArena&) = delete;

            void* allocateBytes(std::size_t Size, std::size_t Align);

            template <typename NodeType, typename... ArgTypes>
            NodeType* create(ArgTypes&&... Args);

            template <typename ElemType>
            std::span<const ElemType> copySlice(std::span<const ElemType> Elements);

        private:
            struct Chunk
            {
                    std::unique_ptr<std::byte[]> Memory;
                    std::size_t Capacity = 0;
                    std::size_t Used = 0;
            };

            std::vector<Chunk> Chunks;
    };

    // sealBeforeFlow 产出的受控可变句柄，由 HirBuilder 底层 deque 缓冲支撑，仅限 FlowAnalyzer 在封口前使用。
    class MutableHirFuncBody final
    {
        public:
            MutableHirFuncBody(const MutableHirFuncBody&) = delete;
            MutableHirFuncBody& operator=(const MutableHirFuncBody&) = delete;
            MutableHirFuncBody(MutableHirFuncBody&& Other) noexcept;
            MutableHirFuncBody& operator=(MutableHirFuncBody&&) = delete;
            ~MutableHirFuncBody();

            const HirFuncBody& header() const noexcept;
            const HirBlockStmt* rootBlock() const noexcept;
            std::span<const HirStmt* const> blockStatements(const HirBlockStmt* Block) const noexcept;
            const HirLocalSlot& slot(LocalSlotId Slot) const noexcept;
            std::uint32_t slotCount() const noexcept;
            const HirCleanupScope& scope(CleanupScopeId Scope) const noexcept;
            std::span<const HirCleanupAction> scopeActions(CleanupScopeId Scope) const noexcept;

            DropFlagId allocateDropFlagForSlot(LocalSlotId Slot);
            DropFlagId allocateStandaloneDropFlag();
            void registerCleanupAction(CleanupScopeId Scope, const HirCleanupAction& Action);
            void replaceCleanupAction(CleanupScopeId Scope, std::uint32_t ActionIndex, const HirCleanupAction& Action);
            const HirStmt* buildSetDropFlag(DropFlagId Flag, bool Value, core::SourceId Source, core::SourceRange Span, HirOriginId Origin);
            const HirExpr* buildCast(HirCastKind CastKind, const HirExpr* Operand, TypeId ResultType, core::SourceId Source, core::SourceRange Span, HirOriginId Origin, TypeId TestedTargetType = {});
            void prependStmtToBlock(const HirBlockStmt* Block, const HirStmt* Stmt);
            void prependStmtToSwitchInit(const HirSwitchStmt* SwitchStmt, const HirStmt* Stmt);
            void prependStmtToForInit(const HirForClassicStmt* ForStmt, const HirStmt* Stmt);
            void patchAssignStmt(const HirAssignStmt* Assign, AssignmentMode Mode, const AssignmentPlan& Plan, std::span<const StmtTemporaryCleanup> StmtTemporaries);
            void setSuspendPoint(std::uint32_t SuspendId, const HirSuspendPoint& Point);
            void patchReturnTransfer(const HirReturnStmt* ReturnStmt, ReturnTransferKind TransferKind, ResolvedMethodRef CopyCtor = {});

        private:
            friend class HirBuilder;

            MutableHirFuncBody(class HirBuilder& Owner, HirFuncBody& Draft, std::uint64_t Serial);
            std::uint64_t BuildSerial = 0;
            class HirBuilder* Builder = nullptr;
            HirFuncBody* DraftBody = nullptr;
    };

    class HirBuilder final
    {
        public:
            HirBuilder(HirArena& Arena, TypeTable& Types, LayoutTable& Layouts);
            HirBuilder(const HirBuilder&) = delete;
            HirBuilder& operator=(const HirBuilder&) = delete;

            CleanupScopeId beginFunction(DefId OwnerDef, const MonomorphKey* InstanceKey, const SemFuncSig& Signature, bool IsComptimeOnly, bool IsNoReturn, bool IsDelegatingConstructor, bool HasClosureEnvParam, std::uint64_t InheritedAllowLintMask, core::SourceId Source, core::SourceRange Span, HirOriginId Origin, std::uint32_t WrapLayerDepth = 0, SynthLifecycleTag SynthTag = SynthLifecycleTag::None, InlineHintKind InlineHint = InlineHintKind::None, bool IsCold = false, std::optional<HirCoroutineInfo> Coroutine = std::nullopt);
            void setHandleCtor(ResolvedMethodRef Ctor);
            bool beginDeserializedFunction(DefId OwnerDef, const MonomorphKey* InstanceKey, const SemFuncSig& Signature, bool IsComptimeOnly, bool IsNoReturn, bool IsDelegatingConstructor, bool HasClosureEnvParam, std::uint64_t InheritedAllowLintMask, std::uint32_t ScopeCount, CleanupScopeId ParamCleanupScope, core::SourceId Source, core::SourceRange Span, HirOriginId Origin, std::uint32_t WrapLayerDepth = 0, SynthLifecycleTag SynthTag = SynthLifecycleTag::None, InlineHintKind InlineHint = InlineHintKind::None, bool IsCold = false);
            void defineDeserializedCleanupScope(CleanupScopeId Scope, CleanupScopeId Parent, bool IsLoopBody, bool IsDeferBoundary, std::span<const HirCleanupAction> Actions);
            void setCurrentSource(core::SourceId Source, HirOriginId Origin) noexcept;
            LocalSlotId allocateSlot(LocalSlotKind Kind, core::Name Name, TypeId Type, bool IsMutable, bool IsRef, core::SourceRange Span, std::uint64_t OuterComptimeVarKey = 0);
            DropFlagId allocateDropFlagForSlot(LocalSlotId Slot);
            DropFlagId allocateStandaloneDropFlag();
            void setDeserializedDropFlagCount(std::uint32_t Count) noexcept;
            void bindDeserializedSlotDropFlag(LocalSlotId Slot, DropFlagId Flag) noexcept;

            CleanupScopeId pushCleanupScope(CleanupScopeId Parent, bool IsLoopBody, bool IsDeferBoundary);
            void registerCleanupAction(CleanupScopeId Scope, const HirCleanupAction& Action);
            void replaceCleanupAction(CleanupScopeId Scope, std::uint32_t ActionIndex, const HirCleanupAction& Action);

            const HirExpr* buildConstVal(ConstValId Value, TypeId Type, PlaceCategory Category, core::SourceRange Span);
            const HirExpr* buildSlotRef(LocalSlotId Slot, TypeId Type, PlaceCategory Category, core::SourceRange Span);
            const HirExpr* buildGlobalRef(DefId GlobalDef, const MonomorphKey* HostInstance, TypeId Type, PlaceCategory Category, core::SourceRange Span);
            const HirExpr* buildFuncRef(DefId FuncDef, const MonomorphKey* InstanceKey, TypeId Type, core::SourceRange Span);
            const HirExpr* buildFieldAccess(const HirExpr* Base, std::uint32_t FieldIndex, TypeId FieldType, PlaceCategory Category, bool PropagatePackedUnaligned, core::SourceRange Span);
            const HirExpr* buildTupleElement(const HirExpr* Base, std::uint32_t ElementIndex, TypeId ElementType, PlaceCategory Category, bool PropagatePackedUnaligned, core::SourceRange Span);
            const HirExpr* buildArrayOrSliceIndex(const HirExpr* Base, const HirExpr* IndexExpr, TypeId ElementType, PlaceCategory Category, bool Unchecked, bool PropagatePackedUnaligned, core::SourceRange Span);
            const HirExpr* buildSliceRange(const HirExpr* Base, const HirExpr* StartExpr, const HirExpr* EndExpr, bool Inclusive, TypeId SliceType, core::SourceRange Span);
            const HirExpr* buildDeref(const HirExpr* PtrExpr, TypeId PointeeType, PlaceCategory Category, core::SourceRange Span);
            const HirExpr* buildBindRef(const HirExpr* TargetPlace, bool IsConstRef, TypeId RefType, core::SourceRange Span);
            const HirExpr* buildAddressOf(const HirExpr* PlaceExpr, TypeId PtrType, core::SourceRange Span, bool IsDirectUnionFieldAddr = false);
            const HirExpr* buildMoveSlot(LocalSlotId Slot, TypeId Type, core::SourceRange Span, std::span<const PartialMoveStep> PartialMovePath = {});
            const HirExpr* buildUnaryArith(HirUnaryOpKind Op, const HirExpr* Operand, TypeId ResultType, core::SourceRange Span);
            const HirExpr* buildBinaryArith(HirBinaryOpKind Op, const HirExpr* Lhs, const HirExpr* Rhs, TypeId ResultType, core::SourceRange Span);
            const HirExpr* buildShortCircuitLogical(bool IsLogicalOr, const HirExpr* Lhs, const HirExpr* Rhs, core::SourceRange Span);
            const HirExpr* buildCast(HirCastKind CastKind, const HirExpr* Operand, TypeId ResultType, core::SourceRange Span, TypeId TestedTargetType = {});
            const HirExpr* buildCheckCast(const HirExpr* Operand, TypeId TargetType, core::SourceRange Span);
            const HirExpr* buildCall(const HirCallDesc& Descriptor);
            void registerReservation(const HirReservation& Reservation);
            const HirAwaitExpr* buildAwait(const HirExpr* Operand, LocalSlotId TaskSlot, TypeId ResultType, PlaceCategory Category, core::SourceRange Span);
            const HirGeneratorNextExpr* buildGeneratorNext(LocalSlotId SelfSlot, ResolvedMethodRef TaskCtor, ResolvedMethodRef EmptyCtor, ResolvedMethodRef ValueCtor, TypeId ResultType, core::SourceRange Span);
            const HirExpr* buildConstruct(const ConstructPlan& Plan, LocalSlotId DestSlot, const HirExpr* DestPlaceExpr, std::span<const HirExpr* const> OrderedEvalArgs, std::span<const std::uint32_t> ParamToEvalOrderMap, core::SourceRange Span, bool IsRepeat = false, bool IsElementDefault = false);
            const HirExpr* buildHeapNew(const ConstructPlan& Plan, std::span<const HirExpr* const> OrderedEvalArgs, std::span<const std::uint32_t> ParamToEvalOrderMap, TypeId PtrType, core::SourceRange Span);
            const HirExpr* buildPlacementNew(const ConstructPlan& Plan, const HirExpr* PlacementAddr, std::span<const HirExpr* const> OrderedEvalArgs, std::span<const std::uint32_t> ParamToEvalOrderMap, TypeId PtrType, core::SourceRange Span, bool IsDirectUnionFieldAddr = false);
            const HirExpr* buildHeapDelete(const HirExpr* PtrExpr, core::SourceRange Span);
            const HirExpr* buildMovePlace(const HirExpr* PlaceExpr, TypeId ValueType, core::SourceRange Span);
            const HirExpr* buildExplicitDeinit(const HirExpr* PlaceExpr, core::SourceRange Span);
            const HirExpr* buildMakeClosure(TypeId ClosureType, LocalSlotId DestSlot, const HirExpr* DestPlaceExpr, std::span<const HirExpr* const> CaptureInits, core::SourceRange Span);
            const HirExpr* buildDynamicReflectQuery(DynamicReflectQueryKind QueryKind, const HirExpr* Operand, TypeId ResultType, core::SourceRange Span);
            const HirExpr* buildEvalQuote(frontend::ast::CodeSlotKind SlotKind, std::uint32_t QuoteTemplateId, std::span<const HirQuoteArg> OrderedArgs, TypeId ResultType, core::SourceRange Span);
            const HirExpr* buildConstructMetaType(MetaTypeConstructKind ConstructKind, bool IsConstQual, bool IsMutSlice, bool IsCVariadic, DefId TemplateDef, const HirExpr* ParentMetaTypeExpr, AbiKind FuncAbi, frontend::ast::FuncTypeSpelling FuncSpelling, std::span<const HirExpr* const> Operands, std::span<const std::uint32_t> ParamIndexMap, core::SourceRange Span);
            const HirExpr* buildMetaTypeIs(const HirExpr* LhsTypeExpr, const HirExpr* RhsTypeExpr, core::SourceRange Span);
            const HirExpr* buildComptimeTypeQuery(ComptimeTypeQueryKind QueryKind, const HirExpr* TypeExpr, TypeId ResultType, std::uint32_t QueryingModuleIndex, std::optional<std::uint32_t> TemplateDefModuleIndex, core::SourceRange Span);
            const HirExpr* buildCompileDiag(bool IsWarning, const HirExpr* MessageExpr, core::SourceRange Span);
            const HirExpr* buildConditional(const HirExpr* Cond, const HirExpr* ThenExpr, const HirExpr* ElseExpr, TypeId ResultType, PlaceCategory Category, bool IsUnalignedPacked, core::SourceRange Span);
            const HirExpr* buildStmtExpr(const HirBlockStmt* Block, const HirExpr* ResultExpr, core::SourceRange Span);
            const HirExpr* buildTrap(HirTrapKind TrapKind, TypeId ResultType, core::SourceRange Span);

            const HirBlockStmt* buildBlock(CleanupScopeId Scope, std::span<const HirStmt* const> Statements, core::SourceRange Span, std::uint32_t BreakTargetId = 0);
            const HirStmt* buildSlotInit(LocalSlotId Slot, const HirExpr* InitValue, std::span<const StmtTemporaryCleanup> StmtTemporaries, core::SourceRange Span);
            const HirStmt* buildAssign(AssignmentMode Mode, const HirExpr* Target, const HirExpr* Value, TypeId OriginalSourceType, const AssignmentPlan& Plan, std::span<const StmtTemporaryCleanup> StmtTemporaries, core::SourceRange Span, frontend::ast::AssignOpKind PackedScalarCompoundOp = frontend::ast::AssignOpKind::Assign, bool IsCompoundAssign = false, PlaceCategory OriginalSourceCategory = PlaceCategory::Rvalue, bool BorrowsOwnedSubobject = false);
            const HirStmt* buildExprStmt(const HirExpr* Expr, std::span<const StmtTemporaryCleanup> StmtTemporaries, core::SourceRange Span);
            const HirStmt* buildSetDropFlag(DropFlagId Flag, bool Value, core::SourceRange Span);
            const HirStmt* buildIf(const HirExpr* Cond, std::span<const StmtTemporaryCleanup> CondTemporaries, const HirBlockStmt* ThenBlock, const HirBlockStmt* ElseBlock, core::SourceRange Span);
            const HirStmt* buildSwitch(CleanupScopeId InitScope, std::span<const HirStmt* const> InitStmts, CleanupScopeId ScrutineeScope, const HirExpr* Scrutinee, bool IsStringSwitch, bool CasesCoverFullDomain, std::span<const HirSwitchArm> Arms, const HirBlockStmt* DefaultBlock, std::uint32_t SwitchTargetId, core::SourceRange Span);
            const HirStmt* buildWhile(CleanupScopeId OuterScope, const HirExpr* Cond, std::span<const StmtTemporaryCleanup> CondTemporaries, bool CondIsLiteralTrue, const HirBlockStmt* BodyBlock, std::uint32_t LoopId, core::SourceRange Span);
            const HirStmt* buildDoWhile(CleanupScopeId OuterScope, const HirBlockStmt* BodyBlock, const HirExpr* Cond, std::span<const StmtTemporaryCleanup> CondTemporaries, bool CondIsLiteralTrue, std::uint32_t LoopId, core::SourceRange Span);
            const HirStmt* buildForClassic(CleanupScopeId InitScope, std::span<const HirStmt* const> InitStmts, const HirExpr* Cond, std::span<const StmtTemporaryCleanup> CondTemporaries, bool CondIsLiteralTrue, const HirBlockStmt* BodyBlock, const HirBlockStmt* StepBlock, std::uint32_t LoopId, core::SourceRange Span);
            const HirYieldStmt* buildYield(const HirExpr* Value, std::span<const StmtTemporaryCleanup> StmtTemporaries, core::SourceRange Span);
            const HirStmt* buildReturn(CleanupScopeId FromScope, const HirExpr* Value, std::span<const StmtTemporaryCleanup> StmtTemporaries, core::SourceRange Span, ReturnTransferKind TransferKind = ReturnTransferKind::DirectOrCopy, ResolvedMethodRef CopyCtor = {});
            const HirStmt* buildBreakOrContinue(bool IsContinue, CleanupScopeId FromScope, CleanupScopeId TargetScope, std::uint32_t TargetLoopOrSwitchId, core::SourceRange Span);
            const HirStmt* buildDeferReg(CleanupScopeId Scope, std::uint32_t ActionIndex, core::SourceRange Span);
            const HirStmt* buildRollbackClassVptr(LocalSlotId SelfSlot, TypeId TargetBaseClass, core::SourceRange Span);
            const HirStmt* buildUnreachable(core::SourceRange Span);

            MutableHirFuncBody sealBeforeFlow(const HirBlockStmt* RootBlock);
            const HirFuncBody* finalizeAfterFlow(MutableHirFuncBody&& MutableBody);
            const HirFuncBody* finishDeserializedFunction(const HirBlockStmt* RootBlock);

        private:
            friend class MutableHirFuncBody;
            void abandonDraft() noexcept;
            std::uint64_t BuildSerial = 0;
            HirFuncBody* FlowDraft = nullptr;

            HirArena& Arena;
            TypeTable& Types;
            LayoutTable& Layouts;
            DefId CurrentOwnerDef;
            const MonomorphKey* CurrentInstanceKey = nullptr;
            SemFuncSig CurrentSignature;
            std::optional<HirCoroutinePlan> CurrentCoroutinePlan;
            std::vector<HirReservation> PendingReservations;
            std::vector<std::optional<HirSuspendPoint>> PendingSuspendPoints;
            std::uint32_t CurrentWrapLayerDepth = 0;
            SynthLifecycleTag CurrentSynthTag = SynthLifecycleTag::None;
            InlineHintKind CurrentInlineHint = InlineHintKind::None;
            bool CurrentIsCold = false;
            bool CurrentIsComptimeOnly = false;
            bool CurrentIsNoReturn = false;
            bool CurrentIsDelegatingConstructor = false;
            bool CurrentHasClosureEnvParam = false;
            std::uint64_t CurrentInheritedAllowLintMask = 0;
            core::SourceId CurrentSource;
            HirOriginId CurrentOrigin;
            core::SourceId CurrentFuncSource;
            HirOriginId CurrentFuncOrigin;
            core::SourceRange CurrentFuncSpan;
            CleanupScopeId CurrentParamCleanupScope;
            std::deque<HirLocalSlot> PendingSlots;
            std::uint32_t PendingDropFlags = 0;
            std::deque<std::vector<HirCleanupAction>> PendingScopeActions;
            std::deque<HirCleanupScope> PendingScopes;
            std::unordered_map<const HirBlockStmt*, std::vector<const HirStmt*>> PendingBlockStmts;
            std::unordered_map<const HirBlockStmt*, HirBlockStmt*> MutableBlockNodes; // 免 const_cast 回填冻结后的 HirBlockStmt::Statements
            std::unordered_map<const HirSwitchStmt*, std::vector<const HirStmt*>> PendingSwitchInitStmts;
            std::unordered_map<const HirSwitchStmt*, HirSwitchStmt*> MutableSwitchNodes;
            std::unordered_map<const HirForClassicStmt*, std::vector<const HirStmt*>> PendingForInitStmts;
            std::unordered_map<const HirForClassicStmt*, HirForClassicStmt*> MutableForNodes;
            std::unordered_map<const HirAssignStmt*, HirAssignStmt*> MutableAssignNodes;
            std::unordered_map<const HirReturnStmt*, HirReturnStmt*> MutableReturnNodes;
    };
} // namespace ink::hir
```
