#include "ink/hir/hir_builder.h"

#include "ink/core/support/core_define.h"

#include <utility>

namespace ink::hir
{
    namespace
    {
        struct OperatorDescriptor
        {
                frontend::ast::BinaryOpKind Op;
                BinaryOpDomain Domain;
                std::optional<HirBinaryOpKind> Lowered;
                std::optional<frontend::ast::AssignOpKind> Assignment;
        };

        constexpr OperatorDescriptor Operators[] = {
            {frontend::ast::BinaryOpKind::OrElse, BinaryOpDomain::Unsupported, std::nullopt, std::nullopt},
            {frontend::ast::BinaryOpKind::LogicalOr, BinaryOpDomain::Logical, std::nullopt, std::nullopt},
            {frontend::ast::BinaryOpKind::LogicalAnd, BinaryOpDomain::Logical, std::nullopt, std::nullopt},
            {frontend::ast::BinaryOpKind::Equal, BinaryOpDomain::Comparison, HirBinaryOpKind::Eq, std::nullopt},
            {frontend::ast::BinaryOpKind::NotEqual, BinaryOpDomain::Comparison, HirBinaryOpKind::Ne, std::nullopt},
            {frontend::ast::BinaryOpKind::Less, BinaryOpDomain::Comparison, HirBinaryOpKind::Lt, std::nullopt},
            {frontend::ast::BinaryOpKind::LessEqual, BinaryOpDomain::Comparison, HirBinaryOpKind::Le, std::nullopt},
            {frontend::ast::BinaryOpKind::Greater, BinaryOpDomain::Comparison, HirBinaryOpKind::Gt, std::nullopt},
            {frontend::ast::BinaryOpKind::GreaterEqual, BinaryOpDomain::Comparison, HirBinaryOpKind::Ge, std::nullopt},
            {frontend::ast::BinaryOpKind::In, BinaryOpDomain::Unsupported, std::nullopt, std::nullopt},
            {frontend::ast::BinaryOpKind::NotIn, BinaryOpDomain::Unsupported, std::nullopt, std::nullopt},
            {frontend::ast::BinaryOpKind::BitOr, BinaryOpDomain::Bitwise, HirBinaryOpKind::BitOr, frontend::ast::AssignOpKind::PipeAssign},
            {frontend::ast::BinaryOpKind::BitXor, BinaryOpDomain::Bitwise, HirBinaryOpKind::BitXor, frontend::ast::AssignOpKind::CaretAssign},
            {frontend::ast::BinaryOpKind::BitAnd, BinaryOpDomain::Bitwise, HirBinaryOpKind::BitAnd, frontend::ast::AssignOpKind::AmpAssign},
            {frontend::ast::BinaryOpKind::ShiftLeft, BinaryOpDomain::Shift, HirBinaryOpKind::Shl, frontend::ast::AssignOpKind::ShiftLeftAssign},
            {frontend::ast::BinaryOpKind::ShiftRight, BinaryOpDomain::Shift, HirBinaryOpKind::Shr, frontend::ast::AssignOpKind::ShiftRightAssign},
            {frontend::ast::BinaryOpKind::Add, BinaryOpDomain::Arithmetic, HirBinaryOpKind::Add, frontend::ast::AssignOpKind::PlusAssign},
            {frontend::ast::BinaryOpKind::Sub, BinaryOpDomain::Arithmetic, HirBinaryOpKind::Sub, frontend::ast::AssignOpKind::MinusAssign},
            {frontend::ast::BinaryOpKind::Mul, BinaryOpDomain::Arithmetic, HirBinaryOpKind::Mul, frontend::ast::AssignOpKind::StarAssign},
            {frontend::ast::BinaryOpKind::Div, BinaryOpDomain::Arithmetic, HirBinaryOpKind::Div, frontend::ast::AssignOpKind::SlashAssign},
            {frontend::ast::BinaryOpKind::Mod, BinaryOpDomain::Arithmetic, HirBinaryOpKind::Mod, frontend::ast::AssignOpKind::PercentAssign},
        };

        static_assert(std::size(Operators) == static_cast<std::size_t>(frontend::ast::BinaryOpKind::Mod) + 1U);
        static_assert([]()
                      {
                          for (std::size_t I = 0; I < std::size(Operators); ++I)
                          {
                              if (static_cast<std::size_t>(Operators[I].Op) != I)
                              {
                                  return false;
                              }
                          }
                          return true;
                      }());
    } // namespace

    BinaryOpDomain binaryOpDomain(frontend::ast::BinaryOpKind Op) noexcept
    {
        const auto Index = static_cast<std::size_t>(Op);
        return Index < std::size(Operators) ? Operators[Index].Domain : BinaryOpDomain::Unsupported;
    }

    HirBinaryOpKind mapBinaryOp(frontend::ast::BinaryOpKind Op) noexcept
    {
        const auto Index = static_cast<std::size_t>(Op);
        if (Index >= std::size(Operators) || !Operators[Index].Lowered)
        {
            INK_PANIC("non-arithmetic binary operator lowered as arithmetic");
        }
        return *Operators[Index].Lowered;
    }

    std::optional<frontend::ast::BinaryOpKind> compoundAssignToBinaryOp(frontend::ast::AssignOpKind Op) noexcept
    {
        for (const auto& Entry : Operators)
        {
            if (Entry.Assignment == Op)
            {
                return Entry.Op;
            }
        }
        return std::nullopt;
    }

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

    const HirFuncBody& MutableHirFuncBody::header() const noexcept
    {
        verifyActive();
        return *DraftBody;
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

    const HirLocalSlot& MutableHirFuncBody::slot(LocalSlotId Slot) const noexcept
    {
        verifyActive();
        INK_CHECK(Slot.valid() && Slot.Index < Builder->PendingSlots.size());
        return Builder->PendingSlots[Slot.Index];
    }

    std::uint32_t MutableHirFuncBody::slotCount() const noexcept
    {
        verifyActive();
        return static_cast<std::uint32_t>(Builder->PendingSlots.size());
    }

    const HirCleanupScope& MutableHirFuncBody::scope(CleanupScopeId Scope) const noexcept
    {
        verifyActive();
        INK_CHECK(Scope.valid() && Scope.Index < Builder->PendingScopes.size());
        return Builder->PendingScopes[Scope.Index];
    }

    std::span<const HirCleanupAction> MutableHirFuncBody::scopeActions(CleanupScopeId Scope) const noexcept
    {
        verifyActive();
        INK_CHECK(Scope.valid() && Scope.Index < Builder->PendingScopeActions.size());
        return Builder->PendingScopeActions[Scope.Index];
    }

    DropFlagId MutableHirFuncBody::allocateDropFlagForSlot(LocalSlotId Slot)
    {
        verifyActive();
        const DropFlagId Flag = Builder->allocateDropFlagForSlot(Slot);
        DraftBody->DropFlagCount = Builder->PendingDropFlags;
        return Flag;
    }

    DropFlagId MutableHirFuncBody::allocateStandaloneDropFlag()
    {
        verifyActive();
        const DropFlagId Flag = Builder->allocateStandaloneDropFlag();
        DraftBody->DropFlagCount = Builder->PendingDropFlags;
        return Flag;
    }

    void MutableHirFuncBody::registerCleanupAction(CleanupScopeId Scope, const HirCleanupAction& Action)
    {
        verifyActive();
        Builder->registerCleanupAction(Scope, Action);
    }

    void MutableHirFuncBody::replaceCleanupAction(CleanupScopeId Scope, std::uint32_t ActionIndex, const HirCleanupAction& Action)
    {
        verifyActive();
        Builder->replaceCleanupAction(Scope, ActionIndex, Action);
    }

    const HirStmt* MutableHirFuncBody::buildSetDropFlag(DropFlagId Flag, bool Value, core::SourceId Source, core::SourceRange Span, HirOriginId Origin)
    {
        verifyActive();
        auto* Node = Builder->Arena.create<HirSetDropFlagStmt>(HirStmtKind::SetDropFlag, Source, Span, Origin);
        Node->Flag = Flag;
        Node->Value = Value;
        return Node;
    }

    const HirExpr* MutableHirFuncBody::buildCast(HirCastKind CastKind, const HirExpr* Operand, TypeId ResultType, core::SourceId Source, core::SourceRange Span, HirOriginId Origin, TypeId TestedTargetType)
    {
        verifyActive();
        const bool IsUnaligned = Operand != nullptr && Operand->isUnalignedPacked();
        auto* Node = Builder->Arena.create<HirCastExpr>(HirExprKind::Cast, ResultType, PlaceCategory::Rvalue, IsUnaligned, Source, Span, Origin);
        Node->CastKind = CastKind;
        Node->Operand = Operand;
        Node->TestedTargetType = TestedTargetType;
        return Node;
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
        auto Found = Builder->MutableAssignNodes.find(Assign);
        INK_CHECK(Found != Builder->MutableAssignNodes.end());
        Found->second->Mode = Mode;
        Found->second->Plan = Builder->deepCopyAssignmentPlan(Plan);
        Found->second->StmtTemporaries = Builder->deepCopyStmtTemporaries(StmtTemporaries);
    }

    void MutableHirFuncBody::setSuspendPoint(std::uint32_t SuspendId, const HirSuspendPoint& Point)
    {
        verifyActive();
        INK_CHECK(Builder->CurrentCoroutinePlan.has_value());
        INK_CHECK(SuspendId < Builder->PendingSuspendPoints.size());
        Builder->PendingSuspendPoints[SuspendId] = Builder->deepCopySuspendPoint(Point);
    }

    void MutableHirFuncBody::patchReturnTransfer(const HirReturnStmt* ReturnStmt, ReturnTransferKind TransferKind, ResolvedMethodRef CopyCtor)
    {
        verifyActive();
        auto Found = Builder->MutableReturnNodes.find(ReturnStmt);
        INK_CHECK(Found != Builder->MutableReturnNodes.end());
        Found->second->TransferKind = TransferKind;
        Found->second->CopyCtorMethod = CopyCtor;
    }

    HirBuilder::HirBuilder(HirArena& Arena, TypeTable& Types, OriginResolver ResolveOrigin)
        : Arena(Arena),
          Types(Types),
          ResolveOrigin(std::move(ResolveOrigin))
    {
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
        auto Found = StatementLists.find(Node);
        INK_CHECK(Found != StatementLists.end());
        auto& Pending = Found->second;
        Pending.Values.insert(Pending.Values.begin(), Stmt);
        *Pending.Slice = Pending.Values;
    }

    void HirBuilder::resetDraftState() noexcept
    {
        Draft = nullptr;
        CurrentCoroutinePlan.reset();
        PendingReservations.clear();
        PendingSuspendPoints.clear();
        CurrentSource = core::SourceId{};
        CurrentOrigin = HirOriginId{};
        PendingSlots.clear();
        PendingDropFlags = 0U;
        PendingScopeActions.clear();
        PendingScopes.clear();
        StatementLists.clear();
        MutableAssignNodes.clear();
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
        std::vector<PartialMovePath> Copied;
        Copied.reserve(Paths.size());
        for (const PartialMovePath& Path : Paths)
        {
            Copied.push_back(PartialMovePath{Arena.copySlice(Path.Steps)});
        }
        return Arena.copySlice<PartialMovePath>(Copied);
    }

    std::span<const StmtTemporaryCleanup> HirBuilder::deepCopyStmtTemporaries(std::span<const StmtTemporaryCleanup> Temporaries)
    {
        if (Temporaries.empty())
        {
            return {};
        }
        std::vector<StmtTemporaryCleanup> Copied;
        Copied.reserve(Temporaries.size());
        for (const StmtTemporaryCleanup& Temp : Temporaries)
        {
            Copied.push_back(StmtTemporaryCleanup{Temp.Slot, Temp.ConditionFlag, deepCopyPartialMovePaths(Temp.PartialMoveExclusions)});
        }
        return Arena.copySlice<StmtTemporaryCleanup>(Copied);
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
            std::vector<AssignmentUpdate> ChildUpdates;
            ChildUpdates.reserve(Update.Elements.size());
            for (const AssignmentUpdate& Child : Update.Elements)
            {
                ChildUpdates.push_back(deepCopyAssignmentUpdate(Child));
            }
            Copy.Elements = Arena.copySlice<AssignmentUpdate>(ChildUpdates);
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
            std::vector<HirSuspendCleanup> Cleanups;
            Cleanups.reserve(Point.Cleanup.size());
            for (const HirSuspendCleanup& Entry : Point.Cleanup)
            {
                HirSuspendCleanup Cloned = Entry;
                Cloned.Value.PartialMoveExclusions = deepCopyPartialMovePaths(Entry.Value.PartialMoveExclusions);
                Cloned.Part.Steps = Arena.copySlice(Entry.Part.Steps);
                Cleanups.push_back(Cloned);
            }
            Copy.Cleanup = Arena.copySlice<HirSuspendCleanup>(Cleanups);
        }
        return Copy;
    }

    void HirBuilder::beginDraft(const HirFunctionHeader& Header, DraftPhase NewPhase)
    {
        if (Phase != DraftPhase::Idle)
        {
            abandonDraft();
        }
        ++BuildSerial;
        Phase = NewPhase;
        Draft = Arena.create<HirFuncBody>();
        static_cast<HirFunctionHeader&>(*Draft) = Header;
        Draft->Signature = deepCopyFuncSig(Header.Signature);
        setCurrentSource(Header.Source, Header.Origin);
    }

    CleanupScopeId HirBuilder::beginFunction(const HirFunctionHeader& Header, std::optional<HirCoroutineInfo> Coroutine)
    {
        beginDraft(Header, DraftPhase::Building);
        if (Coroutine.has_value())
        {
            HirCoroutinePlan Plan;
            Plan.IsAsync = Coroutine->IsAsync;
            Plan.IsGenerator = Coroutine->IsGenerator;
            Plan.BodyResultType = Coroutine->BodyResultType;
            Plan.ElementType = Coroutine->ElementType;
            CurrentCoroutinePlan = Plan;
        }
        Draft->ParamCleanupScope = pushCleanupScope(CleanupScopeId{}, false, false);
        const TypeId LogicalResultType = Coroutine.has_value() ? Coroutine->BodyResultType : Header.Signature.ReturnType;
        if (LogicalResultType.valid())
        {
            const SemTypeKind ResultKind = Types.get(LogicalResultType).Kind;
            if (ResultKind != SemTypeKind::Void && ResultKind != SemTypeKind::Error)
            {
                static_cast<void>(allocateSlot(LocalSlotKind::SretTarget, core::NAME_None, LogicalResultType, true, false, Header.Span));
            }
        }
        return Draft->ParamCleanupScope;
    }

    void HirBuilder::setHandleCtor(ResolvedMethodRef Ctor)
    {
        INK_CHECK(Phase == DraftPhase::Building && CurrentCoroutinePlan.has_value());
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
        for (std::uint32_t Index = 0; Index < ScopeCount; ++Index)
        {
            PendingScopeActions.emplace_back();
            HirCleanupScope ScopeEntry;
            ScopeEntry.Id = CleanupScopeId{Index};
            PendingScopes.push_back(ScopeEntry);
        }
        return true;
    }

    void HirBuilder::defineDeserializedCleanupScope(CleanupScopeId Scope, CleanupScopeId Parent, bool IsLoopBody, bool IsDeferBoundary, std::span<const HirCleanupAction> Actions)
    {
        INK_CHECK(Phase == DraftPhase::Deserializing);
        INK_CHECK(Scope.valid() && Scope.Index < PendingScopes.size());
        HirCleanupScope& Entry = PendingScopes[Scope.Index];
        Entry.Parent = Parent;
        Entry.IsLoopBodyScope = IsLoopBody;
        Entry.IsDeferBoundary = IsDeferBoundary;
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

    LocalSlotId HirBuilder::allocateSlot(LocalSlotKind Kind, core::Name Name, TypeId Type, bool IsMutable, bool IsRef, core::SourceRange Span, std::uint64_t OuterComptimeVarKey, CleanupScopeId DeclarationScope)
    {
        INK_CHECK(Phase == DraftPhase::Building || Phase == DraftPhase::Deserializing);
        const LocalSlotId Id{static_cast<std::uint32_t>(PendingSlots.size())};
        HirLocalSlot Slot;
        Slot.Id = Id;
        Slot.Kind = Kind;
        Slot.Name = Name;
        Slot.Type = Type;
        Slot.IsMutable = IsMutable;
        Slot.IsReferenceBinding = IsRef;
        Slot.Source = CurrentSource;
        Slot.OuterComptimeVarKey = OuterComptimeVarKey;
        Slot.DeclarationScope = DeclarationScope;
        Slot.Span = Span;
        Slot.Origin = originFor(Span);
        PendingSlots.push_back(Slot);
        return Id;
    }

    DropFlagId HirBuilder::allocateDropFlagForSlot(LocalSlotId Slot)
    {
        INK_CHECK(Slot.valid() && Slot.Index < PendingSlots.size());
        HirLocalSlot& Entry = PendingSlots[Slot.Index];
        if (!Entry.DropFlag.valid())
        {
            Entry.DropFlag = DropFlagId{PendingDropFlags++};
        }
        return Entry.DropFlag;
    }

    DropFlagId HirBuilder::allocateStandaloneDropFlag()
    {
        return DropFlagId{PendingDropFlags++};
    }

    void HirBuilder::setDeserializedDropFlagCount(std::uint32_t Count) noexcept
    {
        INK_CHECK(Phase == DraftPhase::Deserializing);
        PendingDropFlags = Count;
    }

    void HirBuilder::bindDeserializedSlotDropFlag(LocalSlotId Slot, DropFlagId Flag) noexcept
    {
        INK_CHECK(Phase == DraftPhase::Deserializing);
        INK_CHECK(Slot.valid() && Slot.Index < PendingSlots.size());
        PendingSlots[Slot.Index].DropFlag = Flag;
    }

    CleanupScopeId HirBuilder::pushCleanupScope(CleanupScopeId Parent, bool IsLoopBody, bool IsDeferBoundary)
    {
        INK_CHECK(Phase == DraftPhase::Building);
        const CleanupScopeId Id{static_cast<std::uint32_t>(PendingScopes.size())};
        PendingScopeActions.emplace_back();
        HirCleanupScope Entry;
        Entry.Id = Id;
        Entry.Parent = Parent;
        Entry.IsLoopBodyScope = IsLoopBody;
        Entry.IsDeferBoundary = IsDeferBoundary;
        PendingScopes.push_back(Entry);
        return Id;
    }

    void HirBuilder::registerCleanupAction(CleanupScopeId Scope, const HirCleanupAction& Action)
    {
        INK_CHECK(Scope.valid() && Scope.Index < PendingScopeActions.size());
        PendingScopeActions[Scope.Index].push_back(deepCopyCleanupAction(Action));
    }

    void HirBuilder::replaceCleanupAction(CleanupScopeId Scope, std::uint32_t ActionIndex, const HirCleanupAction& Action)
    {
        INK_CHECK(Scope.valid() && Scope.Index < PendingScopeActions.size());
        INK_CHECK(ActionIndex < PendingScopeActions[Scope.Index].size());
        PendingScopeActions[Scope.Index][ActionIndex] = deepCopyCleanupAction(Action);
    }

    std::uint32_t HirBuilder::scopeActionCount(CleanupScopeId Scope) const noexcept
    {
        INK_CHECK(Scope.valid() && Scope.Index < PendingScopeActions.size());
        return static_cast<std::uint32_t>(PendingScopeActions[Scope.Index].size());
    }

    const HirExpr* HirBuilder::buildConstVal(ConstValId Value, TypeId Type, PlaceCategory Category, core::SourceRange Span)
    {
        auto* Node = Arena.create<HirConstValExpr>(HirExprKind::ConstVal, Type, Category, false, CurrentSource, Span, originFor(Span));
        Node->Value = Value;
        return Node;
    }

    const HirExpr* HirBuilder::buildSlotRef(LocalSlotId Slot, TypeId Type, PlaceCategory Category, core::SourceRange Span)
    {
        auto* Node = Arena.create<HirSlotRefExpr>(HirExprKind::SlotRef, Type, Category, false, CurrentSource, Span, originFor(Span));
        Node->Slot = Slot;
        return Node;
    }

    const HirExpr* HirBuilder::buildGlobalRef(DefId GlobalDef, const MonomorphKey* HostInstance, TypeId Type, PlaceCategory Category, core::SourceRange Span)
    {
        auto* Node = Arena.create<HirGlobalRefExpr>(HirExprKind::GlobalRef, Type, Category, false, CurrentSource, Span, originFor(Span));
        Node->GlobalDef = GlobalDef;
        Node->HostInstance = HostInstance;
        return Node;
    }

    const HirExpr* HirBuilder::buildFuncRef(DefId FuncDef, const MonomorphKey* InstanceKey, TypeId Type, core::SourceRange Span)
    {
        auto* Node = Arena.create<HirFuncRefExpr>(HirExprKind::FuncRef, Type, PlaceCategory::Rvalue, false, CurrentSource, Span, originFor(Span));
        Node->FuncDef = FuncDef;
        Node->InstanceKey = InstanceKey;
        return Node;
    }

    const HirExpr* HirBuilder::buildFieldAccess(const HirExpr* Base, std::uint32_t FieldIndex, TypeId FieldType, PlaceCategory Category, bool PropagatePackedUnaligned, core::SourceRange Span)
    {
        const bool IsUnaligned = PropagatePackedUnaligned || (Base != nullptr && Base->isUnalignedPacked());
        auto* Node = Arena.create<HirFieldAccessExpr>(HirExprKind::FieldAccess, FieldType, Category, IsUnaligned, CurrentSource, Span, originFor(Span));
        Node->Base = Base;
        Node->FieldIndex = FieldIndex;
        return Node;
    }

    const HirExpr* HirBuilder::buildTupleElement(const HirExpr* Base, std::uint32_t ElementIndex, TypeId ElementType, PlaceCategory Category, bool PropagatePackedUnaligned, core::SourceRange Span)
    {
        const bool IsUnaligned = PropagatePackedUnaligned || (Base != nullptr && Base->isUnalignedPacked());
        auto* Node = Arena.create<HirTupleElementExpr>(HirExprKind::TupleElement, ElementType, Category, IsUnaligned, CurrentSource, Span, originFor(Span));
        Node->Base = Base;
        Node->ElementIndex = ElementIndex;
        return Node;
    }

    const HirExpr* HirBuilder::buildArrayOrSliceIndex(const HirExpr* Base, const HirExpr* IndexExpr, TypeId ElementType, PlaceCategory Category, bool Unchecked, bool PropagatePackedUnaligned, core::SourceRange Span)
    {
        const bool IsUnaligned = PropagatePackedUnaligned || (Base != nullptr && Base->isUnalignedPacked());
        auto* Node = Arena.create<HirArrayOrSliceIndexExpr>(HirExprKind::ArrayOrSliceIndex, ElementType, Category, IsUnaligned, CurrentSource, Span, originFor(Span));
        Node->Base = Base;
        Node->IndexExpr = IndexExpr;
        Node->Unchecked = Unchecked;
        return Node;
    }

    const HirExpr* HirBuilder::buildSliceRange(const HirExpr* Base, const HirExpr* StartExpr, const HirExpr* EndExpr, bool Inclusive, TypeId SliceType, core::SourceRange Span)
    {
        auto* Node = Arena.create<HirSliceRangeExpr>(HirExprKind::SliceRange, SliceType, PlaceCategory::Rvalue, false, CurrentSource, Span, originFor(Span));
        Node->Base = Base;
        Node->StartExpr = StartExpr;
        Node->EndExpr = EndExpr;
        Node->Inclusive = Inclusive;
        return Node;
    }

    const HirExpr* HirBuilder::buildDeref(const HirExpr* PtrExpr, TypeId PointeeType, PlaceCategory Category, core::SourceRange Span)
    {
        auto* Node = Arena.create<HirDerefExpr>(HirExprKind::Deref, PointeeType, Category, false, CurrentSource, Span, originFor(Span));
        Node->PtrExpr = PtrExpr;
        return Node;
    }

    const HirExpr* HirBuilder::buildBindRef(const HirExpr* TargetPlace, bool IsConstRef, TypeId RefType, core::SourceRange Span)
    {
        auto* Node = Arena.create<HirBindRefExpr>(HirExprKind::BindRef, RefType, PlaceCategory::Rvalue, false, CurrentSource, Span, originFor(Span));
        Node->TargetPlace = TargetPlace;
        Node->IsConstRef = IsConstRef;
        return Node;
    }

    const HirExpr* HirBuilder::buildAddressOf(const HirExpr* PlaceExpr, TypeId PtrType, core::SourceRange Span, bool IsDirectUnionFieldAddr)
    {
        auto* Node = Arena.create<HirAddressOfExpr>(HirExprKind::AddressOf, PtrType, PlaceCategory::Rvalue, false, CurrentSource, Span, originFor(Span));
        Node->PlaceExpr = PlaceExpr;
        Node->IsDirectUnionFieldAddr = IsDirectUnionFieldAddr;
        return Node;
    }

    const HirExpr* HirBuilder::buildMoveSlot(LocalSlotId Slot, TypeId Type, core::SourceRange Span, std::span<const PartialMoveStep> PartialMovePath)
    {
        auto* Node = Arena.create<HirMoveSlotExpr>(HirExprKind::MoveSlot, Type, PlaceCategory::Rvalue, false, CurrentSource, Span, originFor(Span));
        Node->Slot = Slot;
        Node->PartialMovePath = Arena.copySlice(PartialMovePath);
        return Node;
    }

    const HirExpr* HirBuilder::buildUnaryArith(HirUnaryOpKind Op, const HirExpr* Operand, TypeId ResultType, core::SourceRange Span)
    {
        auto* Node = Arena.create<HirUnaryArithExpr>(HirExprKind::UnaryArith, ResultType, PlaceCategory::Rvalue, false, CurrentSource, Span, originFor(Span));
        Node->Op = Op;
        Node->Operand = Operand;
        return Node;
    }

    const HirExpr* HirBuilder::buildBinaryArith(HirBinaryOpKind Op, const HirExpr* Lhs, const HirExpr* Rhs, TypeId ResultType, core::SourceRange Span)
    {
        auto* Node = Arena.create<HirBinaryArithExpr>(HirExprKind::BinaryArith, ResultType, PlaceCategory::Rvalue, false, CurrentSource, Span, originFor(Span));
        Node->Op = Op;
        Node->Lhs = Lhs;
        Node->Rhs = Rhs;
        return Node;
    }

    const HirExpr* HirBuilder::buildShortCircuitLogical(bool IsLogicalOr, const HirExpr* Lhs, const HirExpr* Rhs, core::SourceRange Span)
    {
        auto* Node = Arena.create<HirShortCircuitLogicalExpr>(HirExprKind::ShortCircuitLogical, Types.builtinBool(), PlaceCategory::Rvalue, false, CurrentSource, Span, originFor(Span));
        Node->IsLogicalOr = IsLogicalOr;
        Node->Lhs = Lhs;
        Node->Rhs = Rhs;
        return Node;
    }

    const HirExpr* HirBuilder::buildCast(HirCastKind CastKind, const HirExpr* Operand, TypeId ResultType, core::SourceRange Span, TypeId TestedTargetType)
    {
        auto* Node = Arena.create<HirCastExpr>(HirExprKind::Cast, ResultType, PlaceCategory::Rvalue, false, CurrentSource, Span, originFor(Span));
        Node->CastKind = CastKind;
        Node->Operand = Operand;
        Node->TestedTargetType = TestedTargetType;
        return Node;
    }

    const HirExpr* HirBuilder::buildCheckCast(const HirExpr* Operand, TypeId TargetType, core::SourceRange Span)
    {
        auto* Node = Arena.create<HirCheckCastExpr>(HirExprKind::CheckCast, TargetType, PlaceCategory::Rvalue, false, CurrentSource, Span, originFor(Span));
        Node->Operand = Operand;
        Node->TargetType = TargetType;
        return Node;
    }

    const HirExpr* HirBuilder::buildCall(const HirCallDesc& Descriptor)
    {
        auto* Node = Arena.create<HirCallExpr>(Descriptor, CurrentSource, originFor(Descriptor.Span));
        Node->OrderedEvalArgs = Arena.copySlice(Descriptor.OrderedEvalArgs);
        Node->ParamToEvalOrderMap = Arena.copySlice(Descriptor.ParamToEvalOrderMap);
        Node->VariadicEvalIndices = Arena.copySlice(Descriptor.VariadicEvalIndices);
        return Node;
    }

    void HirBuilder::registerReservation(const HirReservation& Reservation)
    {
        INK_CHECK(Phase == DraftPhase::Building && CurrentCoroutinePlan.has_value());
        PendingReservations.push_back(Reservation);
    }

    const HirAwaitExpr* HirBuilder::buildAwait(const HirExpr* Operand, LocalSlotId TaskSlot, TypeId ResultType, PlaceCategory Category, core::SourceRange Span)
    {
        INK_CHECK(CurrentCoroutinePlan.has_value());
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
        auto* Node = Arena.create<HirGeneratorNextExpr>(HirExprKind::GeneratorNext, ResultType, PlaceCategory::Rvalue, false, CurrentSource, Span, originFor(Span));
        Node->SelfSlot = SelfSlot;
        Node->TaskCtor = TaskCtor;
        Node->EmptyCtor = EmptyCtor;
        Node->ValueCtor = ValueCtor;
        return Node;
    }

    const HirExpr* HirBuilder::buildConstruct(const ConstructPlan& Plan, LocalSlotId DestSlot, const HirExpr* DestPlaceExpr, std::span<const HirExpr* const> OrderedEvalArgs, std::span<const std::uint32_t> ParamToEvalOrderMap, core::SourceRange Span, bool IsRepeat, bool IsElementDefault)
    {
        auto* Node = Arena.create<HirConstructExpr>(HirExprKind::Construct, Plan.ConstructedType, PlaceCategory::Rvalue, false, CurrentSource, Span, originFor(Span));
        Node->Plan = deepCopyConstructPlan(Plan);
        Node->DestinationSlot = DestSlot;
        Node->DestinationPlaceExpr = DestPlaceExpr;
        Node->IsRepeat = IsRepeat;
        Node->IsElementDefault = IsElementDefault;
        Node->OrderedEvalArgs = Arena.copySlice(OrderedEvalArgs);
        Node->ParamToEvalOrderMap = Arena.copySlice(ParamToEvalOrderMap);
        return Node;
    }

    const HirExpr* HirBuilder::buildHeapNew(const ConstructPlan& Plan, std::span<const HirExpr* const> OrderedEvalArgs, std::span<const std::uint32_t> ParamToEvalOrderMap, TypeId PtrType, core::SourceRange Span)
    {
        auto* Node = Arena.create<HirHeapNewExpr>(HirExprKind::HeapNew, PtrType, PlaceCategory::Rvalue, false, CurrentSource, Span, originFor(Span));
        Node->Plan = deepCopyConstructPlan(Plan);
        Node->OrderedEvalArgs = Arena.copySlice(OrderedEvalArgs);
        Node->ParamToEvalOrderMap = Arena.copySlice(ParamToEvalOrderMap);
        return Node;
    }

    const HirExpr* HirBuilder::buildPlacementNew(const ConstructPlan& Plan, const HirExpr* PlacementAddr, std::span<const HirExpr* const> OrderedEvalArgs, std::span<const std::uint32_t> ParamToEvalOrderMap, TypeId PtrType, core::SourceRange Span, bool IsDirectUnionFieldAddr)
    {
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
        auto* Node = Arena.create<HirHeapDeleteExpr>(HirExprKind::HeapDelete, Types.builtinVoid(), PlaceCategory::Rvalue, false, CurrentSource, Span, originFor(Span));
        Node->PtrExpr = PtrExpr;
        return Node;
    }

    const HirExpr* HirBuilder::buildMovePlace(const HirExpr* PlaceExpr, TypeId ValueType, core::SourceRange Span)
    {
        auto* Node = Arena.create<HirMovePlaceExpr>(HirExprKind::MovePlace, ValueType, PlaceCategory::Rvalue, false, CurrentSource, Span, originFor(Span));
        Node->PlaceExpr = PlaceExpr;
        return Node;
    }

    const HirExpr* HirBuilder::buildExplicitDeinit(const HirExpr* PlaceExpr, core::SourceRange Span)
    {
        auto* Node = Arena.create<HirExplicitDeinitExpr>(HirExprKind::ExplicitDeinit, Types.builtinVoid(), PlaceCategory::Rvalue, false, CurrentSource, Span, originFor(Span));
        Node->PlaceExpr = PlaceExpr;
        return Node;
    }

    const HirExpr* HirBuilder::buildMakeClosure(TypeId ClosureType, LocalSlotId DestSlot, const HirExpr* DestPlaceExpr, std::span<const HirExpr* const> CaptureInits, core::SourceRange Span)
    {
        auto* Node = Arena.create<HirMakeClosureExpr>(HirExprKind::MakeClosure, ClosureType, PlaceCategory::Rvalue, false, CurrentSource, Span, originFor(Span));
        Node->DestinationSlot = DestSlot;
        Node->DestinationPlaceExpr = DestPlaceExpr;
        Node->CaptureInits = Arena.copySlice(CaptureInits);
        return Node;
    }

    const HirExpr* HirBuilder::buildDynamicReflectQuery(DynamicReflectQueryKind QueryKind, const HirExpr* Operand, TypeId ResultType, core::SourceRange Span)
    {
        auto* Node = Arena.create<HirDynamicReflectQueryExpr>(HirExprKind::DynamicReflectQuery, ResultType, PlaceCategory::Rvalue, false, CurrentSource, Span, originFor(Span));
        Node->QueryKind = QueryKind;
        Node->Operand = Operand;
        return Node;
    }

    const HirExpr* HirBuilder::buildEvalQuote(frontend::ast::CodeSlotKind SlotKind, std::uint32_t QuoteTemplateId, std::span<const HirQuoteArg> OrderedArgs, TypeId ResultType, core::SourceRange Span)
    {
        auto* Node = Arena.create<HirEvalQuoteExpr>(HirExprKind::EvalQuote, ResultType, PlaceCategory::Rvalue, false, CurrentSource, Span, originFor(Span));
        Node->SlotKind = SlotKind;
        Node->QuoteTemplateId = QuoteTemplateId;
        Node->OrderedArgs = Arena.copySlice(OrderedArgs);
        return Node;
    }

    const HirExpr* HirBuilder::buildConstructMetaType(MetaTypeConstructKind ConstructKind, bool IsConstQual, bool IsMutSlice, bool IsCVariadic, DefId TemplateDef, const HirExpr* ParentMetaTypeExpr, AbiKind FuncAbi, frontend::ast::FuncTypeSpelling FuncSpelling, std::span<const HirExpr* const> Operands, std::span<const std::uint32_t> ParamIndexMap, core::SourceRange Span)
    {
        auto* Node = Arena.create<HirConstructMetaTypeExpr>(HirExprKind::ConstructMetaType, Types.builtinMetaType(), PlaceCategory::Rvalue, false, CurrentSource, Span, originFor(Span));
        Node->ConstructKind = ConstructKind;
        Node->IsConstQual = IsConstQual;
        Node->IsMutSlice = IsMutSlice;
        Node->IsCVariadic = IsCVariadic;
        Node->TemplateDef = TemplateDef;
        Node->ParentMetaTypeExpr = ParentMetaTypeExpr;
        Node->FuncAbi = FuncAbi;
        Node->FuncSpelling = FuncSpelling;
        Node->TypeOrValueOperands = Arena.copySlice(Operands);
        Node->ParamIndexMap = Arena.copySlice(ParamIndexMap);
        return Node;
    }

    const HirExpr* HirBuilder::buildMetaTypeIs(const HirExpr* LhsTypeExpr, const HirExpr* RhsTypeExpr, core::SourceRange Span)
    {
        auto* Node = Arena.create<HirMetaTypeIsExpr>(HirExprKind::MetaTypeIs, Types.builtinBool(), PlaceCategory::Rvalue, false, CurrentSource, Span, originFor(Span));
        Node->LhsTypeExpr = LhsTypeExpr;
        Node->RhsTypeExpr = RhsTypeExpr;
        return Node;
    }

    const HirExpr* HirBuilder::buildComptimeTypeQuery(ComptimeTypeQueryKind QueryKind, const HirExpr* TypeExpr, TypeId ResultType, std::uint32_t QueryingModuleIndex, std::optional<std::uint32_t> TemplateDefModuleIndex, core::SourceRange Span)
    {
        auto* Node = Arena.create<HirComptimeTypeQueryExpr>(HirExprKind::ComptimeTypeQuery, ResultType, PlaceCategory::Rvalue, false, CurrentSource, Span, originFor(Span));
        Node->QueryKind = QueryKind;
        Node->TypeExpr = TypeExpr;
        Node->QueryingModuleIndex = QueryingModuleIndex;
        Node->TemplateDefModuleIndex = TemplateDefModuleIndex;
        return Node;
    }

    const HirExpr* HirBuilder::buildCompileDiag(bool IsWarning, const HirExpr* MessageExpr, core::SourceRange Span)
    {
        auto* Node = Arena.create<HirCompileDiagExpr>(HirExprKind::CompileDiag, Types.builtinVoid(), PlaceCategory::Rvalue, false, CurrentSource, Span, originFor(Span));
        Node->IsWarning = IsWarning;
        Node->MessageExpr = MessageExpr;
        return Node;
    }

    const HirExpr* HirBuilder::buildConditional(const HirExpr* Cond, const HirExpr* ThenExpr, const HirExpr* ElseExpr, TypeId ResultType, PlaceCategory Category, bool IsUnalignedPacked, core::SourceRange Span)
    {
        auto* Node = Arena.create<HirConditionalExpr>(HirExprKind::Conditional, ResultType, Category, IsUnalignedPacked, CurrentSource, Span, originFor(Span));
        Node->Cond = Cond;
        Node->ThenExpr = ThenExpr;
        Node->ElseExpr = ElseExpr;
        return Node;
    }

    const HirExpr* HirBuilder::buildStmtExpr(const HirBlockStmt* Block, const HirExpr* ResultExpr, core::SourceRange Span)
    {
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
        auto* Node = Arena.create<HirTrapExpr>(HirExprKind::Trap, ResultType, PlaceCategory::Rvalue, false, CurrentSource, Span, originFor(Span));
        Node->TrapKind = TrapKind;
        return Node;
    }

    const HirBlockStmt* HirBuilder::buildBlock(CleanupScopeId Scope, std::span<const HirStmt* const> Statements, core::SourceRange Span, std::uint32_t BreakTargetId)
    {
        auto* Node = Arena.create<HirBlockStmt>(HirStmtKind::Block, CurrentSource, Span, originFor(Span));
        Node->Scope = Scope;
        Node->BreakTargetId = BreakTargetId;
        bindStatements(Node, Node->Statements, Statements);
        return Node;
    }

    const HirStmt* HirBuilder::buildSlotInit(LocalSlotId Slot, const HirExpr* InitValue, std::span<const StmtTemporaryCleanup> StmtTemporaries, core::SourceRange Span)
    {
        auto* Node = Arena.create<HirSlotInitStmt>(HirStmtKind::SlotInit, CurrentSource, Span, originFor(Span));
        Node->Slot = Slot;
        Node->InitValue = InitValue;
        Node->StmtTemporaries = deepCopyStmtTemporaries(StmtTemporaries);
        return Node;
    }

    const HirStmt* HirBuilder::buildAssign(AssignmentMode Mode, const HirExpr* Target, const HirExpr* Value, TypeId OriginalSourceType, const AssignmentPlan& Plan, std::span<const StmtTemporaryCleanup> StmtTemporaries, core::SourceRange Span, frontend::ast::AssignOpKind Op, PlaceCategory OriginalSourceCategory, bool BorrowsOwnedSubobject)
    {
        auto* Node = Arena.create<HirAssignStmt>(HirStmtKind::Assign, CurrentSource, Span, originFor(Span));
        Node->Mode = Mode;
        Node->Target = Target;
        Node->Value = Value;
        Node->OriginalSourceType = OriginalSourceType;
        Node->BorrowsOwnedSubobject = BorrowsOwnedSubobject;
        Node->Plan = deepCopyAssignmentPlan(Plan);
        Node->Op = Op;
        Node->OriginalSourceCategory = OriginalSourceCategory;
        Node->StmtTemporaries = deepCopyStmtTemporaries(StmtTemporaries);
        if (Phase != DraftPhase::Deserializing)
        {
            MutableAssignNodes[Node] = Node;
        }
        return Node;
    }

    const HirStmt* HirBuilder::buildExprStmt(const HirExpr* Expr, std::span<const StmtTemporaryCleanup> StmtTemporaries, core::SourceRange Span)
    {
        auto* Node = Arena.create<HirExprStmt>(HirStmtKind::Expr, CurrentSource, Span, originFor(Span));
        Node->Expr = Expr;
        Node->StmtTemporaries = deepCopyStmtTemporaries(StmtTemporaries);
        return Node;
    }

    const HirStmt* HirBuilder::buildSetDropFlag(DropFlagId Flag, bool Value, core::SourceRange Span)
    {
        auto* Node = Arena.create<HirSetDropFlagStmt>(HirStmtKind::SetDropFlag, CurrentSource, Span, originFor(Span));
        Node->Flag = Flag;
        Node->Value = Value;
        return Node;
    }

    const HirStmt* HirBuilder::buildIf(const HirExpr* Cond, std::span<const StmtTemporaryCleanup> CondTemporaries, const HirBlockStmt* ThenBlock, const HirBlockStmt* ElseBlock, core::SourceRange Span)
    {
        auto* Node = Arena.create<HirIfStmt>(HirStmtKind::If, CurrentSource, Span, originFor(Span));
        Node->Cond = Cond;
        Node->CondTemporaries = deepCopyStmtTemporaries(CondTemporaries);
        Node->ThenBlock = ThenBlock;
        Node->ElseBlock = ElseBlock;
        return Node;
    }

    const HirStmt* HirBuilder::buildSwitch(CleanupScopeId InitScope, std::span<const HirStmt* const> InitStmts, CleanupScopeId ScrutineeScope, const HirExpr* Scrutinee, bool IsStringSwitch, bool CasesCoverFullDomain, std::span<const HirSwitchArm> Arms, const HirBlockStmt* DefaultBlock, std::uint32_t SwitchTargetId, core::SourceRange Span)
    {
        auto* Node = Arena.create<HirSwitchStmt>(HirStmtKind::Switch, CurrentSource, Span, originFor(Span));
        Node->InitScope = InitScope;
        Node->ScrutineeScope = ScrutineeScope;
        Node->Scrutinee = Scrutinee;
        Node->IsStringSwitch = IsStringSwitch;
        Node->CasesCoverFullDomain = CasesCoverFullDomain;
        std::vector<HirSwitchArm> CopiedArms;
        CopiedArms.reserve(Arms.size());
        for (const HirSwitchArm& Arm : Arms)
        {
            CopiedArms.push_back(HirSwitchArm{Arena.copySlice(Arm.Patterns), Arm.Body});
        }
        Node->Arms = Arena.copySlice<HirSwitchArm>(CopiedArms);
        Node->DefaultBlock = DefaultBlock;
        Node->SwitchTargetId = SwitchTargetId;
        bindStatements(Node, Node->InitStmts, InitStmts);
        return Node;
    }

    const HirStmt* HirBuilder::buildWhile(CleanupScopeId OuterScope, const HirExpr* Cond, std::span<const StmtTemporaryCleanup> CondTemporaries, bool CondIsLiteralTrue, const HirBlockStmt* BodyBlock, std::uint32_t LoopId, core::SourceRange Span)
    {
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
        INK_CHECK(CurrentCoroutinePlan.has_value());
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

    const HirStmt* HirBuilder::buildBreakOrContinue(bool IsContinue, CleanupScopeId FromScope, CleanupScopeId TargetScope, std::uint32_t TargetLoopOrSwitchId, core::SourceRange Span)
    {
        const HirStmtKind Kind = IsContinue ? HirStmtKind::Continue : HirStmtKind::Break;
        auto* Node = Arena.create<HirJumpStmt>(Kind, CurrentSource, Span, originFor(Span));
        Node->FromScope = FromScope;
        Node->TargetScope = TargetScope;
        Node->TargetLoopOrSwitchId = TargetLoopOrSwitchId;
        return Node;
    }

    const HirStmt* HirBuilder::buildDeferReg(CleanupScopeId Scope, std::uint32_t ActionIndex, core::SourceRange Span)
    {
        auto* Node = Arena.create<HirDeferRegStmt>(HirStmtKind::DeferReg, CurrentSource, Span, originFor(Span));
        Node->Scope = Scope;
        Node->ActionIndex = ActionIndex;
        return Node;
    }

    const HirStmt* HirBuilder::buildRollbackClassVptr(LocalSlotId SelfSlot, TypeId TargetBaseClass, core::SourceRange Span)
    {
        auto* Node = Arena.create<HirRollbackClassVptrStmt>(HirStmtKind::RollbackClassVptr, CurrentSource, Span, originFor(Span));
        Node->SelfSlot = SelfSlot;
        Node->TargetBaseClass = TargetBaseClass;
        return Node;
    }

    const HirStmt* HirBuilder::buildUnreachable(core::SourceRange Span)
    {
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
        Phase = DraftPhase::Idle;
        HirFuncBody* FinalBody = Draft;
        for (auto& [Node, Pending] : StatementLists)
        {
            *Pending.Slice = Arena.copySlice<const HirStmt*>(Pending.Values);
        }

        std::vector<HirLocalSlot> FrozenSlots(PendingSlots.begin(), PendingSlots.end());
        FinalBody->LocalSlots = Arena.copySlice<HirLocalSlot>(FrozenSlots);
        FinalBody->DropFlagCount = PendingDropFlags;

        std::vector<HirCleanupScope> FrozenScopes;
        FrozenScopes.reserve(PendingScopes.size());
        for (std::size_t Index = 0; Index < PendingScopes.size(); ++Index)
        {
            HirCleanupScope ScopeCopy = PendingScopes[Index];
            ScopeCopy.Actions = Arena.copySlice<HirCleanupAction>(PendingScopeActions[Index]);
            FrozenScopes.push_back(ScopeCopy);
        }
        FinalBody->CleanupScopes = Arena.copySlice<HirCleanupScope>(FrozenScopes);

        if (CurrentCoroutinePlan.has_value())
        {
            auto* FrozenPlan = Arena.create<HirCoroutinePlan>(*CurrentCoroutinePlan);
            FrozenPlan->Reservations = Arena.copySlice<HirReservation>(PendingReservations);
            std::vector<HirSuspendPoint> Points;
            Points.reserve(PendingSuspendPoints.size());
            for (const auto& Entry : PendingSuspendPoints)
            {
                if (!Entry.has_value())
                {
                    INK_PANIC("Coroutine suspend point was not populated before HirBuilder::finalizeAfterFlow");
                }
                Points.push_back(*Entry);
            }
            FrozenPlan->SuspendPoints = Arena.copySlice<HirSuspendPoint>(Points);
            FinalBody->CoroutinePlan = FrozenPlan;
        }

        FinalBody->IsFinalized = true;
        resetDraftState();
        return FinalBody;
    }
} // namespace ink::hir
