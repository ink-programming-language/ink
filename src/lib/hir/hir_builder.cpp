#include "ink/hir/hir_builder.h"

#include "coroutine_verify.h"
#include "ink/core/support/core_define.h"
#include "ink/core/support/macro_utils.h"
#include "ink/hir/hir_visitor.h"

#include <algorithm>
#include <unordered_set>
#include <utility>
#include <variant>

namespace ink::hir
{
    namespace
    {
        // Break and Continue share HirJumpStmt, so the kind determines the type.
        template <auto Kind>
        struct NodeForKind;

#define INK_HIR_NODE(Kind, NodeType) \
    template <>                      \
    struct NodeForKind<Kind>         \
    {                                \
            using Type = NodeType;   \
    };
#define INK_HIR_EXPR(Name, Type, ...) INK_HIR_NODE(HirExprKind::Name, Type)
#include "ink/hir/hir_expr.def"
#undef INK_HIR_EXPR
#define INK_HIR_STMT(Name, Type, ...) INK_HIR_NODE(HirStmtKind::Name, Type)
#include "ink/hir/hir_stmt.def"
#undef INK_HIR_STMT
#undef INK_HIR_NODE

        bool validGeneratorNext(const HirGeneratorNextExpr& Next, const HirFunctionHeader& Function, const std::deque<HirLocalSlot>& Slots, const TypeTable& Types)
        {
            INK_RETURN_IF(!Next.SelfSlot.valid() || Next.SelfSlot.Index >= Slots.size() || Next.type() != Function.Signature.ReturnType || !Types.isTaskInstance(Next.type()), false);
            const auto& Slot = Slots[Next.SelfSlot.Index];
            INK_RETURN_IF(Slot.Kind != LocalSlotKind::ReceiverSelf || !Slot.IsReferenceBinding || Slot.Type != Function.Signature.ReceiverType || !Types.contains(Slot.Type), false);
            const auto& Reference = Types.get(Slot.Type);
            INK_RETURN_IF(Reference.Kind != SemTypeKind::Reference || Reference.IsConstQual || !Types.isGeneratorInstance(Reference.ElementType, GeneratorKind::Async), false);
            const auto* Generator = Types.get(Reference.ElementType).InstanceKey;
            const auto* Task = Types.get(Next.type()).InstanceKey;
            INK_RETURN_IF(!Generator || Generator != Function.InstanceKey || !Task || !Next.TaskCtor.valid() || Next.TaskCtor.InstanceKey != Task || !Next.EmptyCtor.valid() || !Next.ValueCtor.valid() || Next.EmptyCtor.MethodDef == Next.ValueCtor.MethodDef, false);
            // The outer task wraps an optional with the generator's item type.
            // Their constructor keys must match those exact nested instances.
            INK_RETURN_IF(Task->CanonicalArgs.size() != 1U || !Task->CanonicalArgs.front().isType() || !Types.contains(Task->CanonicalArgs.front().typeArg()), false);
            const auto* Optional = Types.get(Task->CanonicalArgs.front().typeArg()).InstanceKey;
            INK_RETURN_IF(!Optional || Next.EmptyCtor.InstanceKey != Optional || Next.ValueCtor.InstanceKey != Optional, false);
            return Generator->CanonicalArgs.size() == 1U && Generator->CanonicalArgs.front().isType() && Optional->CanonicalArgs.size() == 1U && Optional->CanonicalArgs.front().isType() && Generator->CanonicalArgs.front().typeArg() == Optional->CanonicalArgs.front().typeArg();
        }
    } // namespace

    MutableHirFuncBody::MutableHirFuncBody(HirBuilder& Owner, std::uint64_t Serial) noexcept
        : BuildSerial(Serial),
          Builder(&Owner)
    {
    }

    MutableHirFuncBody::MutableHirFuncBody(MutableHirFuncBody&& Other) noexcept
        : BuildSerial(Other.BuildSerial),
          Builder(Other.Builder)
    {
        Other.BuildSerial = 0U;
        Other.Builder = nullptr;
    }

    MutableHirFuncBody::~MutableHirFuncBody()
    {
        if (isValid())
        {
            Builder->abandonDraft();
        }
    }

    bool MutableHirFuncBody::isValid() const noexcept
    {
        return Builder != nullptr && Builder->Phase == HirBuilder::DraftPhase::FlowPatching && Builder->BuildSerial == BuildSerial;
    }

    void MutableHirFuncBody::verifyActive() const noexcept
    {
        INK_PANIC_IF(!isValid(), "Attempted to access an invalid, moved-from, or finalized MutableHirFuncBody");
    }

    const HirFunctionHeader& MutableHirFuncBody::header() const noexcept
    {
        verifyActive();
        return Builder->DraftStorage;
    }

    CleanupScopeId MutableHirFuncBody::paramCleanupScope() const noexcept
    {
        verifyActive();
        return Builder->DraftStorage.ParamCleanupScope;
    }

    const HirBlockStmt* MutableHirFuncBody::rootBlock() const noexcept
    {
        verifyActive();
        return Builder->DraftStorage.RootBlock;
    }

    std::span<const HirStmt* const> MutableHirFuncBody::blockStatements(const HirBlockStmt* Block) const noexcept
    {
        verifyActive();
        return Block != nullptr ? Block->Statements : std::span<const HirStmt* const>{};
    }

    std::span<const HirAssignStmt* const> MutableHirFuncBody::assignStmts() const noexcept
    {
        verifyActive();
        return Builder->PendingAssignOrder;
    }

    const HirLocalSlot& MutableHirFuncBody::slot(LocalSlotId Slot) const noexcept
    {
        verifyActive();
        INK_PANIC_IF(!Slot.valid() || Slot.Index >= Builder->PendingSlots.size(), "MutableHirFuncBody::slot received out-of-range LocalSlotId");
        return Builder->PendingSlots[Slot.Index];
    }

    std::uint32_t MutableHirFuncBody::slotCount() const noexcept
    {
        verifyActive();
        return static_cast<std::uint32_t>(Builder->PendingSlots.size());
    }

    std::uint32_t MutableHirFuncBody::scopeCount() const noexcept
    {
        verifyActive();
        return static_cast<std::uint32_t>(Builder->PendingScopes.size());
    }

    HirCleanupScopeMeta MutableHirFuncBody::scope(CleanupScopeId Scope) const noexcept
    {
        verifyActive();
        INK_PANIC_IF(!Builder->hasCleanupScope(Scope), "MutableHirFuncBody::scope received out-of-range CleanupScopeId");
        return Builder->PendingScopes[Scope.Index];
    }

    std::span<const HirCleanupAction> MutableHirFuncBody::scopeActions(CleanupScopeId Scope) const noexcept
    {
        verifyActive();
        INK_PANIC_IF(!Scope.valid() || Scope.Index >= Builder->PendingScopeActions.size(), "MutableHirFuncBody::scopeActions received out-of-range CleanupScopeId");
        return Builder->PendingScopeActions[Scope.Index];
    }

    LocalSlotId MutableHirFuncBody::allocateAssignmentTemporary(const HirAssignStmt& Assign)
    {
        verifyActive();
        INK_PANIC_IF(!Builder->MutableAssignNodes.contains(&Assign) || !Assign.Value, "assignment temporary requires a local assignment with a value");
        // The slot is private to the assignment. It has no references in the
        // flow graph and is cleaned by that statement, never at block exit.
        HirLocalSlot Slot;
        Slot.Id = LocalSlotId{static_cast<std::uint32_t>(Builder->PendingSlots.size())};
        Slot.Kind = LocalSlotKind::StmtTemporary;
        Slot.Type = Assign.Value->type();
        Slot.IsMutable = true;
        Slot.Source = Assign.source();
        Slot.Span = Assign.span();
        Slot.Origin = Assign.origin();
        Builder->PendingSlots.push_back(Slot);
        return Slot.Id;
    }

    DropFlagId MutableHirFuncBody::allocateDropFlagForSlot(LocalSlotId Slot)
    {
        verifyActive();
        return Builder->allocateDropFlagForSlotImpl(Slot);
    }

    DropFlagId MutableHirFuncBody::allocateStandaloneDropFlag()
    {
        verifyActive();
        return Builder->allocateStandaloneDropFlagImpl();
    }

    std::uint32_t MutableHirFuncBody::registerCleanupAction(CleanupScopeId Scope, const HirCleanupAction& Action)
    {
        verifyActive();
        return Builder->registerCleanupActionImpl(Scope, Action);
    }

    void MutableHirFuncBody::replaceCleanupAction(CleanupScopeId Scope, std::uint32_t ActionIndex, const HirCleanupAction& Action)
    {
        verifyActive();
        Builder->replaceCleanupActionImpl(Scope, ActionIndex, Action);
    }

    const HirStmt* MutableHirFuncBody::buildSetDropFlag(DropFlagId Flag, bool Value, core::SourceId Source, core::SourceRange Span, HirOriginId Origin)
    {
        verifyActive();
        return Builder->createSetDropFlagNode(Flag, Value, Source, Span, Origin);
    }

    const HirExpr* MutableHirFuncBody::buildCast(HirCastKind CastKind, const HirExpr* Operand, TypeId ResultType, core::SourceId Source, core::SourceRange Span, HirOriginId Origin, TypeId TestedTargetType)
    {
        verifyActive();
        return Builder->createCastNode(CastKind, Operand, ResultType, Source, Span, Origin, TestedTargetType);
    }

    void MutableHirFuncBody::prependStmtToBlock(const HirBlockStmt* Block, const HirStmt* Stmt)
    {
        verifyActive();
        Builder->prependStatement(Block, Stmt);
    }

    void MutableHirFuncBody::prependStmtToSwitchInit(const HirSwitchStmt* SwitchStmt, const HirStmt* Stmt)
    {
        verifyActive();
        Builder->prependStatement(SwitchStmt, Stmt);
    }

    void MutableHirFuncBody::prependStmtToForInit(const HirForClassicStmt* ForStmt, const HirStmt* Stmt)
    {
        verifyActive();
        Builder->prependStatement(ForStmt, Stmt);
    }

    void MutableHirFuncBody::patchAssignStmt(const HirAssignStmt* Assign, AssignmentMode Mode, const AssignmentPlan& Plan, std::span<const StmtTemporaryCleanup> StmtTemporaries)
    {
        verifyActive();
        const auto Found = Builder->MutableAssignNodes.find(Assign);
        INK_PANIC_IF(Found == Builder->MutableAssignNodes.end(), "MutableHirFuncBody::patchAssignStmt received a foreign or already frozen HirAssignStmt");
        Found->second->Mode = Mode;
        Found->second->Plan = Builder->deepCopyAssignmentPlan(Plan);
        if (StmtTemporaries.data() != Found->second->StmtTemporaries.data() || StmtTemporaries.size() != Found->second->StmtTemporaries.size())
        {
            Found->second->StmtTemporaries = Builder->deepCopyStmtTemporaries(StmtTemporaries);
        }
    }

    const HirCoroutineInfo* MutableHirFuncBody::coroutineInfo() const noexcept
    {
        verifyActive();
        return Builder->CurrentCoroutinePlan ? &*Builder->CurrentCoroutinePlan : nullptr;
    }

    std::size_t MutableHirFuncBody::suspendPointCount() const noexcept
    {
        verifyActive();
        return Builder->PendingSuspendPoints.size();
    }

    void MutableHirFuncBody::setSuspendPoint(std::uint32_t SuspendId, const HirSuspendPoint& Point)
    {
        verifyActive();
        INK_PANIC_IF(!Builder->CurrentCoroutinePlan.has_value() || SuspendId >= Builder->PendingSuspendPoints.size(), "MutableHirFuncBody::setSuspendPoint received invalid coroutine state or out-of-range SuspendId");
        INK_PANIC_IF(Builder->PendingSuspendPoints[SuspendId].has_value(), "MutableHirFuncBody::setSuspendPoint received a duplicate SuspendId");
        Builder->PendingSuspendPoints[SuspendId] = Builder->deepCopySuspendPoint(Point);
    }

    void MutableHirFuncBody::patchReturnTransfer(const HirReturnStmt* ReturnStmt, ReturnTransferKind TransferKind, ResolvedMethodRef CopyCtor)
    {
        verifyActive();
        const auto Found = Builder->MutableReturnNodes.find(ReturnStmt);
        INK_PANIC_IF(Found == Builder->MutableReturnNodes.end(), "MutableHirFuncBody::patchReturnTransfer received a foreign or already frozen HirReturnStmt");
        Found->second->TransferKind = TransferKind;
        Found->second->CopyCtorMethod = CopyCtor;
    }

    HirBuilder::HirBuilder(HirArena& Arena, TypeTable& Types, OriginResolver ResolveOrigin)
        : Arena(Arena),
          Types(Types),
          ResolveOrigin(std::move(ResolveOrigin))
    {
    }

    HirBuilder::~HirBuilder()
    {
        INK_PANIC_IF(Phase == DraftPhase::FlowPatching, "HirBuilder destroyed while a MutableHirFuncBody is still active");
    }

    bool HirBuilder::hasCleanupScope(CleanupScopeId Scope) const noexcept
    {
        return Scope.valid() && Scope.Index < PendingScopes.size();
    }

    void HirBuilder::requireBuildOrDeserializePhase() const noexcept
    {
        INK_PANIC_IF(Phase != DraftPhase::Building && Phase != DraftPhase::Deserializing, "HirBuilder build operation requires an active Building or Deserializing draft");
    }

    void HirBuilder::requireBuildingPhase() const noexcept
    {
        INK_PANIC_IF(Phase != DraftPhase::Building, "HirBuilder operation requires an active Building draft");
    }

    void HirBuilder::requireDeserializingPhase() const noexcept
    {
        INK_PANIC_IF(Phase != DraftPhase::Deserializing, "HirBuilder deserialization operation requires an active Deserializing draft");
    }

    template <HirExprKind Kind>
    auto* HirBuilder::createExpr(TypeId Type, core::SourceRange Span, PlaceCategory Category, PackedAccess Access)
    {
        requireBuildOrDeserializePhase();
        // The checker has applied the projection's own alignment requirement.
        // A byte field or a slice element can be aligned even in a packed base.
        const bool IsUnaligned = Access == PackedAccess::UnalignedPacked;
        return Arena.create<typename NodeForKind<Kind>::Type>(Kind, Type, Category, IsUnaligned, CurrentSource, Span, originFor(Span));
    }

    template <HirStmtKind Kind>
    auto* HirBuilder::createStmt(core::SourceRange Span)
    {
        requireBuildOrDeserializePhase();
        return Arena.create<typename NodeForKind<Kind>::Type>(Kind, CurrentSource, Span, originFor(Span));
    }

    const HirExpr* HirBuilder::createCastNode(HirCastKind CastKind, const HirExpr* Operand, TypeId ResultType, core::SourceId Source, core::SourceRange Span, HirOriginId Origin, TypeId TestedTargetType)
    {
        const bool IsUnaligned = Operand != nullptr && Operand->isUnalignedPacked();
        auto* Node = Arena.create<HirCastExpr>(HirExprKind::Cast, ResultType, PlaceCategory::Rvalue, IsUnaligned, Source, Span, Origin);
        Node->CastKind = CastKind;
        Node->Operand = Operand;
        Node->TestedTargetType = TestedTargetType;
        return Node;
    }

    const HirStmt* HirBuilder::createSetDropFlagNode(DropFlagId Flag, bool Value, core::SourceId Source, core::SourceRange Span, HirOriginId Origin)
    {
        auto* Node = Arena.create<HirSetDropFlagStmt>(HirStmtKind::SetDropFlag, Source, Span, Origin);
        Node->Flag = Flag;
        Node->Value = Value;
        return Node;
    }

    HirOriginId HirBuilder::originFor(core::SourceRange Span) const
    {
        return ResolveOrigin && Phase != DraftPhase::Deserializing ? ResolveOrigin(CurrentSource, Span, CurrentOrigin) : CurrentOrigin;
    }

    void HirBuilder::bindStatements(const HirStmt* Node, std::span<const HirStmt* const>& Slice, std::span<const HirStmt* const> Values)
    {
        Slice = Arena.copySlice(Values);
        StatementSlices[Node] = &Slice;
    }

    void HirBuilder::prependStatement(const HirStmt* Node, const HirStmt* Stmt)
    {
        const auto SliceIt = StatementSlices.find(Node);
        INK_PANIC_IF(SliceIt == StatementSlices.end(), "HirBuilder::prependStatement received a foreign, null, or already frozen statement node");
        auto [MutIt, Inserted] = MutatedStatements.try_emplace(Node);
        if (Inserted)
        {
            MutIt->second.Slice = SliceIt->second;
            MutIt->second.Values.assign(SliceIt->second->begin(), SliceIt->second->end());
            MutatedStatementOrder.push_back(Node);
        }
        auto& Pending = MutIt->second;
        Pending.Values.insert(Pending.Values.begin(), Stmt);
        *Pending.Slice = Pending.Values;
    }

    void HirBuilder::resetDraftState() noexcept
    {
        DraftStorage = HirFuncBody{};
        CurrentCoroutinePlan.reset();
        PendingReservations.clear();
        PendingSuspendPoints.clear();
        CurrentSource = core::SourceId{};
        CurrentOrigin = HirOriginId{};
        PendingSlots.clear();
        PendingDropFlags = 0U;
        PendingScopeActions.clear();
        PendingScopes.clear();
        DefinedDeserializedScopes.clear();
        StatementSlices.clear();
        MutatedStatements.clear();
        MutatedStatementOrder.clear();
        MutableAssignNodes.clear();
        PendingAssignOrder.clear();
        MutableReturnNodes.clear();
    }

    void HirBuilder::abandonDraft() noexcept
    {
        Phase = DraftPhase::Idle;
        resetDraftState();
    }

    std::span<const PartialMovePath> HirBuilder::deepCopyPartialMovePaths(std::span<const PartialMovePath> Paths)
    {
        const auto CopyPath = [this](const PartialMovePath& Path)
        {
            return PartialMovePath{Arena.copySlice(Path.Steps)};
        };
        return Arena.transformSlice(Paths, CopyPath);
    }

    std::span<const StmtTemporaryCleanup> HirBuilder::deepCopyStmtTemporaries(std::span<const StmtTemporaryCleanup> Temporaries)
    {
        const auto CopyTemporary = [this](StmtTemporaryCleanup Temp)
        {
            Temp.PartialMoveExclusions = deepCopyPartialMovePaths(Temp.PartialMoveExclusions);
            return Temp;
        };
        return Arena.transformSlice(Temporaries, CopyTemporary);
    }

    HirCleanupAction HirBuilder::deepCopyCleanupAction(const HirCleanupAction& Action)
    {
        HirCleanupAction Copy = Action;
        Copy.PartialMoveExclusions = deepCopyPartialMovePaths(Action.PartialMoveExclusions);
        return Copy;
    }

    AssignmentUpdate HirBuilder::deepCopyAssignmentUpdate(const AssignmentUpdate& Update)
    {
        INK_RETURN_IF(Update.Elements.empty(), Update);
        const auto CopyChild = [this](const AssignmentUpdate& Child)
        {
            return deepCopyAssignmentUpdate(Child);
        };
        AssignmentUpdate Copy = Update;
        Copy.Elements = Arena.transformSlice(Update.Elements, CopyChild);
        return Copy;
    }

    AssignmentPlan HirBuilder::deepCopyAssignmentPlan(const AssignmentPlan& Plan)
    {
        AssignmentPlan Copy = Plan;
        Copy.Update = deepCopyAssignmentUpdate(Plan.Update);
        return Copy;
    }

    ConstructPlan HirBuilder::deepCopyConstructPlan(const ConstructPlan& Plan)
    {
        ConstructPlan Copy = Plan;
        Copy.InitHooksToRun = Arena.copySlice(Plan.InitHooksToRun);
        return Copy;
    }

    SemFuncSig HirBuilder::deepCopyFuncSig(const SemFuncSig& Sig)
    {
        SemFuncSig Copy = Sig;
        Copy.Params = Arena.copySlice(Sig.Params);
        return Copy;
    }

    HirSuspendPoint HirBuilder::deepCopySuspendPoint(const HirSuspendPoint& Point)
    {
        HirSuspendPoint Copy;
        Copy.IsReachable = Point.IsReachable;
        Copy.LiveSlots = Arena.copySlice(Point.LiveSlots);
        Copy.LiveFlags = Arena.copySlice(Point.LiveFlags);
        Copy.SavedPlaces = Arena.copySlice(Point.SavedPlaces);
        Copy.PendingArgs = Arena.copySlice(Point.PendingArgs);
        const auto CopyCleanup = [this](HirSuspendCleanup Cleanup)
        {
            Cleanup.Value.PartialMoveExclusions = deepCopyPartialMovePaths(Cleanup.Value.PartialMoveExclusions);
            Cleanup.Part.Steps = Arena.copySlice(Cleanup.Part.Steps);
            return Cleanup;
        };
        Copy.Cleanup = Arena.transformSlice(Point.Cleanup, CopyCleanup);
        return Copy;
    }

    void HirBuilder::beginDraft(const HirFunctionHeader& Header, DraftPhase NewPhase)
    {
        INK_PANIC_IF(Phase == DraftPhase::FlowPatching, "HirBuilder::beginDraft called while a MutableHirFuncBody is still active");
        if (Phase != DraftPhase::Idle)
        {
            abandonDraft();
        }
        ++BuildSerial;
        Phase = NewPhase;
        DraftStorage = HirFuncBody{};
        static_cast<HirFunctionHeader&>(DraftStorage) = Header;
        DraftStorage.Signature = deepCopyFuncSig(Header.Signature);
        setCurrentSource(Header.Source, Header.Origin);
    }

    CleanupScopeId HirBuilder::beginFunction(const HirFunctionHeader& Header, std::optional<HirCoroutineInfo> Coroutine)
    {
        beginDraft(Header, DraftPhase::Building);
        if (Coroutine.has_value())
        {
            HirCoroutinePlan Plan;
            static_cast<HirCoroutineInfo&>(Plan) = *Coroutine;
            CurrentCoroutinePlan = Plan;
        }
        DraftStorage.ParamCleanupScope = pushCleanupScope(CleanupScopeId{}, CleanupScopeFlags::None);
        const TypeId LogicalResultType = Coroutine.has_value() ? Coroutine->BodyResultType : Header.Signature.ReturnType;
        if (LogicalResultType.valid())
        {
            const SemTypeKind ResultKind = Types.get(LogicalResultType).Kind;
            if (ResultKind != SemTypeKind::Void && ResultKind != SemTypeKind::Error)
            {
                const LocalSlotId Id{static_cast<std::uint32_t>(PendingSlots.size())};
                HirLocalSlot Slot;
                Slot.Id = Id;
                Slot.Kind = LocalSlotKind::SretTarget;
                Slot.Name = core::NAME_None;
                Slot.Type = LogicalResultType;
                Slot.IsMutable = true;
                Slot.IsReferenceBinding = false;
                Slot.Source = Header.Source;
                Slot.Span = Header.Span;
                Slot.Origin = Header.Origin;
                PendingSlots.push_back(Slot);
            }
        }
        return DraftStorage.ParamCleanupScope;
    }

    void HirBuilder::setHandleCtor(ResolvedMethodRef Ctor)
    {
        requireBuildingPhase();
        INK_PANIC_IF(!CurrentCoroutinePlan.has_value(), "HirBuilder::setHandleCtor requires an active coroutine draft");
        CurrentCoroutinePlan->HandleCtor = Ctor;
    }

    bool HirBuilder::beginDeserializedFunction(const HirFunctionHeader& Header, std::uint32_t ScopeCount, CleanupScopeId ParamCleanupScope)
    {
        INK_PANIC_IF(Phase == DraftPhase::FlowPatching, "HirBuilder::beginDeserializedFunction called while a MutableHirFuncBody is still active");
        INK_RETURN_IF(ScopeCount == 0U || !ParamCleanupScope.valid() || ParamCleanupScope.Index >= ScopeCount, false);
        beginDraft(Header, DraftPhase::Deserializing);
        DraftStorage.ParamCleanupScope = ParamCleanupScope;
        DefinedDeserializedScopes.assign(ScopeCount, false);
        for (std::uint32_t Index = 0; Index < ScopeCount; ++Index)
        {
            PendingScopeActions.emplace_back();
            HirCleanupScopeMeta ScopeEntry;
            ScopeEntry.Id = CleanupScopeId{Index};
            PendingScopes.push_back(ScopeEntry);
        }
        return true;
    }

    void HirBuilder::defineDeserializedCleanupScope(CleanupScopeId Scope, CleanupScopeId Parent, CleanupScopeFlags Flags, std::span<const HirCleanupAction> Actions)
    {
        requireDeserializingPhase();
        INK_PANIC_IF(!hasCleanupScope(Scope), "HirBuilder::defineDeserializedCleanupScope received out-of-range CleanupScopeId");
        DefinedDeserializedScopes[Scope.Index] = true;
        HirCleanupScopeMeta& Entry = PendingScopes[Scope.Index];
        Entry.Parent = Parent;
        Entry.IsLoopBodyScope = hasCleanupScopeFlag(Flags, CleanupScopeFlags::LoopBody);
        Entry.IsDeferBoundary = hasCleanupScopeFlag(Flags, CleanupScopeFlags::DeferBoundary);
        auto& ActionVec = PendingScopeActions[Scope.Index];
        ActionVec.clear();
        ActionVec.reserve(Actions.size());
        for (const HirCleanupAction& Action : Actions)
        {
            ActionVec.push_back(deepCopyCleanupAction(Action));
        }
    }

    void HirBuilder::setCurrentSource(core::SourceId Source, HirOriginId Origin) noexcept
    {
        CurrentSource = Source;
        CurrentOrigin = Origin;
    }

    core::SourceId HirBuilder::currentSource() const noexcept
    {
        return CurrentSource;
    }

    HirOriginId HirBuilder::currentOrigin() const noexcept
    {
        return CurrentOrigin;
    }

    LocalSlotId HirBuilder::allocateSlot(const HirSlotDesc& Desc)
    {
        requireBuildOrDeserializePhase();
        const LocalSlotId Id{static_cast<std::uint32_t>(PendingSlots.size())};
        HirLocalSlot Slot;
        Slot.Id = Id;
        Slot.Kind = Desc.Kind;
        Slot.Name = Desc.Name;
        Slot.Type = Desc.Type;
        Slot.IsMutable = Desc.Mutability == Qualifier::Mut;
        Slot.IsReferenceBinding = Desc.BindingKind == SlotBindingKind::Reference;
        Slot.Source = CurrentSource;
        Slot.OuterComptimeVarKey = Desc.OuterComptimeVarKey;
        Slot.AllowLintMask = Desc.AllowLintMask;
        Slot.DeclarationScope = Desc.DeclarationScope;
        Slot.Span = Desc.Span;
        Slot.Origin = originFor(Desc.Span);
        PendingSlots.push_back(Slot);
        return Id;
    }

    DropFlagId HirBuilder::allocateDropFlagForSlotImpl(LocalSlotId Slot)
    {
        INK_PANIC_IF(!Slot.valid() || Slot.Index >= PendingSlots.size(), "HirBuilder::allocateDropFlagForSlot received out-of-range LocalSlotId");
        HirLocalSlot& Entry = PendingSlots[Slot.Index];
        if (!Entry.DropFlag.valid())
        {
            Entry.DropFlag = DropFlagId{PendingDropFlags++};
        }
        return Entry.DropFlag;
    }

    DropFlagId HirBuilder::allocateStandaloneDropFlagImpl()
    {
        return DropFlagId{PendingDropFlags++};
    }

    DropFlagId HirBuilder::allocateDropFlagForSlot(LocalSlotId Slot)
    {
        requireBuildingPhase();
        return allocateDropFlagForSlotImpl(Slot);
    }

    DropFlagId HirBuilder::allocateStandaloneDropFlag()
    {
        requireBuildingPhase();
        return allocateStandaloneDropFlagImpl();
    }

    void HirBuilder::setDeserializedDropFlagCount(std::uint32_t Count) noexcept
    {
        requireDeserializingPhase();
        PendingDropFlags = Count;
    }

    void HirBuilder::bindDeserializedSlotDropFlag(LocalSlotId Slot, DropFlagId Flag) noexcept
    {
        requireDeserializingPhase();
        INK_PANIC_IF(!Slot.valid() || Slot.Index >= PendingSlots.size(), "HirBuilder::bindDeserializedSlotDropFlag received out-of-range LocalSlotId");
        INK_PANIC_IF(Flag.valid() && Flag.Index >= PendingDropFlags, "HirBuilder::bindDeserializedSlotDropFlag received out-of-range DropFlagId");
        PendingSlots[Slot.Index].DropFlag = Flag;
    }

    CleanupScopeId HirBuilder::pushCleanupScope(CleanupScopeId Parent, CleanupScopeFlags Flags)
    {
        requireBuildingPhase();
        // beginFunction creates the only root. Every later parent precedes its child.
        INK_PANIC_IF(!PendingScopes.empty() && !hasCleanupScope(Parent), "HirBuilder::pushCleanupScope requires an existing parent");
        const CleanupScopeId Id{static_cast<std::uint32_t>(PendingScopes.size())};
        PendingScopeActions.emplace_back();
        HirCleanupScopeMeta Entry;
        Entry.Id = Id;
        Entry.Parent = Parent;
        Entry.IsLoopBodyScope = hasCleanupScopeFlag(Flags, CleanupScopeFlags::LoopBody);
        Entry.IsDeferBoundary = hasCleanupScopeFlag(Flags, CleanupScopeFlags::DeferBoundary);
        PendingScopes.push_back(Entry);
        return Id;
    }

    std::uint32_t HirBuilder::registerCleanupActionImpl(CleanupScopeId Scope, const HirCleanupAction& Action)
    {
        INK_PANIC_IF(!Scope.valid() || Scope.Index >= PendingScopeActions.size(), "HirBuilder::registerCleanupAction received out-of-range CleanupScopeId");
        auto& Actions = PendingScopeActions[Scope.Index];
        const auto Index = static_cast<std::uint32_t>(Actions.size());
        Actions.push_back(deepCopyCleanupAction(Action));
        return Index;
    }

    void HirBuilder::replaceCleanupActionImpl(CleanupScopeId Scope, std::uint32_t ActionIndex, const HirCleanupAction& Action)
    {
        INK_PANIC_IF(!Scope.valid() || Scope.Index >= PendingScopeActions.size() || ActionIndex >= PendingScopeActions[Scope.Index].size(), "HirBuilder::replaceCleanupAction received out-of-range scope or action index");
        PendingScopeActions[Scope.Index][ActionIndex] = deepCopyCleanupAction(Action);
    }

    std::uint32_t HirBuilder::registerCleanupAction(CleanupScopeId Scope, const HirCleanupAction& Action)
    {
        requireBuildingPhase();
        return registerCleanupActionImpl(Scope, Action);
    }

    void HirBuilder::replaceCleanupAction(CleanupScopeId Scope, std::uint32_t ActionIndex, const HirCleanupAction& Action)
    {
        requireBuildingPhase();
        replaceCleanupActionImpl(Scope, ActionIndex, Action);
    }

    const HirExpr* HirBuilder::buildConstVal(ConstValId Value, TypeId Type, PlaceCategory Category, core::SourceRange Span)
    {
        auto* Node = createExpr<HirExprKind::ConstVal>(Type, Span, Category);
        Node->Value = Value;
        return Node;
    }

    const HirExpr* HirBuilder::buildSlotRef(LocalSlotId Slot, TypeId Type, PlaceCategory Category, core::SourceRange Span)
    {
        auto* Node = createExpr<HirExprKind::SlotRef>(Type, Span, Category);
        Node->Slot = Slot;
        return Node;
    }

    const HirExpr* HirBuilder::buildGlobalRef(DefId GlobalDef, const MonomorphKey* HostInstance, TypeId Type, PlaceCategory Category, core::SourceRange Span)
    {
        auto* Node = createExpr<HirExprKind::GlobalRef>(Type, Span, Category);
        Node->GlobalDef = GlobalDef;
        Node->HostInstance = HostInstance;
        return Node;
    }

    const HirExpr* HirBuilder::buildFuncRef(DefId FuncDef, const MonomorphKey* InstanceKey, TypeId Type, core::SourceRange Span)
    {
        auto* Node = createExpr<HirExprKind::FuncRef>(Type, Span);
        Node->FuncDef = FuncDef;
        Node->InstanceKey = InstanceKey;
        return Node;
    }

    const HirExpr* HirBuilder::buildFieldAccess(const HirExpr* Base, std::uint32_t FieldIndex, TypeId FieldType, PlaceCategory Category, PackedAccess Access, core::SourceRange Span)
    {
        auto* Node = createExpr<HirExprKind::FieldAccess>(FieldType, Span, Category, Access);
        Node->Base = Base;
        Node->FieldIndex = FieldIndex;
        return Node;
    }

    const HirExpr* HirBuilder::buildTupleElement(const HirExpr* Base, std::uint32_t ElementIndex, TypeId ElementType, PlaceCategory Category, PackedAccess Access, core::SourceRange Span)
    {
        auto* Node = createExpr<HirExprKind::TupleElement>(ElementType, Span, Category, Access);
        Node->Base = Base;
        Node->ElementIndex = ElementIndex;
        return Node;
    }

    const HirExpr* HirBuilder::buildArrayOrSliceIndex(const HirExpr* Base, const HirExpr* IndexExpr, TypeId ElementType, PlaceCategory Category, BoundsCheckMode BoundsCheck, PackedAccess Access, core::SourceRange Span)
    {
        auto* Node = createExpr<HirExprKind::ArrayOrSliceIndex>(ElementType, Span, Category, Access);
        Node->Base = Base;
        Node->IndexExpr = IndexExpr;
        Node->Unchecked = BoundsCheck == BoundsCheckMode::Unchecked;
        return Node;
    }

    const HirExpr* HirBuilder::buildSliceRange(const HirExpr* Base, const HirExpr* StartExpr, const HirExpr* EndExpr, bool Inclusive, TypeId SliceType, core::SourceRange Span)
    {
        auto* Node = createExpr<HirExprKind::SliceRange>(SliceType, Span);
        Node->Base = Base;
        Node->StartExpr = StartExpr;
        Node->EndExpr = EndExpr;
        Node->Inclusive = Inclusive;
        return Node;
    }

    const HirExpr* HirBuilder::buildDeref(const HirExpr* PtrExpr, TypeId PointeeType, PlaceCategory Category, core::SourceRange Span)
    {
        auto* Node = createExpr<HirExprKind::Deref>(PointeeType, Span, Category);
        Node->PtrExpr = PtrExpr;
        return Node;
    }

    const HirExpr* HirBuilder::buildBindRef(const HirExpr* TargetPlace, Qualifier Qual, TypeId RefType, core::SourceRange Span)
    {
        auto* Node = createExpr<HirExprKind::BindRef>(RefType, Span);
        Node->TargetPlace = TargetPlace;
        Node->IsConstRef = Qual == Qualifier::Const;
        return Node;
    }

    const HirExpr* HirBuilder::buildAddressOf(const HirExpr* PlaceExpr, TypeId PtrType, core::SourceRange Span, bool IsDirectUnionFieldAddr)
    {
        auto* Node = createExpr<HirExprKind::AddressOf>(PtrType, Span);
        Node->PlaceExpr = PlaceExpr;
        Node->IsDirectUnionFieldAddr = IsDirectUnionFieldAddr;
        return Node;
    }

    const HirExpr* HirBuilder::buildMoveSlot(LocalSlotId Slot, TypeId Type, core::SourceRange Span, std::span<const PartialMoveStep> PartialMovePath)
    {
        auto* Node = createExpr<HirExprKind::MoveSlot>(Type, Span);
        Node->Slot = Slot;
        Node->PartialMovePath = Arena.copySlice(PartialMovePath);
        return Node;
    }

    const HirExpr* HirBuilder::buildUnaryArith(HirUnaryOpKind Op, const HirExpr* Operand, TypeId ResultType, core::SourceRange Span)
    {
        auto* Node = createExpr<HirExprKind::UnaryArith>(ResultType, Span);
        Node->Op = Op;
        Node->Operand = Operand;
        return Node;
    }

    const HirExpr* HirBuilder::buildBinaryArith(HirBinaryOpKind Op, const HirExpr* Lhs, const HirExpr* Rhs, TypeId ResultType, core::SourceRange Span)
    {
        auto* Node = createExpr<HirExprKind::BinaryArith>(ResultType, Span);
        Node->Op = Op;
        Node->Lhs = Lhs;
        Node->Rhs = Rhs;
        return Node;
    }

    const HirExpr* HirBuilder::buildShortCircuitLogical(HirLogicalOpKind Op, const HirExpr* Lhs, const HirExpr* Rhs, core::SourceRange Span)
    {
        auto* Node = createExpr<HirExprKind::ShortCircuitLogical>(Types.builtinBool(), Span);
        Node->Op = Op;
        Node->Lhs = Lhs;
        Node->Rhs = Rhs;
        return Node;
    }

    const HirExpr* HirBuilder::buildCast(HirCastKind CastKind, const HirExpr* Operand, TypeId ResultType, core::SourceRange Span, TypeId TestedTargetType)
    {
        requireBuildOrDeserializePhase();
        return createCastNode(CastKind, Operand, ResultType, CurrentSource, Span, originFor(Span), TestedTargetType);
    }

    const HirExpr* HirBuilder::buildCheckCast(const HirExpr* Operand, TypeId TargetType, core::SourceRange Span)
    {
        auto* Node = createExpr<HirExprKind::CheckCast>(TargetType, Span);
        Node->Operand = Operand;
        return Node;
    }

    // The two maps partition the evaluation slots. The target signature is only available to the caller and lowering.
    bool invertArgumentMapping(std::span<const std::uint32_t> ParamToEval, std::span<std::uint32_t> EvalToParam) noexcept
    {
        INK_RETURN_IF(!ParamToEval.empty() && ParamToEval.size() != EvalToParam.size(), false);
        std::ranges::fill(EvalToParam, UINT32_MAX);
        for (std::size_t Param = 0; Param < EvalToParam.size(); ++Param)
        {
            const auto Eval = ParamToEval.empty() ? Param : ParamToEval[Param];
            INK_RETURN_IF(Eval >= EvalToParam.size() || EvalToParam[Eval] != UINT32_MAX, false);
            EvalToParam[Eval] = static_cast<std::uint32_t>(Param);
        }
        return true;
    }

    static bool hasValidCallMapping(const HirCallPayload& Call)
    {
        const auto Count = Call.OrderedEvalArgs.size();
        INK_RETURN_IF(Call.ParamToEvalOrderMap.size() > Count || Call.VariadicEvalIndices.size() != Count - Call.ParamToEvalOrderMap.size(), false);
        std::vector<bool> Used(Count);
        for (const auto Indices : {Call.ParamToEvalOrderMap, Call.VariadicEvalIndices})
        {
            for (const auto Index : Indices)
            {
                INK_RETURN_IF(Index >= Count || Used[Index] || !Call.OrderedEvalArgs[Index], false);
                Used[Index] = true;
            }
        }
        return true;
    }

    const HirExpr* HirBuilder::buildCall(const HirCallDesc& Descriptor)
    {
        requireBuildOrDeserializePhase();
        if (!hasValidCallMapping(Descriptor))
        {
            INK_RETURN_IF(Phase == DraftPhase::Deserializing, nullptr);
            INK_PANIC("HirBuilder::buildCall requires a complete, disjoint argument mapping");
        }
        auto* Node = Arena.create<HirCallExpr>(Descriptor, CurrentSource, originFor(Descriptor.Span));
        Node->OrderedEvalArgs = Arena.copySlice(Descriptor.OrderedEvalArgs);
        Node->ParamToEvalOrderMap = Arena.copySlice(Descriptor.ParamToEvalOrderMap);
        Node->VariadicEvalIndices = Arena.copySlice(Descriptor.VariadicEvalIndices);
        return Node;
    }

    void HirBuilder::registerReservation(const HirReservation& Reservation)
    {
        requireBuildingPhase();
        INK_PANIC_IF(!CurrentCoroutinePlan.has_value(), "HirBuilder::registerReservation requires an active coroutine draft");
        PendingReservations.push_back(Reservation);
    }

    const HirAwaitExpr* HirBuilder::buildAwait(const HirExpr* Operand, LocalSlotId TaskSlot, TypeId ResultType, PlaceCategory Category, core::SourceRange Span)
    {
        requireBuildingPhase();
        INK_PANIC_IF(!CurrentCoroutinePlan.has_value(), "HirBuilder::buildAwait requires an active coroutine draft");
        const auto SuspendId = static_cast<std::uint32_t>(PendingSuspendPoints.size());
        PendingSuspendPoints.emplace_back(std::nullopt);
        auto* Node = Arena.create<HirAwaitExpr>(HirExprKind::Await, ResultType, Category, false, CurrentSource, Span, originFor(Span));
        Node->Operand = Operand;
        Node->TaskSlot = TaskSlot;
        Node->SuspendId = SuspendId;
        return Node;
    }

    const HirGeneratorNextExpr* HirBuilder::buildGeneratorNext(LocalSlotId SelfSlot, ResolvedMethodRef TaskCtor, ResolvedMethodRef EmptyCtor, ResolvedMethodRef ValueCtor, TypeId ResultType, core::SourceRange Span)
    {
        requireBuildingPhase();
        auto* Node = createExpr<HirExprKind::GeneratorNext>(ResultType, Span);
        Node->SelfSlot = SelfSlot;
        Node->TaskCtor = TaskCtor;
        Node->EmptyCtor = EmptyCtor;
        Node->ValueCtor = ValueCtor;
        return Node;
    }

    const HirExpr* HirBuilder::buildConstruct(const ConstructPlan& Plan, HirDestination Destination, std::span<const HirExpr* const> OrderedEvalArgs, std::span<const std::uint32_t> ParamToEvalOrderMap, core::SourceRange Span, ConstructArrayMode ArrayMode, std::span<const HirArrayProjection> ArrayProjections)
    {
        if (Plan.InitKind == ConstructInitKind::ArrayElementsOrRepeat)
        {
            const auto& Array = Types.get(Plan.ConstructedType);
            INK_PANIC_IF(Array.Kind != SemTypeKind::Array || !ParamToEvalOrderMap.empty(), "array construction requires an array and source-order operands");
            if (ArrayMode != ConstructArrayMode::Elements)
            {
                INK_PANIC_IF(OrderedEvalArgs.size() != 1U || !OrderedEvalArgs.front() || !ArrayProjections.empty(), "array repeat and element-default construction require a single source");
            }
            else
            {
                INK_PANIC_IF(!ArrayProjections.empty() && ArrayProjections.size() != OrderedEvalArgs.size(), "array projections must identify every evaluated source");
                std::uint64_t Offset = 0;
                for (std::size_t I = 0; I < OrderedEvalArgs.size(); ++I)
                {
                    const auto* Value = OrderedEvalArgs[I];
                    const auto Part = ArrayProjections.empty() ? HirArrayProjection{Offset} : ArrayProjections[I];
                    INK_PANIC_IF(!Value || Part.FirstElement != Offset || Part.Length > Array.ArrayCount - Offset, "invalid array projection interval");
                    if (Part.IsSpread)
                    {
                        const auto& Source = Types.get(Value->type());
                        INK_PANIC_IF(Source.Kind != SemTypeKind::Array || Source.ArrayCount != Part.Length, "an array spread must cover the source array");
                    }
                    else
                    {
                        INK_PANIC_IF(Part.Length != 1U || Part.ElementCast, "an array item must produce exactly one converted element");
                    }
                    Offset += Part.Length;
                }
                INK_PANIC_IF(Offset != Array.ArrayCount, "array construction must initialize all elements");
            }
        }
        else
        {
            INK_PANIC_IF(!ArrayProjections.empty() || ArrayMode != ConstructArrayMode::Elements, "non-array construction cannot carry array projections");
        }
        auto* Node = createExpr<HirExprKind::Construct>(Plan.ConstructedType, Span);
        Node->Plan = deepCopyConstructPlan(Plan);
        Node->Destination = Destination;
        Node->ArrayMode = ArrayMode;
        Node->ArrayProjections = Arena.copySlice(ArrayProjections);
        Node->OrderedEvalArgs = Arena.copySlice(OrderedEvalArgs);
        Node->ParamToEvalOrderMap = Arena.copySlice(ParamToEvalOrderMap);
        return Node;
    }

    const HirExpr* HirBuilder::buildHeapNew(const ConstructPlan& Plan, std::span<const HirExpr* const> OrderedEvalArgs, std::span<const std::uint32_t> ParamToEvalOrderMap, TypeId PtrType, core::SourceRange Span)
    {
        auto* Node = createExpr<HirExprKind::HeapNew>(PtrType, Span);
        Node->Plan = deepCopyConstructPlan(Plan);
        Node->OrderedEvalArgs = Arena.copySlice(OrderedEvalArgs);
        Node->ParamToEvalOrderMap = Arena.copySlice(ParamToEvalOrderMap);
        return Node;
    }

    const HirExpr* HirBuilder::buildPlacementNew(const ConstructPlan& Plan, const HirExpr* PlacementAddr, std::span<const HirExpr* const> OrderedEvalArgs, std::span<const std::uint32_t> ParamToEvalOrderMap, TypeId PtrType, core::SourceRange Span, bool IsDirectUnionFieldAddr)
    {
        auto* Node = createExpr<HirExprKind::PlacementNew>(PtrType, Span);
        Node->Plan = deepCopyConstructPlan(Plan);
        Node->PlacementAddress = PlacementAddr;
        Node->IsDirectUnionFieldAddr = IsDirectUnionFieldAddr;
        Node->OrderedEvalArgs = Arena.copySlice(OrderedEvalArgs);
        Node->ParamToEvalOrderMap = Arena.copySlice(ParamToEvalOrderMap);
        return Node;
    }

    const HirExpr* HirBuilder::buildHeapDelete(const HirExpr* PtrExpr, core::SourceRange Span)
    {
        auto* Node = createExpr<HirExprKind::HeapDelete>(Types.builtinVoid(), Span);
        Node->PtrExpr = PtrExpr;
        return Node;
    }

    const HirExpr* HirBuilder::buildMovePlace(const HirExpr* PlaceExpr, TypeId ValueType, core::SourceRange Span)
    {
        auto* Node = createExpr<HirExprKind::MovePlace>(ValueType, Span);
        Node->PlaceExpr = PlaceExpr;
        return Node;
    }

    const HirExpr* HirBuilder::buildExplicitDeinit(const HirExpr* PlaceExpr, core::SourceRange Span)
    {
        auto* Node = createExpr<HirExprKind::ExplicitDeinit>(Types.builtinVoid(), Span);
        Node->PlaceExpr = PlaceExpr;
        return Node;
    }

    const HirExpr* HirBuilder::buildMakeClosure(TypeId ClosureType, HirDestination Destination, std::span<const HirExpr* const> CaptureInits, core::SourceRange Span)
    {
        auto* Node = createExpr<HirExprKind::MakeClosure>(ClosureType, Span);
        Node->Destination = Destination;
        Node->CaptureInits = Arena.copySlice(CaptureInits);
        return Node;
    }

    const HirExpr* HirBuilder::buildDynamicReflectQuery(DynamicReflectQueryKind QueryKind, const HirExpr* Operand, TypeId ResultType, core::SourceRange Span)
    {
        auto* Node = createExpr<HirExprKind::DynamicReflectQuery>(ResultType, Span);
        Node->QueryKind = QueryKind;
        Node->Operand = Operand;
        return Node;
    }

    const HirExpr* HirBuilder::buildEvalQuote(core::CodeSlotKind SlotKind, std::uint32_t QuoteTemplateId, std::span<const HirQuoteArg> OrderedArgs, TypeId ResultType, core::SourceRange Span)
    {
        auto* Node = createExpr<HirExprKind::EvalQuote>(ResultType, Span);
        Node->SlotKind = SlotKind;
        Node->QuoteTemplateId = QuoteTemplateId;
        Node->OrderedArgs = Arena.copySlice(OrderedArgs);
        return Node;
    }

    const HirExpr* HirBuilder::buildConstructMetaType(const HirConstructMetaTypeDesc& Descriptor)
    {
        auto* Node = createExpr<HirExprKind::ConstructMetaType>(Types.builtinMetaType(), Descriptor.Span);
        Node->ConstructKind = Descriptor.ConstructKind;
        Node->Qual = Descriptor.Qual;
        Node->IsCVariadic = Descriptor.IsCVariadic;
        Node->TemplateDef = Descriptor.TemplateDef;
        Node->ParentMetaTypeExpr = Descriptor.ParentMetaTypeExpr;
        Node->FuncAbi = Descriptor.FuncAbi;
        Node->FuncSpelling = Descriptor.FuncSpelling;
        Node->TypeOrValueOperands = Arena.copySlice(Descriptor.Operands);
        Node->ParamIndexMap = Arena.copySlice(Descriptor.ParamIndexMap);
        return Node;
    }

    const HirExpr* HirBuilder::buildMetaTypeIs(const HirExpr* LhsTypeExpr, const HirExpr* RhsTypeExpr, core::SourceRange Span)
    {
        auto* Node = createExpr<HirExprKind::MetaTypeIs>(Types.builtinBool(), Span);
        Node->LhsTypeExpr = LhsTypeExpr;
        Node->RhsTypeExpr = RhsTypeExpr;
        return Node;
    }

    const HirExpr* HirBuilder::buildComptimeTypeQuery(ComptimeTypeQueryKind QueryKind, const HirExpr* TypeExpr, TypeId ResultType, std::uint32_t QueryingModuleIndex, std::optional<std::uint32_t> TemplateDefModuleIndex, core::SourceRange Span)
    {
        auto* Node = createExpr<HirExprKind::ComptimeTypeQuery>(ResultType, Span);
        Node->QueryKind = QueryKind;
        Node->TypeExpr = TypeExpr;
        Node->QueryingModuleIndex = QueryingModuleIndex;
        Node->TemplateDefModuleIndex = TemplateDefModuleIndex;
        return Node;
    }

    const HirExpr* HirBuilder::buildCompileDiag(bool IsWarning, const HirExpr* MessageExpr, core::SourceRange Span)
    {
        auto* Node = createExpr<HirExprKind::CompileDiag>(Types.builtinVoid(), Span);
        Node->IsWarning = IsWarning;
        Node->MessageExpr = MessageExpr;
        return Node;
    }

    const HirExpr* HirBuilder::buildConditional(const HirExpr* Cond, const HirExpr* ThenExpr, const HirExpr* ElseExpr, TypeId ResultType, PlaceCategory Category, PackedAccess Access, core::SourceRange Span)
    {
        auto* Node = createExpr<HirExprKind::Conditional>(ResultType, Span, Category, Access);
        Node->Cond = Cond;
        Node->ThenExpr = ThenExpr;
        Node->ElseExpr = ElseExpr;
        return Node;
    }

    const HirExpr* HirBuilder::buildStmtExpr(const HirBlockStmt* Block, const HirExpr* ResultExpr, core::SourceRange Span)
    {
        requireBuildOrDeserializePhase();
        const TypeId ResultType = ResultExpr != nullptr ? ResultExpr->type() : Types.builtinVoid();
        const PlaceCategory Category = ResultExpr != nullptr ? ResultExpr->category() : PlaceCategory::Rvalue;
        const bool IsUnaligned = ResultExpr != nullptr && ResultExpr->isUnalignedPacked();
        auto* Node = Arena.create<HirStmtExpr>(HirExprKind::StmtExpr, ResultType, Category, IsUnaligned, CurrentSource, Span, originFor(Span));
        Node->Block = Block;
        Node->ResultExpr = ResultExpr;
        return Node;
    }

    const HirExpr* HirBuilder::buildTrap(HirTrapKind TrapKind, TypeId ResultType, core::SourceRange Span)
    {
        auto* Node = createExpr<HirExprKind::Trap>(ResultType, Span);
        Node->TrapKind = TrapKind;
        return Node;
    }

    const HirBlockStmt* HirBuilder::buildBlock(CleanupScopeId Scope, std::span<const HirStmt* const> Statements, core::SourceRange Span, std::uint32_t BreakTargetId)
    {
        auto* Node = createStmt<HirStmtKind::Block>(Span);
        Node->Scope = Scope;
        Node->BreakTargetId = BreakTargetId;
        bindStatements(Node, Node->Statements, Statements);
        return Node;
    }

    const HirStmt* HirBuilder::buildSlotInit(LocalSlotId Slot, const HirExpr* InitValue, std::span<const StmtTemporaryCleanup> StmtTemporaries, core::SourceRange Span, bool RetainDirectBorrow)
    {
        auto* Node = createStmt<HirStmtKind::SlotInit>(Span);
        Node->Slot = Slot;
        Node->InitValue = InitValue;
        Node->RetainDirectBorrow = RetainDirectBorrow;
        Node->StmtTemporaries = deepCopyStmtTemporaries(StmtTemporaries);
        return Node;
    }

    const HirStmt* HirBuilder::buildAssign(AssignmentMode Mode, const HirExpr* Target, const HirExpr* Value, TypeId OriginalSourceType, const AssignmentPlan& Plan, std::span<const StmtTemporaryCleanup> StmtTemporaries, core::SourceRange Span, std::optional<HirBinaryOpKind> CompoundOp, PlaceCategory OriginalSourceCategory, bool BorrowsOwnedSubobject)
    {
        requireBuildOrDeserializePhase();
        INK_PANIC_IF(Phase == DraftPhase::Deserializing && Mode == AssignmentMode::Undetermined, "HirBuilder::buildAssign forbids AssignmentMode::Undetermined during deserialization");
        auto* Node = Arena.create<HirAssignStmt>(HirStmtKind::Assign, CurrentSource, Span, originFor(Span));
        Node->Mode = Mode;
        Node->Target = Target;
        Node->Value = Value;
        Node->OriginalSourceType = OriginalSourceType;
        Node->BorrowsOwnedSubobject = BorrowsOwnedSubobject;
        Node->Plan = deepCopyAssignmentPlan(Plan);
        Node->CompoundOp = CompoundOp;
        Node->OriginalSourceCategory = OriginalSourceCategory;
        Node->StmtTemporaries = deepCopyStmtTemporaries(StmtTemporaries);
        MutableAssignNodes[Node] = Node;
        if (Phase != DraftPhase::Deserializing)
        {
            PendingAssignOrder.push_back(Node);
        }
        return Node;
    }

    const HirStmt* HirBuilder::buildExprStmt(const HirExpr* Expr, std::span<const StmtTemporaryCleanup> StmtTemporaries, core::SourceRange Span)
    {
        auto* Node = createStmt<HirStmtKind::Expr>(Span);
        Node->Expr = Expr;
        Node->StmtTemporaries = deepCopyStmtTemporaries(StmtTemporaries);
        return Node;
    }

    const HirStmt* HirBuilder::buildSetDropFlag(DropFlagId Flag, bool Value, core::SourceRange Span)
    {
        requireBuildOrDeserializePhase();
        return createSetDropFlagNode(Flag, Value, CurrentSource, Span, originFor(Span));
    }

    const HirStmt* HirBuilder::buildIf(const HirExpr* Cond, std::span<const StmtTemporaryCleanup> CondTemporaries, const HirBlockStmt* ThenBlock, const HirBlockStmt* ElseBlock, core::SourceRange Span)
    {
        auto* Node = createStmt<HirStmtKind::If>(Span);
        Node->Cond = Cond;
        Node->CondTemporaries = deepCopyStmtTemporaries(CondTemporaries);
        Node->ThenBlock = ThenBlock;
        Node->ElseBlock = ElseBlock;
        return Node;
    }

    const HirStmt* HirBuilder::buildSwitch(CleanupScopeId InitScope, std::span<const HirStmt* const> InitStmts, CleanupScopeId ScrutineeScope, const HirExpr* Scrutinee, SwitchDomainKind Domain, SwitchExhaustiveness Exhaustiveness, std::span<const HirSwitchArm> Arms, const HirBlockStmt* DefaultBlock, std::uint32_t SwitchTargetId, core::SourceRange Span)
    {
        auto* Node = createStmt<HirStmtKind::Switch>(Span);
        Node->InitScope = InitScope;
        Node->ScrutineeScope = ScrutineeScope;
        Node->Scrutinee = Scrutinee;
        Node->IsStringSwitch = Domain == SwitchDomainKind::String;
        Node->CasesCoverFullDomain = Exhaustiveness == SwitchExhaustiveness::FullDomain;
        const auto CopyArm = [this](HirSwitchArm Arm)
        {
            Arm.Patterns = Arena.copySlice(Arm.Patterns);
            return Arm;
        };
        Node->Arms = Arena.transformSlice(Arms, CopyArm);
        Node->DefaultBlock = DefaultBlock;
        Node->SwitchTargetId = SwitchTargetId;
        bindStatements(Node, Node->InitStmts, InitStmts);
        return Node;
    }

    const HirStmt* HirBuilder::buildWhile(CleanupScopeId OuterScope, const HirExpr* Cond, std::span<const StmtTemporaryCleanup> CondTemporaries, bool CondIsLiteralTrue, const HirBlockStmt* BodyBlock, std::uint32_t LoopId, core::SourceRange Span)
    {
        auto* Node = createStmt<HirStmtKind::While>(Span);
        Node->OuterScope = OuterScope;
        Node->Cond = Cond;
        Node->CondTemporaries = deepCopyStmtTemporaries(CondTemporaries);
        Node->CondIsLiteralTrue = CondIsLiteralTrue;
        Node->BodyBlock = BodyBlock;
        Node->LoopTargetId = LoopId;
        return Node;
    }

    const HirStmt* HirBuilder::buildDoWhile(CleanupScopeId OuterScope, const HirBlockStmt* BodyBlock, const HirExpr* Cond, std::span<const StmtTemporaryCleanup> CondTemporaries, bool CondIsLiteralTrue, std::uint32_t LoopId, core::SourceRange Span)
    {
        auto* Node = createStmt<HirStmtKind::DoWhile>(Span);
        Node->OuterScope = OuterScope;
        Node->BodyBlock = BodyBlock;
        Node->Cond = Cond;
        Node->CondTemporaries = deepCopyStmtTemporaries(CondTemporaries);
        Node->CondIsLiteralTrue = CondIsLiteralTrue;
        Node->LoopTargetId = LoopId;
        return Node;
    }

    const HirStmt* HirBuilder::buildForClassic(CleanupScopeId InitScope, std::span<const HirStmt* const> InitStmts, const HirExpr* Cond, std::span<const StmtTemporaryCleanup> CondTemporaries, bool CondIsLiteralTrue, const HirBlockStmt* BodyBlock, const HirBlockStmt* StepBlock, std::uint32_t LoopId, core::SourceRange Span)
    {
        auto* Node = createStmt<HirStmtKind::ForClassic>(Span);
        Node->InitScope = InitScope;
        Node->Cond = Cond;
        Node->CondTemporaries = deepCopyStmtTemporaries(CondTemporaries);
        Node->CondIsLiteralTrue = CondIsLiteralTrue;
        Node->BodyBlock = BodyBlock;
        Node->StepBlock = StepBlock;
        Node->LoopTargetId = LoopId;
        bindStatements(Node, Node->InitStmts, InitStmts);
        return Node;
    }

    const HirYieldStmt* HirBuilder::buildYield(const HirExpr* Value, std::span<const StmtTemporaryCleanup> StmtTemporaries, core::SourceRange Span)
    {
        requireBuildingPhase();
        INK_PANIC_IF(!CurrentCoroutinePlan.has_value(), "HirBuilder::buildYield requires an active coroutine draft");
        const auto SuspendId = static_cast<std::uint32_t>(PendingSuspendPoints.size());
        PendingSuspendPoints.emplace_back(std::nullopt);
        auto* Node = Arena.create<HirYieldStmt>(HirStmtKind::Yield, CurrentSource, Span, originFor(Span));
        Node->Value = Value;
        Node->SuspendId = SuspendId;
        Node->StmtTemporaries = deepCopyStmtTemporaries(StmtTemporaries);
        return Node;
    }

    const HirStmt* HirBuilder::buildReturn(CleanupScopeId FromScope, const HirExpr* Value, std::span<const StmtTemporaryCleanup> StmtTemporaries, core::SourceRange Span, ReturnTransferKind TransferKind, ResolvedMethodRef CopyCtor)
    {
        auto* Node = createStmt<HirStmtKind::Return>(Span);
        Node->FromScope = FromScope;
        Node->Value = Value;
        Node->TransferKind = TransferKind;
        Node->CopyCtorMethod = CopyCtor;
        Node->StmtTemporaries = deepCopyStmtTemporaries(StmtTemporaries);
        MutableReturnNodes[Node] = Node;
        return Node;
    }

    const HirStmt* HirBuilder::buildJump(JumpKind Kind, CleanupScopeId FromScope, CleanupScopeId TargetScope, std::uint32_t TargetLoopOrSwitchId, core::SourceRange Span)
    {
        requireBuildOrDeserializePhase();
        const HirStmtKind StmtKind = Kind == JumpKind::Continue ? HirStmtKind::Continue : HirStmtKind::Break;
        auto* Node = Arena.create<HirJumpStmt>(StmtKind, CurrentSource, Span, originFor(Span));
        Node->FromScope = FromScope;
        Node->TargetScope = TargetScope;
        Node->TargetLoopOrSwitchId = TargetLoopOrSwitchId;
        return Node;
    }

    const HirStmt* HirBuilder::buildDeferReg(CleanupScopeId Scope, std::uint32_t ActionIndex, core::SourceRange Span)
    {
        auto* Node = createStmt<HirStmtKind::DeferReg>(Span);
        Node->Scope = Scope;
        Node->ActionIndex = ActionIndex;
        return Node;
    }

    const HirStmt* HirBuilder::buildRollbackClassVptr(LocalSlotId SelfSlot, TypeId TargetBaseClass, core::SourceRange Span)
    {
        auto* Node = createStmt<HirStmtKind::RollbackClassVptr>(Span);
        Node->SelfSlot = SelfSlot;
        Node->TargetBaseClass = TargetBaseClass;
        return Node;
    }

    const HirStmt* HirBuilder::buildUnreachable(core::SourceRange Span)
    {
        return createStmt<HirStmtKind::Unreachable>(Span);
    }

    bool HirBuilder::ownsMutableNodes(const HirBlockStmt* RootBlock) const
    {
        // Arena and numeric scope identities may be shared by unrelated drafts. Check a patchable
        // node before reading any of its slices, which might still refer to another builder's storage.
        std::vector<std::variant<const HirStmt*, const HirExpr*>> Pending;
        std::unordered_set<const void*> Seen;
        auto Enqueue = [&](const auto& Node)
        {
            if (Seen.insert(&Node).second)
            {
                Pending.emplace_back(&Node);
            }
        };
        if (Phase == DraftPhase::FlowPatching)
        {
            // Only prepended statements, cleanup actions and coroutine records can add edges after sealing.
            for (const auto* Node : MutatedStatementOrder)
            {
                Enqueue(*Node);
            }
        }
        else
        {
            Enqueue(*RootBlock);
        }
        for (const auto& Actions : PendingScopeActions)
        {
            for (const auto& Action : Actions)
            {
                if (Action.DeferBody)
                {
                    Enqueue(*Action.DeferBody);
                }
            }
        }
        for (const auto& Reservation : PendingReservations)
        {
            if (Reservation.Owner)
            {
                Enqueue(*Reservation.Owner);
            }
        }
        for (const auto& Point : PendingSuspendPoints)
        {
            if (Point)
            {
                for (const auto* Place : Point->SavedPlaces)
                {
                    if (Place)
                    {
                        Enqueue(*Place);
                    }
                }
            }
        }
        // Check every use before deduplicating the node. A shared next node
        // cannot be smuggled into an argument via its legal return edge.
        const HirStmt* Parent = nullptr;
        auto VisitExpr = [&](const HirExpr& Child)
        {
            if (const auto* Adapter = dynCast<HirGeneratorNextExpr>(&Child))
            {
                INK_PANIC_IF(!Parent || Parent->kind() != HirStmtKind::Return || CurrentCoroutinePlan || !validGeneratorNext(*Adapter, DraftStorage, PendingSlots, Types), "invalid asynchronous generator next adapter");
            }
            Enqueue(Child);
        };
        while (!Pending.empty())
        {
            const auto Next = Pending.back();
            Pending.pop_back();
            if (const auto* Expr = std::get_if<const HirExpr*>(&Next))
            {
                Parent = nullptr;
                forEachChild(**Expr, VisitExpr, Enqueue);
                continue;
            }
            const auto* Stmt = std::get<const HirStmt*>(Next);
            switch (Stmt->kind())
            {
            case HirStmtKind::Block:
            case HirStmtKind::ForClassic:
            case HirStmtKind::Switch:
                INK_RETURN_IF(!StatementSlices.contains(Stmt), false);
                break;
            case HirStmtKind::Assign:
                INK_RETURN_IF(!MutableAssignNodes.contains(cast<HirAssignStmt>(Stmt)), false);
                break;
            case HirStmtKind::Return:
                INK_RETURN_IF(!MutableReturnNodes.contains(cast<HirReturnStmt>(Stmt)), false);
                break;
            default:
                break;
            }
            Parent = Stmt;
            forEachChild(*Stmt, VisitExpr, Enqueue);
        }
        return true;
    }

    MutableHirFuncBody HirBuilder::sealBeforeFlow(const HirBlockStmt* RootBlock)
    {
        INK_PANIC_IF(Phase != DraftPhase::Building || RootBlock == nullptr, "HirBuilder::sealBeforeFlow requires an active Building draft and non-null RootBlock");
        INK_PANIC_IF(!ownsMutableNodes(RootBlock), "HirBuilder::sealBeforeFlow received a foreign mutable node");
        DraftStorage.RootBlock = RootBlock;
        Phase = DraftPhase::FlowPatching;
        return MutableHirFuncBody(*this, BuildSerial);
    }

    const HirFuncBody* HirBuilder::finalizeAfterFlow(MutableHirFuncBody&& MutableBody)
    {
        INK_PANIC_IF(!MutableBody.isValid() || MutableBody.Builder != this, "HirBuilder::finalizeAfterFlow received an invalid, moved-from, or expired MutableHirFuncBody");
        INK_PANIC_IF(!ownsMutableNodes(DraftStorage.RootBlock), "HirBuilder::finalizeAfterFlow received a foreign mutable node during flow patching");

        // Revoke write permission on the handle before freezing and releasing mutable draft indices.
        MutableBody.BuildSerial = 0U;
        MutableBody.Builder = nullptr;
        return freezeDraft();
    }

    const HirFuncBody* HirBuilder::finishDeserializedFunction(const HirBlockStmt* RootBlock)
    {
        requireDeserializingPhase();
        if (!RootBlock || !ownsMutableNodes(RootBlock))
        {
            abandonDraft();
            return nullptr;
        }
        DraftStorage.RootBlock = RootBlock;
        return freezeDraft();
    }

    const HirFuncBody* HirBuilder::freezeDraft()
    {
        const bool WasDeserializing = Phase == DraftPhase::Deserializing;
        Phase = DraftPhase::Idle;
        INK_PANIC_IF(DraftStorage.RootBlock == nullptr || !hasCleanupScope(DraftStorage.ParamCleanupScope) || !hasCleanupScope(DraftStorage.RootBlock->Scope), "HirBuilder::freezeDraft detected malformed function body invariants");
        INK_PANIC_IF(PendingScopes[DraftStorage.ParamCleanupScope.Index].Parent.valid(), "HirBuilder::freezeDraft detected non-root ParamCleanupScope");
        INK_PANIC_IF(PendingScopes[DraftStorage.RootBlock->Scope.Index].Parent != DraftStorage.ParamCleanupScope, "HirBuilder::freezeDraft requires the root block directly below ParamCleanupScope");
        INK_PANIC_IF(CurrentCoroutinePlan && !CurrentCoroutinePlan->HandleCtor.valid(), "HirBuilder::freezeDraft requires a coroutine handle constructor");
        if (WasDeserializing)
        {
            INK_PANIC_IF(DefinedDeserializedScopes.size() != PendingScopes.size(), "HirBuilder::freezeDraft detected deserialized scope count mismatch");
            // Restored scopes may refer forward. A chain must reach the parameter
            // scope or join a previously checked chain, never revisit its own mark.
            const auto Count = PendingScopes.size();
            std::vector<std::size_t> SeenFrom(Count, Count);
            for (std::size_t Index = 0; Index < Count; ++Index)
            {
                INK_PANIC_IF(!DefinedDeserializedScopes[Index], "HirBuilder::freezeDraft detected undefined deserialized cleanup scope");
                std::size_t Cursor = Index;
                while (Cursor != DraftStorage.ParamCleanupScope.Index && SeenFrom[Cursor] == Count)
                {
                    SeenFrom[Cursor] = Index;
                    const auto Parent = PendingScopes[Cursor].Parent;
                    INK_PANIC_IF(!hasCleanupScope(Parent), "HirBuilder::freezeDraft detected an invalid deserialized cleanup scope parent");
                    Cursor = Parent.Index;
                }
                INK_PANIC_IF(SeenFrom[Cursor] == Index, "HirBuilder::freezeDraft detected a cyclic cleanup scope parent chain");
            }
        }
        for (const HirLocalSlot& Slot : PendingSlots)
        {
            INK_PANIC_IF(Slot.DropFlag.valid() && Slot.DropFlag.Index >= PendingDropFlags, "HirBuilder::freezeDraft detected out-of-range slot DropFlag");
        }
        for (const HirAssignStmt* Assign : PendingAssignOrder)
        {
            INK_PANIC_IF(Assign != nullptr && Assign->Mode == AssignmentMode::Undetermined, "HirBuilder::freezeDraft detected unpatched AssignmentMode::Undetermined");
        }
        for (const HirStmt* Node : MutatedStatementOrder)
        {
            auto& Pending = MutatedStatements[Node];
            *Pending.Slice = Arena.copySlice<const HirStmt*>(Pending.Values);
        }

        HirFuncBody* FinalBody = Arena.create<HirFuncBody>(DraftStorage);

        const auto FrozenSlots = Arena.allocateArray<HirLocalSlot>(PendingSlots.size());
        std::ranges::copy(PendingSlots, FrozenSlots.begin());
        FinalBody->LocalSlots = FrozenSlots;
        FinalBody->DropFlagCount = PendingDropFlags;

        const auto FrozenScopes = Arena.allocateArray<HirCleanupScope>(PendingScopes.size());
        for (std::size_t Index = 0; Index < PendingScopes.size(); ++Index)
        {
            HirCleanupScope ScopeCopy;
            static_cast<HirCleanupScopeMeta&>(ScopeCopy) = PendingScopes[Index];
            ScopeCopy.Actions = Arena.copySlice<HirCleanupAction>(PendingScopeActions[Index]);
            FrozenScopes[Index] = ScopeCopy;
        }
        FinalBody->CleanupScopes = FrozenScopes;

        if (CurrentCoroutinePlan.has_value())
        {
            auto* FrozenPlan = Arena.create<HirCoroutinePlan>(*CurrentCoroutinePlan);
            FrozenPlan->Reservations = Arena.copySlice<HirReservation>(PendingReservations);
            const auto Points = Arena.allocateArray<HirSuspendPoint>(PendingSuspendPoints.size());
            for (std::size_t Index = 0; Index < PendingSuspendPoints.size(); ++Index)
            {
                INK_PANIC_IF(!PendingSuspendPoints[Index].has_value(), "Coroutine suspend point was not populated before HirBuilder::finalizeAfterFlow");
                Points[Index] = *PendingSuspendPoints[Index];
            }
            FrozenPlan->SuspendPoints = Points;
            FinalBody->CoroutinePlan = FrozenPlan;
            INK_PANIC_IF(!verifyCoroutinePlan(*FinalBody, Types), "HirBuilder::freezeDraft detected inconsistent coroutine graph, reservations or cleanup dependencies");
        }

        FinalBody->IsFinalized = true;
        resetDraftState();
        return FinalBody;
    }
} // namespace ink::hir
