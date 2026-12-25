#include "ink/hir/hir_builder.h"

#include "ink/core/support/core_define.h"

#include <utility>

namespace ink::hir
{
    MutableHirFuncBody::MutableHirFuncBody(HirBuilder& Owner, HirFuncBody& Draft, std::uint64_t Serial) noexcept
        : BuildSerial(Serial),
          Builder(&Owner),
          DraftBody(&Draft)
    {
    }

    MutableHirFuncBody::MutableHirFuncBody(MutableHirFuncBody&& Other) noexcept
        : BuildSerial(Other.BuildSerial),
          Builder(Other.Builder),
          DraftBody(Other.DraftBody)
    {
        Other.BuildSerial = 0U;
        Other.Builder = nullptr;
        Other.DraftBody = nullptr;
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
        return Builder != nullptr && DraftBody != nullptr && Builder->Phase == HirBuilder::DraftPhase::FlowPatching && Builder->Draft == DraftBody && Builder->BuildSerial == BuildSerial;
    }

    void MutableHirFuncBody::verifyActive() const noexcept
    {
        if (!isValid())
        {
            INK_PANIC("Attempted to access an invalid, moved-from, or finalized MutableHirFuncBody");
        }
    }

    const HirFunctionHeader& MutableHirFuncBody::header() const noexcept
    {
        verifyActive();
        return *DraftBody;
    }

    CleanupScopeId MutableHirFuncBody::paramCleanupScope() const noexcept
    {
        verifyActive();
        return DraftBody->ParamCleanupScope;
    }

    const HirBlockStmt* MutableHirFuncBody::rootBlock() const noexcept
    {
        verifyActive();
        return DraftBody->RootBlock;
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
        if (!Slot.valid() || Slot.Index >= Builder->PendingSlots.size())
        {
            INK_PANIC("MutableHirFuncBody::slot received out-of-range LocalSlotId");
        }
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
        if (!Scope.valid() || Scope.Index >= Builder->PendingScopes.size())
        {
            INK_PANIC("MutableHirFuncBody::scope received out-of-range CleanupScopeId");
        }
        return Builder->PendingScopes[Scope.Index];
    }

    std::span<const HirCleanupAction> MutableHirFuncBody::scopeActions(CleanupScopeId Scope) const noexcept
    {
        verifyActive();
        if (!Scope.valid() || Scope.Index >= Builder->PendingScopeActions.size())
        {
            INK_PANIC("MutableHirFuncBody::scopeActions received out-of-range CleanupScopeId");
        }
        return Builder->PendingScopeActions[Scope.Index];
    }

    DropFlagId MutableHirFuncBody::allocateDropFlagForSlot(LocalSlotId Slot)
    {
        verifyActive();
        const DropFlagId Flag = Builder->allocateDropFlagForSlotImpl(Slot);
        DraftBody->DropFlagCount = Builder->PendingDropFlags;
        return Flag;
    }

    DropFlagId MutableHirFuncBody::allocateStandaloneDropFlag()
    {
        verifyActive();
        const DropFlagId Flag = Builder->allocateStandaloneDropFlagImpl();
        DraftBody->DropFlagCount = Builder->PendingDropFlags;
        return Flag;
    }

    void MutableHirFuncBody::registerCleanupAction(CleanupScopeId Scope, const HirCleanupAction& Action)
    {
        verifyActive();
        Builder->registerCleanupActionImpl(Scope, Action);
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
        if (Found == Builder->MutableAssignNodes.end())
        {
            INK_PANIC("MutableHirFuncBody::patchAssignStmt received a foreign or already frozen HirAssignStmt");
        }
        Found->second->Mode = Mode;
        Found->second->Plan = Builder->deepCopyAssignmentPlan(Plan);
        if (StmtTemporaries.data() != Found->second->StmtTemporaries.data() || StmtTemporaries.size() != Found->second->StmtTemporaries.size())
        {
            Found->second->StmtTemporaries = Builder->deepCopyStmtTemporaries(StmtTemporaries);
        }
    }

    void MutableHirFuncBody::setSuspendPoint(std::uint32_t SuspendId, const HirSuspendPoint& Point)
    {
        verifyActive();
        if (!Builder->CurrentCoroutinePlan.has_value() || SuspendId >= Builder->PendingSuspendPoints.size())
        {
            INK_PANIC("MutableHirFuncBody::setSuspendPoint received invalid coroutine state or out-of-range SuspendId");
        }
        Builder->PendingSuspendPoints[SuspendId] = Builder->deepCopySuspendPoint(Point);
    }

    void MutableHirFuncBody::patchReturnTransfer(const HirReturnStmt* ReturnStmt, ReturnTransferKind TransferKind, ResolvedMethodRef CopyCtor)
    {
        verifyActive();
        const auto Found = Builder->MutableReturnNodes.find(ReturnStmt);
        if (Found == Builder->MutableReturnNodes.end())
        {
            INK_PANIC("MutableHirFuncBody::patchReturnTransfer received a foreign or already frozen HirReturnStmt");
        }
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
        if (Phase == DraftPhase::FlowPatching)
        {
            INK_PANIC("HirBuilder destroyed while a MutableHirFuncBody is still active");
        }
    }

    void HirBuilder::requireBuildOrDeserializePhase() const noexcept
    {
        if (Phase != DraftPhase::Building && Phase != DraftPhase::Deserializing)
        {
            INK_PANIC("HirBuilder build operation requires an active Building or Deserializing draft");
        }
    }

    void HirBuilder::requireBuildingPhase() const noexcept
    {
        if (Phase != DraftPhase::Building)
        {
            INK_PANIC("HirBuilder operation requires an active Building draft");
        }
    }

    void HirBuilder::requireDeserializingPhase() const noexcept
    {
        if (Phase != DraftPhase::Deserializing)
        {
            INK_PANIC("HirBuilder deserialization operation requires an active Deserializing draft");
        }
    }

    void HirBuilder::requireActiveMutatePhase() const noexcept
    {
        if (Phase != DraftPhase::Building && Phase != DraftPhase::FlowPatching && Phase != DraftPhase::Deserializing)
        {
            INK_PANIC("HirBuilder mutation requires an active draft");
        }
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
        if (Phase == DraftPhase::Deserializing)
        {
            Slice = Arena.copySlice(Values);
            return;
        }
        auto& Pending = StatementLists[Node];
        Pending.Slice = &Slice;
        Pending.Values.assign(Values.begin(), Values.end());
        Slice = Pending.Values;
    }

    void HirBuilder::prependStatement(const HirStmt* Node, const HirStmt* Stmt)
    {
        const auto Found = StatementLists.find(Node);
        if (Found == StatementLists.end())
        {
            INK_PANIC("HirBuilder::prependStatement received a foreign, null, or already frozen statement node");
        }
        auto& Pending = Found->second;
        Pending.Values.insert(Pending.Values.begin(), Stmt);
        *Pending.Slice = Pending.Values;
    }

    void HirBuilder::resetDraftState() noexcept
    {
        Draft = nullptr;
        DraftStorage = HirFuncBody{};
        PendingSignatureParams.clear();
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
        StatementLists.clear();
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
        if (Paths.empty())
        {
            return {};
        }
        const auto Copied = Arena.allocateArray<PartialMovePath>(Paths.size());
        for (std::size_t Index = 0; Index < Paths.size(); ++Index)
        {
            Copied[Index] = PartialMovePath{Arena.copySlice(Paths[Index].Steps)};
        }
        return Copied;
    }

    std::span<const StmtTemporaryCleanup> HirBuilder::deepCopyStmtTemporaries(std::span<const StmtTemporaryCleanup> Temporaries)
    {
        if (Temporaries.empty())
        {
            return {};
        }
        const auto Copied = Arena.allocateArray<StmtTemporaryCleanup>(Temporaries.size());
        for (std::size_t Index = 0; Index < Temporaries.size(); ++Index)
        {
            const StmtTemporaryCleanup& Temp = Temporaries[Index];
            Copied[Index] = StmtTemporaryCleanup{Temp.Slot, Temp.ConditionFlag, deepCopyPartialMovePaths(Temp.PartialMoveExclusions)};
        }
        return Copied;
    }

    HirCleanupAction HirBuilder::deepCopyCleanupAction(const HirCleanupAction& Action)
    {
        HirCleanupAction Copy = Action;
        Copy.PartialMoveExclusions = deepCopyPartialMovePaths(Action.PartialMoveExclusions);
        return Copy;
    }

    AssignmentUpdate HirBuilder::deepCopyAssignmentUpdate(const AssignmentUpdate& Update)
    {
        AssignmentUpdate Copy = Update;
        if (!Update.Elements.empty())
        {
            const auto ChildUpdates = Arena.allocateArray<AssignmentUpdate>(Update.Elements.size());
            for (std::size_t Index = 0; Index < Update.Elements.size(); ++Index)
            {
                ChildUpdates[Index] = deepCopyAssignmentUpdate(Update.Elements[Index]);
            }
            Copy.Elements = ChildUpdates;
        }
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
        if (!Point.Cleanup.empty())
        {
            const auto Cleanups = Arena.allocateArray<HirSuspendCleanup>(Point.Cleanup.size());
            for (std::size_t Index = 0; Index < Point.Cleanup.size(); ++Index)
            {
                HirSuspendCleanup Cloned = Point.Cleanup[Index];
                Cloned.Value.PartialMoveExclusions = deepCopyPartialMovePaths(Point.Cleanup[Index].Value.PartialMoveExclusions);
                Cloned.Part.Steps = Arena.copySlice(Point.Cleanup[Index].Part.Steps);
                Cleanups[Index] = Cloned;
            }
            Copy.Cleanup = Cleanups;
        }
        return Copy;
    }

    void HirBuilder::beginDraft(const HirFunctionHeader& Header, DraftPhase NewPhase)
    {
        if (Phase == DraftPhase::FlowPatching)
        {
            INK_PANIC("HirBuilder::beginDraft called while a MutableHirFuncBody is still active");
        }
        if (Phase != DraftPhase::Idle)
        {
            abandonDraft();
        }
        ++BuildSerial;
        Phase = NewPhase;
        DraftStorage = HirFuncBody{};
        Draft = &DraftStorage;
        static_cast<HirFunctionHeader&>(*Draft) = Header;
        PendingSignatureParams.assign(Header.Signature.Params.begin(), Header.Signature.Params.end());
        Draft->Signature.Params = PendingSignatureParams;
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
        Draft->ParamCleanupScope = pushCleanupScope(CleanupScopeId{}, CleanupScopeFlags::None);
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
        return Draft->ParamCleanupScope;
    }

    void HirBuilder::setHandleCtor(ResolvedMethodRef Ctor)
    {
        requireBuildingPhase();
        if (!CurrentCoroutinePlan.has_value())
        {
            INK_PANIC("HirBuilder::setHandleCtor requires an active coroutine draft");
        }
        CurrentCoroutinePlan->HandleCtor = Ctor;
    }

    bool HirBuilder::beginDeserializedFunction(const HirFunctionHeader& Header, std::uint32_t ScopeCount, CleanupScopeId ParamCleanupScope)
    {
        if (ScopeCount == 0U || !ParamCleanupScope.valid() || ParamCleanupScope.Index >= ScopeCount)
        {
            return false;
        }
        beginDraft(Header, DraftPhase::Deserializing);
        Draft->ParamCleanupScope = ParamCleanupScope;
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
        if (!Scope.valid() || Scope.Index >= PendingScopes.size())
        {
            INK_PANIC("HirBuilder::defineDeserializedCleanupScope received out-of-range CleanupScopeId");
        }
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

    LocalSlotId HirBuilder::allocateSlot(LocalSlotKind Kind, core::Name Name, TypeId Type, Qualifier Mutability, SlotBindingKind BindingKind, core::SourceRange Span, std::uint64_t OuterComptimeVarKey, CleanupScopeId DeclarationScope, std::uint64_t AllowLintMask)
    {
        requireBuildOrDeserializePhase();
        const LocalSlotId Id{static_cast<std::uint32_t>(PendingSlots.size())};
        HirLocalSlot Slot;
        Slot.Id = Id;
        Slot.Kind = Kind;
        Slot.Name = Name;
        Slot.Type = Type;
        Slot.IsMutable = Mutability == Qualifier::Mut;
        Slot.IsReferenceBinding = BindingKind == SlotBindingKind::Reference;
        Slot.Source = CurrentSource;
        Slot.OuterComptimeVarKey = OuterComptimeVarKey;
        Slot.AllowLintMask = AllowLintMask;
        Slot.DeclarationScope = DeclarationScope;
        Slot.Span = Span;
        Slot.Origin = originFor(Span);
        PendingSlots.push_back(Slot);
        return Id;
    }

    DropFlagId HirBuilder::allocateDropFlagForSlotImpl(LocalSlotId Slot)
    {
        if (!Slot.valid() || Slot.Index >= PendingSlots.size())
        {
            INK_PANIC("HirBuilder::allocateDropFlagForSlot received out-of-range LocalSlotId");
        }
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
        if (!Slot.valid() || Slot.Index >= PendingSlots.size())
        {
            INK_PANIC("HirBuilder::bindDeserializedSlotDropFlag received out-of-range LocalSlotId");
        }
        if (Flag.valid() && Flag.Index >= PendingDropFlags)
        {
            INK_PANIC("HirBuilder::bindDeserializedSlotDropFlag received out-of-range DropFlagId");
        }
        PendingSlots[Slot.Index].DropFlag = Flag;
    }

    CleanupScopeId HirBuilder::pushCleanupScope(CleanupScopeId Parent, CleanupScopeFlags Flags)
    {
        requireBuildingPhase();
        if (Parent.valid() && Parent.Index >= PendingScopes.size())
        {
            INK_PANIC("HirBuilder::pushCleanupScope received out-of-range parent CleanupScopeId");
        }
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

    void HirBuilder::registerCleanupActionImpl(CleanupScopeId Scope, const HirCleanupAction& Action)
    {
        if (!Scope.valid() || Scope.Index >= PendingScopeActions.size())
        {
            INK_PANIC("HirBuilder::registerCleanupAction received out-of-range CleanupScopeId");
        }
        PendingScopeActions[Scope.Index].push_back(deepCopyCleanupAction(Action));
    }

    void HirBuilder::replaceCleanupActionImpl(CleanupScopeId Scope, std::uint32_t ActionIndex, const HirCleanupAction& Action)
    {
        if (!Scope.valid() || Scope.Index >= PendingScopeActions.size() || ActionIndex >= PendingScopeActions[Scope.Index].size())
        {
            INK_PANIC("HirBuilder::replaceCleanupAction received out-of-range scope or action index");
        }
        PendingScopeActions[Scope.Index][ActionIndex] = deepCopyCleanupAction(Action);
    }

    void HirBuilder::registerCleanupAction(CleanupScopeId Scope, const HirCleanupAction& Action)
    {
        requireBuildOrDeserializePhase();
        registerCleanupActionImpl(Scope, Action);
    }

    void HirBuilder::replaceCleanupAction(CleanupScopeId Scope, std::uint32_t ActionIndex, const HirCleanupAction& Action)
    {
        requireBuildOrDeserializePhase();
        replaceCleanupActionImpl(Scope, ActionIndex, Action);
    }

    std::uint32_t HirBuilder::scopeActionCount(CleanupScopeId Scope) const noexcept
    {
        requireActiveMutatePhase();
        if (!Scope.valid() || Scope.Index >= PendingScopeActions.size())
        {
            INK_PANIC("HirBuilder::scopeActionCount received out-of-range CleanupScopeId");
        }
        return static_cast<std::uint32_t>(PendingScopeActions[Scope.Index].size());
    }

    const HirExpr* HirBuilder::buildConstVal(ConstValId Value, TypeId Type, PlaceCategory Category, core::SourceRange Span)
    {
        requireBuildOrDeserializePhase();
        auto* Node = Arena.create<HirConstValExpr>(HirExprKind::ConstVal, Type, Category, false, CurrentSource, Span, originFor(Span));
        Node->Value = Value;
        return Node;
    }

    const HirExpr* HirBuilder::buildSlotRef(LocalSlotId Slot, TypeId Type, PlaceCategory Category, core::SourceRange Span)
    {
        requireBuildOrDeserializePhase();
        auto* Node = Arena.create<HirSlotRefExpr>(HirExprKind::SlotRef, Type, Category, false, CurrentSource, Span, originFor(Span));
        Node->Slot = Slot;
        return Node;
    }

    const HirExpr* HirBuilder::buildGlobalRef(DefId GlobalDef, const MonomorphKey* HostInstance, TypeId Type, PlaceCategory Category, core::SourceRange Span)
    {
        requireBuildOrDeserializePhase();
        auto* Node = Arena.create<HirGlobalRefExpr>(HirExprKind::GlobalRef, Type, Category, false, CurrentSource, Span, originFor(Span));
        Node->GlobalDef = GlobalDef;
        Node->HostInstance = HostInstance;
        return Node;
    }

    const HirExpr* HirBuilder::buildFuncRef(DefId FuncDef, const MonomorphKey* InstanceKey, TypeId Type, core::SourceRange Span)
    {
        requireBuildOrDeserializePhase();
        auto* Node = Arena.create<HirFuncRefExpr>(HirExprKind::FuncRef, Type, PlaceCategory::Rvalue, false, CurrentSource, Span, originFor(Span));
        Node->FuncDef = FuncDef;
        Node->InstanceKey = InstanceKey;
        return Node;
    }

    const HirExpr* HirBuilder::buildFieldAccess(const HirExpr* Base, std::uint32_t FieldIndex, TypeId FieldType, PlaceCategory Category, PackedAccess Access, core::SourceRange Span)
    {
        requireBuildOrDeserializePhase();
        const bool IsUnaligned = Access == PackedAccess::UnalignedPacked || (Base != nullptr && Base->isUnalignedPacked());
        auto* Node = Arena.create<HirFieldAccessExpr>(HirExprKind::FieldAccess, FieldType, Category, IsUnaligned, CurrentSource, Span, originFor(Span));
        Node->Base = Base;
        Node->FieldIndex = FieldIndex;
        return Node;
    }

    const HirExpr* HirBuilder::buildTupleElement(const HirExpr* Base, std::uint32_t ElementIndex, TypeId ElementType, PlaceCategory Category, PackedAccess Access, core::SourceRange Span)
    {
        requireBuildOrDeserializePhase();
        const bool IsUnaligned = Access == PackedAccess::UnalignedPacked || (Base != nullptr && Base->isUnalignedPacked());
        auto* Node = Arena.create<HirTupleElementExpr>(HirExprKind::TupleElement, ElementType, Category, IsUnaligned, CurrentSource, Span, originFor(Span));
        Node->Base = Base;
        Node->ElementIndex = ElementIndex;
        return Node;
    }

    const HirExpr* HirBuilder::buildArrayOrSliceIndex(const HirExpr* Base, const HirExpr* IndexExpr, TypeId ElementType, PlaceCategory Category, BoundsCheckMode BoundsCheck, PackedAccess Access, core::SourceRange Span)
    {
        requireBuildOrDeserializePhase();
        const bool IsUnaligned = Access == PackedAccess::UnalignedPacked || (Base != nullptr && Base->isUnalignedPacked());
        auto* Node = Arena.create<HirArrayOrSliceIndexExpr>(HirExprKind::ArrayOrSliceIndex, ElementType, Category, IsUnaligned, CurrentSource, Span, originFor(Span));
        Node->Base = Base;
        Node->IndexExpr = IndexExpr;
        Node->Unchecked = BoundsCheck == BoundsCheckMode::Unchecked;
        return Node;
    }

    const HirExpr* HirBuilder::buildSliceRange(const HirExpr* Base, const HirExpr* StartExpr, const HirExpr* EndExpr, bool Inclusive, TypeId SliceType, core::SourceRange Span)
    {
        requireBuildOrDeserializePhase();
        auto* Node = Arena.create<HirSliceRangeExpr>(HirExprKind::SliceRange, SliceType, PlaceCategory::Rvalue, false, CurrentSource, Span, originFor(Span));
        Node->Base = Base;
        Node->StartExpr = StartExpr;
        Node->EndExpr = EndExpr;
        Node->Inclusive = Inclusive;
        return Node;
    }

    const HirExpr* HirBuilder::buildDeref(const HirExpr* PtrExpr, TypeId PointeeType, PlaceCategory Category, core::SourceRange Span)
    {
        requireBuildOrDeserializePhase();
        auto* Node = Arena.create<HirDerefExpr>(HirExprKind::Deref, PointeeType, Category, false, CurrentSource, Span, originFor(Span));
        Node->PtrExpr = PtrExpr;
        return Node;
    }

    const HirExpr* HirBuilder::buildBindRef(const HirExpr* TargetPlace, Qualifier Qual, TypeId RefType, core::SourceRange Span)
    {
        requireBuildOrDeserializePhase();
        auto* Node = Arena.create<HirBindRefExpr>(HirExprKind::BindRef, RefType, PlaceCategory::Rvalue, false, CurrentSource, Span, originFor(Span));
        Node->TargetPlace = TargetPlace;
        Node->IsConstRef = Qual == Qualifier::Const;
        return Node;
    }

    const HirExpr* HirBuilder::buildAddressOf(const HirExpr* PlaceExpr, TypeId PtrType, core::SourceRange Span, bool IsDirectUnionFieldAddr)
    {
        requireBuildOrDeserializePhase();
        auto* Node = Arena.create<HirAddressOfExpr>(HirExprKind::AddressOf, PtrType, PlaceCategory::Rvalue, false, CurrentSource, Span, originFor(Span));
        Node->PlaceExpr = PlaceExpr;
        Node->IsDirectUnionFieldAddr = IsDirectUnionFieldAddr;
        return Node;
    }

    const HirExpr* HirBuilder::buildMoveSlot(LocalSlotId Slot, TypeId Type, core::SourceRange Span, std::span<const PartialMoveStep> PartialMovePath)
    {
        requireBuildOrDeserializePhase();
        auto* Node = Arena.create<HirMoveSlotExpr>(HirExprKind::MoveSlot, Type, PlaceCategory::Rvalue, false, CurrentSource, Span, originFor(Span));
        Node->Slot = Slot;
        Node->PartialMovePath = Arena.copySlice(PartialMovePath);
        return Node;
    }

    const HirExpr* HirBuilder::buildUnaryArith(HirUnaryOpKind Op, const HirExpr* Operand, TypeId ResultType, core::SourceRange Span)
    {
        requireBuildOrDeserializePhase();
        auto* Node = Arena.create<HirUnaryArithExpr>(HirExprKind::UnaryArith, ResultType, PlaceCategory::Rvalue, false, CurrentSource, Span, originFor(Span));
        Node->Op = Op;
        Node->Operand = Operand;
        return Node;
    }

    const HirExpr* HirBuilder::buildBinaryArith(HirBinaryOpKind Op, const HirExpr* Lhs, const HirExpr* Rhs, TypeId ResultType, core::SourceRange Span)
    {
        requireBuildOrDeserializePhase();
        auto* Node = Arena.create<HirBinaryArithExpr>(HirExprKind::BinaryArith, ResultType, PlaceCategory::Rvalue, false, CurrentSource, Span, originFor(Span));
        Node->Op = Op;
        Node->Lhs = Lhs;
        Node->Rhs = Rhs;
        return Node;
    }

    const HirExpr* HirBuilder::buildShortCircuitLogical(bool IsLogicalOr, const HirExpr* Lhs, const HirExpr* Rhs, core::SourceRange Span)
    {
        requireBuildOrDeserializePhase();
        auto* Node = Arena.create<HirShortCircuitLogicalExpr>(HirExprKind::ShortCircuitLogical, Types.builtinBool(), PlaceCategory::Rvalue, false, CurrentSource, Span, originFor(Span));
        Node->IsLogicalOr = IsLogicalOr;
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
        requireBuildOrDeserializePhase();
        auto* Node = Arena.create<HirCheckCastExpr>(HirExprKind::CheckCast, TargetType, PlaceCategory::Rvalue, false, CurrentSource, Span, originFor(Span));
        Node->Operand = Operand;
        Node->TargetType = TargetType;
        return Node;
    }

    const HirExpr* HirBuilder::buildCall(const HirCallDesc& Descriptor)
    {
        requireBuildOrDeserializePhase();
        auto* Node = Arena.create<HirCallExpr>(Descriptor, CurrentSource, originFor(Descriptor.Span));
        Node->OrderedEvalArgs = Arena.copySlice(Descriptor.OrderedEvalArgs);
        Node->ParamToEvalOrderMap = Arena.copySlice(Descriptor.ParamToEvalOrderMap);
        Node->VariadicEvalIndices = Arena.copySlice(Descriptor.VariadicEvalIndices);
        return Node;
    }

    void HirBuilder::registerReservation(const HirReservation& Reservation)
    {
        requireBuildingPhase();
        if (!CurrentCoroutinePlan.has_value())
        {
            INK_PANIC("HirBuilder::registerReservation requires an active coroutine draft");
        }
        PendingReservations.push_back(Reservation);
    }

    const HirAwaitExpr* HirBuilder::buildAwait(const HirExpr* Operand, LocalSlotId TaskSlot, TypeId ResultType, PlaceCategory Category, core::SourceRange Span)
    {
        requireBuildingPhase();
        if (!CurrentCoroutinePlan.has_value())
        {
            INK_PANIC("HirBuilder::buildAwait requires an active coroutine draft");
        }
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
        requireBuildOrDeserializePhase();
        auto* Node = Arena.create<HirGeneratorNextExpr>(HirExprKind::GeneratorNext, ResultType, PlaceCategory::Rvalue, false, CurrentSource, Span, originFor(Span));
        Node->SelfSlot = SelfSlot;
        Node->TaskCtor = TaskCtor;
        Node->EmptyCtor = EmptyCtor;
        Node->ValueCtor = ValueCtor;
        return Node;
    }

    const HirExpr* HirBuilder::buildConstruct(const ConstructPlan& Plan, HirDestination Destination, std::span<const HirExpr* const> OrderedEvalArgs, std::span<const std::uint32_t> ParamToEvalOrderMap, core::SourceRange Span, ConstructArrayMode ArrayMode)
    {
        requireBuildOrDeserializePhase();
        auto* Node = Arena.create<HirConstructExpr>(HirExprKind::Construct, Plan.ConstructedType, PlaceCategory::Rvalue, false, CurrentSource, Span, originFor(Span));
        Node->Plan = deepCopyConstructPlan(Plan);
        Node->Destination = Destination;
        Node->ArrayMode = ArrayMode;
        Node->OrderedEvalArgs = Arena.copySlice(OrderedEvalArgs);
        Node->ParamToEvalOrderMap = Arena.copySlice(ParamToEvalOrderMap);
        return Node;
    }

    const HirExpr* HirBuilder::buildHeapNew(const ConstructPlan& Plan, std::span<const HirExpr* const> OrderedEvalArgs, std::span<const std::uint32_t> ParamToEvalOrderMap, TypeId PtrType, core::SourceRange Span)
    {
        requireBuildOrDeserializePhase();
        auto* Node = Arena.create<HirHeapNewExpr>(HirExprKind::HeapNew, PtrType, PlaceCategory::Rvalue, false, CurrentSource, Span, originFor(Span));
        Node->Plan = deepCopyConstructPlan(Plan);
        Node->OrderedEvalArgs = Arena.copySlice(OrderedEvalArgs);
        Node->ParamToEvalOrderMap = Arena.copySlice(ParamToEvalOrderMap);
        return Node;
    }

    const HirExpr* HirBuilder::buildPlacementNew(const ConstructPlan& Plan, const HirExpr* PlacementAddr, std::span<const HirExpr* const> OrderedEvalArgs, std::span<const std::uint32_t> ParamToEvalOrderMap, TypeId PtrType, core::SourceRange Span, bool IsDirectUnionFieldAddr)
    {
        requireBuildOrDeserializePhase();
        auto* Node = Arena.create<HirPlacementNewExpr>(HirExprKind::PlacementNew, PtrType, PlaceCategory::Rvalue, false, CurrentSource, Span, originFor(Span));
        Node->Plan = deepCopyConstructPlan(Plan);
        Node->PlacementAddress = PlacementAddr;
        Node->IsDirectUnionFieldAddr = IsDirectUnionFieldAddr;
        Node->OrderedEvalArgs = Arena.copySlice(OrderedEvalArgs);
        Node->ParamToEvalOrderMap = Arena.copySlice(ParamToEvalOrderMap);
        return Node;
    }

    const HirExpr* HirBuilder::buildHeapDelete(const HirExpr* PtrExpr, core::SourceRange Span)
    {
        requireBuildOrDeserializePhase();
        auto* Node = Arena.create<HirHeapDeleteExpr>(HirExprKind::HeapDelete, Types.builtinVoid(), PlaceCategory::Rvalue, false, CurrentSource, Span, originFor(Span));
        Node->PtrExpr = PtrExpr;
        return Node;
    }

    const HirExpr* HirBuilder::buildMovePlace(const HirExpr* PlaceExpr, TypeId ValueType, core::SourceRange Span)
    {
        requireBuildOrDeserializePhase();
        auto* Node = Arena.create<HirMovePlaceExpr>(HirExprKind::MovePlace, ValueType, PlaceCategory::Rvalue, false, CurrentSource, Span, originFor(Span));
        Node->PlaceExpr = PlaceExpr;
        return Node;
    }

    const HirExpr* HirBuilder::buildExplicitDeinit(const HirExpr* PlaceExpr, core::SourceRange Span)
    {
        requireBuildOrDeserializePhase();
        auto* Node = Arena.create<HirExplicitDeinitExpr>(HirExprKind::ExplicitDeinit, Types.builtinVoid(), PlaceCategory::Rvalue, false, CurrentSource, Span, originFor(Span));
        Node->PlaceExpr = PlaceExpr;
        return Node;
    }

    const HirExpr* HirBuilder::buildMakeClosure(TypeId ClosureType, HirDestination Destination, std::span<const HirExpr* const> CaptureInits, core::SourceRange Span)
    {
        requireBuildOrDeserializePhase();
        auto* Node = Arena.create<HirMakeClosureExpr>(HirExprKind::MakeClosure, ClosureType, PlaceCategory::Rvalue, false, CurrentSource, Span, originFor(Span));
        Node->Destination = Destination;
        Node->CaptureInits = Arena.copySlice(CaptureInits);
        return Node;
    }

    const HirExpr* HirBuilder::buildDynamicReflectQuery(DynamicReflectQueryKind QueryKind, const HirExpr* Operand, TypeId ResultType, core::SourceRange Span)
    {
        requireBuildOrDeserializePhase();
        auto* Node = Arena.create<HirDynamicReflectQueryExpr>(HirExprKind::DynamicReflectQuery, ResultType, PlaceCategory::Rvalue, false, CurrentSource, Span, originFor(Span));
        Node->QueryKind = QueryKind;
        Node->Operand = Operand;
        return Node;
    }

    const HirExpr* HirBuilder::buildEvalQuote(frontend::ast::CodeSlotKind SlotKind, std::uint32_t QuoteTemplateId, std::span<const HirQuoteArg> OrderedArgs, TypeId ResultType, core::SourceRange Span)
    {
        requireBuildOrDeserializePhase();
        auto* Node = Arena.create<HirEvalQuoteExpr>(HirExprKind::EvalQuote, ResultType, PlaceCategory::Rvalue, false, CurrentSource, Span, originFor(Span));
        Node->SlotKind = SlotKind;
        Node->QuoteTemplateId = QuoteTemplateId;
        Node->OrderedArgs = Arena.copySlice(OrderedArgs);
        return Node;
    }

    const HirExpr* HirBuilder::buildConstructMetaType(const HirConstructMetaTypeDesc& Descriptor)
    {
        requireBuildOrDeserializePhase();
        auto* Node = Arena.create<HirConstructMetaTypeExpr>(HirExprKind::ConstructMetaType, Types.builtinMetaType(), PlaceCategory::Rvalue, false, CurrentSource, Descriptor.Span, originFor(Descriptor.Span));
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
        requireBuildOrDeserializePhase();
        auto* Node = Arena.create<HirMetaTypeIsExpr>(HirExprKind::MetaTypeIs, Types.builtinBool(), PlaceCategory::Rvalue, false, CurrentSource, Span, originFor(Span));
        Node->LhsTypeExpr = LhsTypeExpr;
        Node->RhsTypeExpr = RhsTypeExpr;
        return Node;
    }

    const HirExpr* HirBuilder::buildComptimeTypeQuery(ComptimeTypeQueryKind QueryKind, const HirExpr* TypeExpr, TypeId ResultType, std::uint32_t QueryingModuleIndex, std::optional<std::uint32_t> TemplateDefModuleIndex, core::SourceRange Span)
    {
        requireBuildOrDeserializePhase();
        auto* Node = Arena.create<HirComptimeTypeQueryExpr>(HirExprKind::ComptimeTypeQuery, ResultType, PlaceCategory::Rvalue, false, CurrentSource, Span, originFor(Span));
        Node->QueryKind = QueryKind;
        Node->TypeExpr = TypeExpr;
        Node->QueryingModuleIndex = QueryingModuleIndex;
        Node->TemplateDefModuleIndex = TemplateDefModuleIndex;
        return Node;
    }

    const HirExpr* HirBuilder::buildCompileDiag(bool IsWarning, const HirExpr* MessageExpr, core::SourceRange Span)
    {
        requireBuildOrDeserializePhase();
        auto* Node = Arena.create<HirCompileDiagExpr>(HirExprKind::CompileDiag, Types.builtinVoid(), PlaceCategory::Rvalue, false, CurrentSource, Span, originFor(Span));
        Node->IsWarning = IsWarning;
        Node->MessageExpr = MessageExpr;
        return Node;
    }

    const HirExpr* HirBuilder::buildConditional(const HirExpr* Cond, const HirExpr* ThenExpr, const HirExpr* ElseExpr, TypeId ResultType, PlaceCategory Category, bool IsUnalignedPacked, core::SourceRange Span)
    {
        requireBuildOrDeserializePhase();
        auto* Node = Arena.create<HirConditionalExpr>(HirExprKind::Conditional, ResultType, Category, IsUnalignedPacked, CurrentSource, Span, originFor(Span));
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
        requireBuildOrDeserializePhase();
        auto* Node = Arena.create<HirTrapExpr>(HirExprKind::Trap, ResultType, PlaceCategory::Rvalue, false, CurrentSource, Span, originFor(Span));
        Node->TrapKind = TrapKind;
        return Node;
    }

    const HirBlockStmt* HirBuilder::buildBlock(CleanupScopeId Scope, std::span<const HirStmt* const> Statements, core::SourceRange Span, std::uint32_t BreakTargetId)
    {
        requireBuildOrDeserializePhase();
        auto* Node = Arena.create<HirBlockStmt>(HirStmtKind::Block, CurrentSource, Span, originFor(Span));
        Node->Scope = Scope;
        Node->BreakTargetId = BreakTargetId;
        bindStatements(Node, Node->Statements, Statements);
        return Node;
    }

    const HirStmt* HirBuilder::buildSlotInit(LocalSlotId Slot, const HirExpr* InitValue, std::span<const StmtTemporaryCleanup> StmtTemporaries, core::SourceRange Span)
    {
        requireBuildOrDeserializePhase();
        auto* Node = Arena.create<HirSlotInitStmt>(HirStmtKind::SlotInit, CurrentSource, Span, originFor(Span));
        Node->Slot = Slot;
        Node->InitValue = InitValue;
        Node->StmtTemporaries = deepCopyStmtTemporaries(StmtTemporaries);
        return Node;
    }

    const HirStmt* HirBuilder::buildAssign(AssignmentMode Mode, const HirExpr* Target, const HirExpr* Value, TypeId OriginalSourceType, const AssignmentPlan& Plan, std::span<const StmtTemporaryCleanup> StmtTemporaries, core::SourceRange Span, std::optional<HirBinaryOpKind> CompoundOp, PlaceCategory OriginalSourceCategory, bool BorrowsOwnedSubobject)
    {
        requireBuildOrDeserializePhase();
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
        if (Phase != DraftPhase::Deserializing)
        {
            MutableAssignNodes[Node] = Node;
            PendingAssignOrder.push_back(Node);
        }
        return Node;
    }

    const HirStmt* HirBuilder::buildExprStmt(const HirExpr* Expr, std::span<const StmtTemporaryCleanup> StmtTemporaries, core::SourceRange Span)
    {
        requireBuildOrDeserializePhase();
        auto* Node = Arena.create<HirExprStmt>(HirStmtKind::Expr, CurrentSource, Span, originFor(Span));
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
        requireBuildOrDeserializePhase();
        auto* Node = Arena.create<HirIfStmt>(HirStmtKind::If, CurrentSource, Span, originFor(Span));
        Node->Cond = Cond;
        Node->CondTemporaries = deepCopyStmtTemporaries(CondTemporaries);
        Node->ThenBlock = ThenBlock;
        Node->ElseBlock = ElseBlock;
        return Node;
    }

    const HirStmt* HirBuilder::buildSwitch(CleanupScopeId InitScope, std::span<const HirStmt* const> InitStmts, CleanupScopeId ScrutineeScope, const HirExpr* Scrutinee, SwitchDomainKind Domain, SwitchExhaustiveness Exhaustiveness, std::span<const HirSwitchArm> Arms, const HirBlockStmt* DefaultBlock, std::uint32_t SwitchTargetId, core::SourceRange Span)
    {
        requireBuildOrDeserializePhase();
        auto* Node = Arena.create<HirSwitchStmt>(HirStmtKind::Switch, CurrentSource, Span, originFor(Span));
        Node->InitScope = InitScope;
        Node->ScrutineeScope = ScrutineeScope;
        Node->Scrutinee = Scrutinee;
        Node->IsStringSwitch = Domain == SwitchDomainKind::String;
        Node->CasesCoverFullDomain = Exhaustiveness == SwitchExhaustiveness::FullDomain;
        const auto CopiedArms = Arena.allocateArray<HirSwitchArm>(Arms.size());
        for (std::size_t Index = 0; Index < Arms.size(); ++Index)
        {
            CopiedArms[Index] = HirSwitchArm{Arena.copySlice(Arms[Index].Patterns), Arms[Index].Body};
        }
        Node->Arms = CopiedArms;
        Node->DefaultBlock = DefaultBlock;
        Node->SwitchTargetId = SwitchTargetId;
        bindStatements(Node, Node->InitStmts, InitStmts);
        return Node;
    }

    const HirStmt* HirBuilder::buildWhile(CleanupScopeId OuterScope, const HirExpr* Cond, std::span<const StmtTemporaryCleanup> CondTemporaries, bool CondIsLiteralTrue, const HirBlockStmt* BodyBlock, std::uint32_t LoopId, core::SourceRange Span)
    {
        requireBuildOrDeserializePhase();
        auto* Node = Arena.create<HirWhileStmt>(HirStmtKind::While, CurrentSource, Span, originFor(Span));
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
        requireBuildOrDeserializePhase();
        auto* Node = Arena.create<HirDoWhileStmt>(HirStmtKind::DoWhile, CurrentSource, Span, originFor(Span));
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
        requireBuildOrDeserializePhase();
        auto* Node = Arena.create<HirForClassicStmt>(HirStmtKind::ForClassic, CurrentSource, Span, originFor(Span));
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
        if (!CurrentCoroutinePlan.has_value())
        {
            INK_PANIC("HirBuilder::buildYield requires an active coroutine draft");
        }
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
        requireBuildOrDeserializePhase();
        auto* Node = Arena.create<HirReturnStmt>(HirStmtKind::Return, CurrentSource, Span, originFor(Span));
        Node->FromScope = FromScope;
        Node->Value = Value;
        Node->TransferKind = TransferKind;
        Node->CopyCtorMethod = CopyCtor;
        Node->StmtTemporaries = deepCopyStmtTemporaries(StmtTemporaries);
        if (Phase != DraftPhase::Deserializing)
        {
            MutableReturnNodes[Node] = Node;
        }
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
        requireBuildOrDeserializePhase();
        auto* Node = Arena.create<HirDeferRegStmt>(HirStmtKind::DeferReg, CurrentSource, Span, originFor(Span));
        Node->Scope = Scope;
        Node->ActionIndex = ActionIndex;
        return Node;
    }

    const HirStmt* HirBuilder::buildRollbackClassVptr(LocalSlotId SelfSlot, TypeId TargetBaseClass, core::SourceRange Span)
    {
        requireBuildOrDeserializePhase();
        auto* Node = Arena.create<HirRollbackClassVptrStmt>(HirStmtKind::RollbackClassVptr, CurrentSource, Span, originFor(Span));
        Node->SelfSlot = SelfSlot;
        Node->TargetBaseClass = TargetBaseClass;
        return Node;
    }

    const HirStmt* HirBuilder::buildUnreachable(core::SourceRange Span)
    {
        requireBuildOrDeserializePhase();
        return Arena.create<HirUnreachableStmt>(HirStmtKind::Unreachable, CurrentSource, Span, originFor(Span));
    }

    MutableHirFuncBody HirBuilder::sealBeforeFlow(const HirBlockStmt* RootBlock)
    {
        if (Phase != DraftPhase::Building || RootBlock == nullptr)
        {
            INK_PANIC("HirBuilder::sealBeforeFlow requires an active Building draft and non-null RootBlock");
        }
        Draft->RootBlock = RootBlock;
        Draft->DropFlagCount = PendingDropFlags;
        Phase = DraftPhase::FlowPatching;
        return MutableHirFuncBody(*this, *Draft, BuildSerial);
    }

    const HirFuncBody* HirBuilder::finalizeAfterFlow(MutableHirFuncBody&& MutableBody)
    {
        if (!MutableBody.isValid() || MutableBody.Builder != this)
        {
            INK_PANIC("HirBuilder::finalizeAfterFlow received an invalid, moved-from, or expired MutableHirFuncBody");
        }

        // Revoke write permission on the handle before freezing and releasing mutable draft indices.
        MutableBody.BuildSerial = 0U;
        MutableBody.Builder = nullptr;
        MutableBody.DraftBody = nullptr;
        return freezeDraft();
    }

    const HirFuncBody* HirBuilder::finishDeserializedFunction(const HirBlockStmt* RootBlock)
    {
        if (Phase != DraftPhase::Deserializing || RootBlock == nullptr)
        {
            INK_PANIC("HirBuilder::finishDeserializedFunction requires an active Deserializing draft and non-null RootBlock");
        }
        Draft->RootBlock = RootBlock;
        return freezeDraft();
    }

    const HirFuncBody* HirBuilder::freezeDraft()
    {
        const bool WasDeserializing = Phase == DraftPhase::Deserializing;
        Phase = DraftPhase::Idle;
        if (Draft == nullptr || Draft->RootBlock == nullptr || !Draft->ParamCleanupScope.valid() || Draft->ParamCleanupScope.Index >= PendingScopes.size())
        {
            INK_PANIC("HirBuilder::freezeDraft detected malformed function body invariants");
        }
        if (PendingScopes[Draft->ParamCleanupScope.Index].Parent.valid())
        {
            INK_PANIC("HirBuilder::freezeDraft detected non-root ParamCleanupScope");
        }
        if (WasDeserializing)
        {
            if (DefinedDeserializedScopes.size() != PendingScopes.size())
            {
                INK_PANIC("HirBuilder::freezeDraft detected deserialized scope count mismatch");
            }
            for (const bool Defined : DefinedDeserializedScopes)
            {
                if (!Defined)
                {
                    INK_PANIC("HirBuilder::freezeDraft detected undefined deserialized cleanup scope");
                }
            }
        }
        for (const HirLocalSlot& Slot : PendingSlots)
        {
            if (Slot.DropFlag.valid() && Slot.DropFlag.Index >= PendingDropFlags)
            {
                INK_PANIC("HirBuilder::freezeDraft detected out-of-range slot DropFlag");
            }
        }
        for (const HirAssignStmt* Assign : PendingAssignOrder)
        {
            if (Assign != nullptr && Assign->Mode == AssignmentMode::Undetermined)
            {
                INK_PANIC("HirBuilder::freezeDraft detected unpatched AssignmentMode::Undetermined");
            }
        }
        for (std::size_t Index = 0; Index < PendingScopes.size(); ++Index)
        {
            CleanupScopeId Cursor = PendingScopes[Index].Parent;
            std::size_t Hops = 0U;
            while (Cursor.valid())
            {
                if (Cursor.Index >= PendingScopes.size() || ++Hops > PendingScopes.size())
                {
                    INK_PANIC("HirBuilder::freezeDraft detected invalid or cyclic cleanup scope parent chain");
                }
                Cursor = PendingScopes[Cursor.Index].Parent;
            }
        }
        for (auto& [Node, Pending] : StatementLists)
        {
            *Pending.Slice = Arena.copySlice<const HirStmt*>(Pending.Values);
        }

        HirFuncBody* FinalBody = Arena.create<HirFuncBody>(*Draft);
        if (!PendingSignatureParams.empty())
        {
            FinalBody->Signature = deepCopyFuncSig(FinalBody->Signature);
        }
        else
        {
            FinalBody->Signature.Params = {};
        }

        const auto FrozenSlots = Arena.allocateArray<HirLocalSlot>(PendingSlots.size());
        for (std::size_t Index = 0; Index < PendingSlots.size(); ++Index)
        {
            FrozenSlots[Index] = PendingSlots[Index];
        }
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
                if (!PendingSuspendPoints[Index].has_value())
                {
                    INK_PANIC("Coroutine suspend point was not populated before HirBuilder::finalizeAfterFlow");
                }
                Points[Index] = *PendingSuspendPoints[Index];
            }
            FrozenPlan->SuspendPoints = Points;
            FinalBody->CoroutinePlan = FrozenPlan;
        }

        FinalBody->IsFinalized = true;
        resetDraftState();
        return FinalBody;
    }
} // namespace ink::hir
