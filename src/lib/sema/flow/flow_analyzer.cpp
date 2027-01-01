#include "ink/sema/flow/flow_analyzer.h"

#include "ink/core/diagnostic/diagnostic.h"
#include "ink/core/name/name_pool.h"
#include "ink/core/support/core_define.h"
#include "ink/core/support/macro_utils.h"
#include "ink/hir/hir_visitor.h"
#include "ink/sema/diagnostics/lint_registry.h"
#include "ink/sema/diagnostics/sema_diag_emitter.h"
#include "ink/sema/session/sem_decl.h"
#include "ink/sema/session/sema_session.h"
#include "ink/sema/session/type_display.h"

#include <algorithm>
#include <iterator>
#include <string>
#include <type_traits>
#include <utility>

namespace ink::sema
{
    namespace
    {
        // A single-slot pointer is captured before argument evaluation, while
        // a two-slot function is read after argument binding. Both forms warn
        // about writes to the located slot. Neither compares entry values.
        void checkCalleeMutation(SemaSession& Session, const hir::HirCallExpr& Call, const auto& ResolvePlace, const auto& ResolveAddress)
        {
            const auto* Target = Call.indirectTarget();
            INK_RETURN_IF(!Target || Target->isExplicitCalleeMove() || Target->Callee->category() == hir::PlaceCategory::Rvalue);
            const auto Callee = ResolvePlace(Target->Callee);
            INK_RETURN_IF(!Callee);
            bool Reported = false;
            const auto Inspect = [&](this auto&& Self, const auto& Node) -> void
            {
                INK_RETURN_IF(Reported);
                std::optional<ObjectPath> Write;
                if constexpr (std::is_base_of_v<hir::HirExpr, std::remove_cvref_t<decltype(Node)>>)
                {
                    if (const auto* Ref = hir::dynCast<hir::HirBindRefExpr>(&Node); Ref && !Ref->IsConstRef)
                    {
                        Write = ResolvePlace(Ref->TargetPlace);
                    }
                    else if (const auto* Move = hir::dynCast<hir::HirMoveSlotExpr>(&Node))
                    {
                        Write = ObjectPath{.Slot = Move->Slot};
                        for (const auto& Step : Move->PartialMovePath)
                        {
                            INK_RETURN_IF(Step.Kind == hir::PartialMoveStepKind::DynamicArrayIndex);
                            Write->Components.push_back(Step.Kind == hir::PartialMoveStepKind::ConstArrayIndex ? Step.ConstArrayIndex : Step.FieldOrTupleOrdinal);
                        }
                    }
                    else if (const auto* Moved = hir::dynCast<hir::HirMovePlaceExpr>(&Node))
                    {
                        Write = ResolvePlace(Moved->PlaceExpr);
                    }
                    else if (const auto* Destroy = hir::dynCast<hir::HirExplicitDeinitExpr>(&Node))
                    {
                        Write = ResolvePlace(Destroy->PlaceExpr);
                    }
                    else if (const auto* Placement = hir::dynCast<hir::HirPlacementNewExpr>(&Node))
                    {
                        Write = ResolveAddress(Placement->PlacementAddress);
                    }
                }
                else if (const auto* Assign = hir::dynCast<hir::HirAssignStmt>(&Node))
                {
                    Write = ResolvePlace(Assign->Target);
                }
                if (Write && Write->contains(*Callee))
                {
                    Reported = true;
                    Session.diagEmitter().reportWarning<core::DiagnosticKind::SemaWarnCalleeMutation>(Node.source(), Node.span(), Target->isSingleSlot() ? "The function pointer is saved before argument evaluation." : "The entry and environment are read after argument binding.");
                    return;
                }
                hir::forEachChild(Node, Self, Self);
            };
            for (const auto* Argument : Call.OrderedEvalArgs)
            {
                Inspect(*Argument);
            }
        }
        // Only the module owning the bound collection intrinsic can establish
        // the invariant for private fields. Ordinary slice values never imply it.
        bool checksBuffers(const SemaSession& Session, hir::DefId Owner)
        {
            const auto Take = Session.wellKnownItems().tryGet(WellKnownItemKind::TakeBufferElementIntrinsic);
            return Take && Owner.ModuleIndex == Take->ModuleIndex;
        }

        bool bufferOwnerField(const SemaSession& Session, const hir::HirExpr* Expr)
        {
            const auto* Field = hir::dynCast<hir::HirFieldAccessExpr>(Expr);
            INK_RETURN_IF(!Field, false);
            const auto Owner = Field->Base->type();
            const auto* Info = Session.layoutTable().findNominalInfo(Owner);
            INK_RETURN_IF(!Info || Field->FieldIndex >= Info->Fields.size(), false);
            const auto& Meta = Info->Fields[Field->FieldIndex];
            const auto* Header = Session.findLoadedDeclHeader(Meta.FieldDef);
            INK_RETURN_IF(!Header || Header->Visibility != frontend::ast::VisibilityKind::Private || !checksBuffers(Session, Meta.FieldDef), false);
            const auto& Type = Session.typeTable().get(Owner);
            const auto* Attrs = Session.effectiveDecodedAttrs(Type.NominalDef, Type.InstanceKey);
            return Attrs && Attrs->IsNonCopyable && !Meta.IsRef;
        }

        const hir::HirExpr* bufferSource(const hir::HirExpr* Expr)
        {
            // Passing a descriptor by value introduces an implicit memberwise
            // copy. No user constructor, cast or slice projection is transparent.
            while (const auto* Copy = hir::dynCast<hir::HirConstructExpr>(Expr))
            {
                INK_RETURN_IF(Copy->Plan.InitKind != hir::ConstructInitKind::SynthesizedMemberwiseCopy || Copy->OrderedEvalArgs.size() != 1U || Copy->OrderedEvalArgs.front()->type() != Expr->type(), Expr);
                Expr = Copy->OrderedEvalArgs.front();
            }
            return Expr;
        }

        std::optional<ObjectPath> bufferPath(const hir::HirExpr* Expr)
        {
            ObjectPath Path;
            while (const auto* Field = hir::dynCast<hir::HirFieldAccessExpr>(Expr))
            {
                Path.Components.push_back(Field->FieldIndex);
                Expr = Field->Base;
            }
            if (const auto* Ref = hir::dynCast<hir::HirDerefExpr>(Expr))
            {
                Expr = Ref->PtrExpr;
            }
            const auto* Slot = hir::dynCast<hir::HirSlotRefExpr>(Expr);
            INK_RETURN_IF(!Slot, std::nullopt);
            Path.Slot = Slot->Slot;
            std::ranges::reverse(Path.Components);
            return Path;
        }

        const hir::HirExpr* fullBuffer(const SemaSession& Session, const FlowState& State, const hir::HirExpr* Value)
        {
            Value = bufferSource(Value);
            if (const auto* Call = hir::dynCast<hir::HirCallExpr>(Value))
            {
                const auto* Intrinsic = Call->intrinsicTarget();
                return Intrinsic && Intrinsic->Kind == hir::HirIntrinsicKind::RawAlloc && Intrinsic->TargetType == Session.typeTable().get(Value->type()).ElementType ? Value : nullptr;
            }
            const auto Path = bufferPath(Value);
            INK_RETURN_IF(!Path || State.InvalidBuffers.contains(*Path), nullptr);
            if (!Path->Components.empty())
            {
                return bufferOwnerField(Session, Value) ? Value : nullptr;
            }
            const auto It = State.FullBuffers.find(*Path);
            return It == State.FullBuffers.end() ? nullptr : It->second;
        }

        void invalidateBuffer(FlowState& State, const hir::HirExpr* Value)
        {
            if (const auto Path = bufferPath(bufferSource(Value)))
            {
                State.FullBuffers.erase(*Path);
                if (!Path->Components.empty())
                {
                    State.InvalidBuffers.insert(*Path);
                }
            }
        }

        bool bindBuffer(SemaSession& Session, FlowState& State, const ObjectPath& Destination, const hir::HirExpr* Value, bool EmitDiags)
        {
            INK_RETURN_IF(!Value, true);
            const auto& Type = Session.typeTable().get(Value->type());
            INK_RETURN_IF(Type.Kind != hir::SemTypeKind::Slice || Type.IsConstQual, true);
            const auto* Origin = fullBuffer(Session, State, Value);
            if (Origin)
            {
                invalidateBuffer(State, Value);
                State.InvalidBuffers.erase(Destination);
                State.FullBuffers.insert_or_assign(Destination, Origin);
            }
            else
            {
                State.FullBuffers.erase(Destination);
                if (!Destination.Components.empty() && EmitDiags)
                {
                    Session.diagEmitter().reportError<core::DiagnosticKind::SemaInvalidBufferTakeSource>(Value->source(), Value->span(), "a private owning field requires a complete allocBuffer allocation");
                    return false;
                }
            }
            return true;
        }

        bool verifyBuffersRestored(SemaSession& Session, const FlowState& State, core::SourceId Source, core::SourceRange Span)
        {
            INK_RETURN_IF(State.IsDiverged || State.InvalidBuffers.empty(), true);
            Session.diagEmitter().reportError<core::DiagnosticKind::SemaInvalidBufferTakeSource>(Source, Span, "an owning field was released or transferred without restoring its allocation");
            return false;
        }
    } // namespace

    SlotState FlowState::joinSlot(SlotState Left, SlotState Right) noexcept
    {
        INK_RETURN_IF(Left == Right, Left);
        INK_RETURN_IF(Left == SlotState::MaybeInitialized || Right == SlotState::MaybeInitialized, SlotState::MaybeInitialized);
        INK_RETURN_IF(Left == SlotState::Initialized || Right == SlotState::Initialized, SlotState::MaybeInitialized);
        return SlotState::DeadAfterMaybeInit;
    }

    FlowState FlowState::join(const FlowState& Left, const FlowState& Right)
    {
        INK_RETURN_IF(Left.IsDiverged && Right.IsDiverged, Left);
        INK_RETURN_IF(Left.IsDiverged, Right);
        INK_RETURN_IF(Right.IsDiverged, Left);

        FlowState Out;
        Out.IsDiverged = false;
        for (const auto& [Path, Origin] : Left.FullBuffers)
        {
            if (const auto It = Right.FullBuffers.find(Path); It != Right.FullBuffers.end() && It->second == Origin)
            {
                Out.FullBuffers.emplace(Path, Origin);
            }
        }
        Out.InvalidBuffers = Left.InvalidBuffers;
        Out.InvalidBuffers.insert(Right.InvalidBuffers.begin(), Right.InvalidBuffers.end());
        Out.GuardOwners = Left.GuardOwners;
        for (const auto& [Guard, Mutexes] : Right.GuardOwners)
        {
            Out.GuardOwners[Guard].insert(Mutexes.begin(), Mutexes.end());
        }
        Out.PendingLoopMoves = Left.PendingLoopMoves;
        Out.PendingLoopMoves.insert(Right.PendingLoopMoves.begin(), Right.PendingLoopMoves.end());
        // A transferred owner keeps its destructor facts only on the edges
        // where it is still live. The receiving slot has its own facts.
        const auto MergeBorrows = [&](const FlowState& Input)
        {
            for (const auto& [Slot, Alternatives] : Input.Borrows)
            {
                for (const auto& Fact : Alternatives)
                {
                    if (!Fact.CleanupAccess || Input.LocalSlotStates[Slot] == SlotState::Initialized || Input.LocalSlotStates[Slot] == SlotState::MaybeInitialized)
                    {
                        Out.Borrows[Slot].insert(Fact);
                    }
                }
            }
        };
        MergeBorrows(Left);
        MergeBorrows(Right);
        const auto MergeLocations = [](AddressTable& Into, const AddressTable& From)
        {
            for (const auto& [Slot, Addresses] : From)
            {
                Into[Slot].insert(Addresses.begin(), Addresses.end());
            }
        };
        Out.Addresses = Left.Addresses;
        MergeLocations(Out.Addresses, Right.Addresses);
        Out.RelatedAddresses = Left.RelatedAddresses;
        for (const auto& [Slot, Origins] : Right.RelatedAddresses)
        {
            for (const auto& [Path, Related] : Origins)
            {
                MergeLocations(Out.RelatedAddresses[Slot][Path], Related);
            }
        }
        Out.PendingRestorations = Left.PendingRestorations;
        for (const auto& [Check, Related] : Right.PendingRestorations)
        {
            MergeLocations(Out.PendingRestorations[Check], Related);
        }
        std::ranges::set_intersection(Left.ManuallyDestroyed, Right.ManuallyDestroyed, std::inserter(Out.ManuallyDestroyed, Out.ManuallyDestroyed.end()));
        Out.SourceBorrows = Left.SourceBorrows;
        for (const auto& [Path, Related] : Right.SourceBorrows)
        {
            MergeLocations(Out.SourceBorrows[Path], Related);
        }
        Out.LocalSlotStates.resize(Left.LocalSlotStates.size());
        for (std::size_t I = 0; I < Left.LocalSlotStates.size(); ++I)
        {
            Out.LocalSlotStates[I] = joinSlot(Left.LocalSlotStates[I], Right.LocalSlotStates[I]);
        }
        INK_CHECK(Left.ConstructorFields.size() == Right.ConstructorFields.size());
        Out.ConstructorFields.reserve(Left.ConstructorFields.size());
        for (std::size_t I = 0; I < Left.ConstructorFields.size(); ++I)
        {
            Out.ConstructorFields.push_back(joinSlot(Left.ConstructorFields[I], Right.ConstructorFields[I]));
        }
        return Out;
    }

    void FlowAnalyzer::JumpTargets::record(std::uint32_t TargetId, const FlowState& State)
    {
        INK_RETURN_IF(State.IsDiverged);
        const auto [It, Inserted] = States.try_emplace(TargetId, State);
        if (!Inserted)
        {
            It->second = FlowState::join(It->second, State);
        }
    }

    void FlowAnalyzer::JumpTargets::consume(std::uint32_t TargetId, FlowState& State)
    {
        if (const auto It = States.find(TargetId); It != States.end())
        {
            State = FlowState::join(State, It->second);
            States.erase(It);
        }
    }

    void FlowAnalyzer::JumpAccumulator::merge(const JumpAccumulator& Other)
    {
        for (const auto& [Id, State] : Other.Breaks.States)
        {
            Breaks.record(Id, State);
        }
        for (const auto& [Id, State] : Other.Continues.States)
        {
            Continues.record(Id, State);
        }
    }

    FlowAnalyzer::FlowAnalyzer(SemaSession& Session, ProtocolLookup Lookup, BodyLookup ReadBody)
        : Session(Session),
          QueryProtocol(std::move(Lookup)),
          LookupBody(std::move(ReadBody))
    {
    }

    bool FlowAnalyzer::analyzeFunction(hir::MutableHirFuncBody& MutableBody, const std::function<bool(std::uint64_t)>& OriginalInitialized)
    {
        Body = &MutableBody;
        ActiveScope = MutableBody.paramCleanupScope();
        BodyResultType = MutableBody.coroutineInfo() ? MutableBody.coroutineInfo()->BodyResultType : MutableBody.header().Signature.ReturnType;
        RecordedSuspensions.assign(MutableBody.suspendPointCount(), {});
        DeferEnds.assign(MutableBody.scopeCount(), 0U);
        HadError = false;
        ActiveLoops.clear();
        DeferBoundaries.clear();
        ReportedAliasUses.clear();
        CheckingExitBorrows = false;
        FixedAddresses.clear();
        enterAssignmentMethod();
        BoundSlots.clear();
        ActiveCallBorrows.clear();
        LoopSummaries.clear();
        SlotsByScope.assign(MutableBody.scopeCount(), {});
        ReachedAssigns.clear();

        const std::uint32_t SlotCount = MutableBody.slotCount();
        Slots.assign(SlotCount, SlotMetaState{});

        LintSnapshotGuard LintGuard(Session.lintScopes(), MutableBody.header().InheritedAllowLintMask);

        ConstructorSelf = {};
        ConstructedType = {};
        const auto* Owner = Session.findLoadedDeclHeader(MutableBody.header().OwnerDef);
        FlowState Entry;
        Entry.LocalSlotStates.assign(SlotCount, SlotState::Uninitialized);
        for (std::uint32_t I = 0; I < SlotCount; ++I)
        {
            const hir::LocalSlotId SlotId{I};
            const hir::HirLocalSlot& Slot = MutableBody.slot(SlotId);
            Slots[I].AllocatedDropFlag = Slot.DropFlag;
            if (Owner && Owner->Kind == SemDeclKind::Constructor && Slot.Kind == hir::LocalSlotKind::ReceiverSelf)
            {
                ConstructorSelf = SlotId;
                ConstructedType = Session.typeTable().get(Slot.Type).ElementType;
                const auto* Info = Session.layoutTable().findNominalInfo(ConstructedType);
                INK_RETURN_IF(!Info, false);
                Entry.ConstructorFields.assign(Info->Fields.size(), SlotState::Uninitialized);
            }
            if (Slot.Kind != hir::LocalSlotKind::OuterComptimeVar && Slot.DeclarationScope.valid() && Slot.DeclarationScope.Index < SlotsByScope.size())
            {
                SlotsByScope[Slot.DeclarationScope.Index].push_back(SlotId);
            }
            if (Slot.Kind == hir::LocalSlotKind::Param || Slot.Kind == hir::LocalSlotKind::ReceiverSelf || Slot.Kind == hir::LocalSlotKind::ClosureEnv || Slot.Kind == hir::LocalSlotKind::OuterComptimeVar)
            {
                if (Slot.Kind != hir::LocalSlotKind::OuterComptimeVar || !OriginalInitialized || OriginalInitialized(Slot.OuterComptimeVarKey))
                {
                    Entry.LocalSlotStates[I] = SlotState::Initialized;
                }
                Slots[I].ReadOrBorrowed = true;
            }
            else if (Slot.Kind == hir::LocalSlotKind::SretTarget)
            {
                Slots[I].ReadOrBorrowed = true;
            }
        }

        JumpAccumulator Jumps;
        FlowState ExitState = Entry;
        if (const hir::HirBlockStmt* Root = MutableBody.rootBlock())
        {
            collectBorrowRequirements(*Root);
            analyzeBlock(Root, ExitState, Jumps, true);
            if (Root->Scope != Body->paramCleanupScope())
            {
                applyScopeExit(Body->paramCleanupScope(), {}, ExitState, Root->span(), true);
            }
            verifyAssignmentExit(ExitState, Root->span());
            verifyConstructorExit(ExitState, Root->span());
            HadError |= !verifyBuffersRestored(Session, ExitState, Root->source(), Root->span());
            INK_RETURN_IF(Session.options().Cancel.isCancelled(), false);
        }

        // Patch all unreachable assignments explicitly to AssignmentMode::Unreachable.
        for (const hir::HirAssignStmt* Assign : MutableBody.assignStmts())
        {
            if (Assign != nullptr && !ReachedAssigns.contains(Assign))
            {
                MutableBody.patchAssignStmt(Assign, hir::AssignmentMode::Unreachable, hir::AssignmentPlan{}, Assign->StmtTemporaries);
            }
            else if (Assign && Assign->Target && Assign->Target->kind() == hir::HirExprKind::SlotRef)
            {
                // A later control-flow join may have allocated this slot's
                // flag after an earlier assignment was already patched.
                const auto Slot = hir::cast<hir::HirSlotRefExpr>(Assign->Target)->Slot;
                const auto Flag = MutableBody.slot(Slot).DropFlag;
                if (Flag.valid() && !Assign->Plan.TargetDropFlag.valid())
                {
                    auto Plan = Assign->Plan;
                    Plan.TargetDropFlag = Flag;
                    MutableBody.patchAssignStmt(Assign, Assign->Mode, Plan, Assign->StmtTemporaries);
                }
            }
        }

        // Prepend drop-flag reset statements for loop-declared slots that received a drop flag.
        for (std::uint32_t I = 0; I < SlotCount; ++I)
        {
            const SlotMetaState& SlotStateMeta = Slots[I];
            if (SlotStateMeta.AllocatedDropFlag.valid() && SlotStateMeta.LoopDepth != 0U && !std::holds_alternative<std::monostate>(SlotStateMeta.Host))
            {
                const hir::HirLocalSlot& Slot = MutableBody.slot(hir::LocalSlotId{I});
                const hir::HirStmt* ResetStmt = MutableBody.buildSetDropFlag(SlotStateMeta.AllocatedDropFlag, false, Slot.Source, Slot.Span, Slot.Origin);
                if (const auto* BlockHost = std::get_if<const hir::HirBlockStmt*>(&SlotStateMeta.Host); BlockHost != nullptr && *BlockHost != nullptr)
                {
                    MutableBody.prependStmtToBlock(*BlockHost, ResetStmt);
                }
                else if (const auto* ForHost = std::get_if<const hir::HirForClassicStmt*>(&SlotStateMeta.Host); ForHost != nullptr && *ForHost != nullptr)
                {
                    MutableBody.prependStmtToForInit(*ForHost, ResetStmt);
                }
                else if (const auto* SwHost = std::get_if<const hir::HirSwitchStmt*>(&SlotStateMeta.Host); SwHost != nullptr && *SwHost != nullptr)
                {
                    MutableBody.prependStmtToSwitchInit(*SwHost, ResetStmt);
                }
            }
        }

        // The backwards pass sees final assignment choices and loop flag resets.
        finalizeSuspensions();

        // Check function fallthrough & #[noreturn].
        const std::string FuncName = [&]() -> std::string
        {
            if (const SemDeclHeader* H = Session.findLoadedDeclHeader(MutableBody.header().OwnerDef); H != nullptr && H->Name != core::NAME_None)
            {
                return std::string(core::NamePool::instance().text(H->Name));
            }
            return "<function>";
        }();

        if (!ExitState.IsDiverged)
        {
            if (MutableBody.header().IsNoReturn)
            {
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaNoreturnFunctionFallsThrough>(MutableBody.header().Source, MutableBody.header().Span, FuncName);
                HadError = true;
            }
            else if (BodyResultType != Session.typeTable().builtinVoid() && BodyResultType != Session.typeTable().builtinError())
            {
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaNonVoidFunctionMissingReturn>(MutableBody.header().Source, MutableBody.header().Span, FuncName);
                HadError = true;
            }
        }

        // Emit INK-S9001 unused variable warnings for reachable named local variables never read or borrowed.
        for (std::uint32_t I = 0; I < SlotCount; ++I)
        {
            const hir::HirLocalSlot& Slot = MutableBody.slot(hir::LocalSlotId{I});
            const SlotMetaState& Meta = Slots[I];
            if (Slot.Kind == hir::LocalSlotKind::LocalVar && Slot.Name != core::NAME_None && !Meta.ReadOrBorrowed && Meta.ScopeEntered && !Meta.UnreachableInit)
            {
                const AllowScopeGuard SlotAllowGuard(Session.lintScopes(), Slot.AllowLintMask);
                const std::string NameStr(core::NamePool::instance().text(Slot.Name));
                Session.diagEmitter().reportWarning<core::DiagnosticKind::SemaWarnUnusedVariable>(Slot.Source, Slot.Span, NameStr);
            }
        }

        Body = nullptr;
        return !HadError;
    }

    hir::DropFlagId FlowAnalyzer::ensureDropFlag(hir::LocalSlotId Slot)
    {
        if (!Slots[Slot.Index].AllocatedDropFlag.valid())
        {
            Slots[Slot.Index].AllocatedDropFlag = Body->allocateDropFlagForSlot(Slot);
        }
        return Slots[Slot.Index].AllocatedDropFlag;
    }

    bool FlowAnalyzer::isDeclaredWithin(hir::LocalSlotId Slot, hir::CleanupScopeId Boundary) const
    {
        for (auto Scope = Body->slot(Slot).DeclarationScope; Scope.valid(); Scope = Body->scope(Scope).Parent)
        {
            INK_RETURN_IF(Scope == Boundary, true);
        }
        return false;
    }

    bool FlowAnalyzer::recordDeferOuterCapture(hir::LocalSlotId Slot)
    {
        bool ReportedError = false;
        for (DeferBoundary& Boundary : DeferBoundaries)
        {
            if (isDeclaredWithin(Slot, Boundary.Scope))
            {
                continue;
            }
            if (Boundary.RegistrationSnapshot != nullptr && Slot.Index < Boundary.RegistrationSnapshot->LocalSlotStates.size() && Boundary.RegistrationSnapshot->LocalSlotStates[Slot.Index] != SlotState::Initialized)
            {
                if (Boundary.ReportedUninitCaptures.insert(Slot.Index).second && Boundary.Registration != nullptr)
                {
                    const auto& SlotMeta = Body->slot(Slot);
                    const std::string Name = SlotMeta.Name != core::NAME_None ? std::string(core::NamePool::instance().text(SlotMeta.Name)) : std::string("<slot>");
                    Session.diagEmitter().reportError<core::DiagnosticKind::SemaDeferBindsUninitializedVar>(Boundary.Registration->source(), Boundary.Registration->span(), Name);
                    HadError = true;
                }
                ReportedError = true;
            }
            else if (Boundary.Registration != nullptr)
            {
                Boundary.CapturedOuterSlots.push_back(Slot);
            }
        }
        return ReportedError;
    }

    void FlowAnalyzer::analyzeSlotUse(const hir::HirExpr& Expr, hir::LocalSlotId Slot, FlowState& State, bool EmitDiags)
    {
        INK_RETURN_IF(!Slot.valid() || Slot.Index >= State.LocalSlotStates.size());
        const bool IsMove = Expr.kind() == hir::HirExprKind::MoveSlot && hir::cast<hir::HirMoveSlotExpr>(&Expr)->PartialMovePath.empty();
        auto& Current = State.LocalSlotStates[Slot.Index];
        if (EmitDiags)
        {
            Slots[Slot.Index].ReadOrBorrowed = true;
            const bool ReportedDeferCaptureError = !DeferBoundaries.empty() && recordDeferOuterCapture(Slot);
            if (ReportedDeferCaptureError)
            {
                // Already diagnosed as defer capturing an uninitialized outer binding.
            }
            else if (Current != SlotState::Initialized)
            {
                diagnoseSlotReadState(Slot, Current, Expr.source(), Expr.span());
            }
            else if (IsMove && std::ranges::contains(ActiveCallBorrows, Slot))
            {
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaCallArgBorrowMoveConflict>(Expr.source(), Expr.span(), core::NamePool::instance().text(Body->slot(Slot).Name));
                HadError = true;
            }
            else if (IsMove && !DeferBoundaries.empty() && !isDeclaredWithin(Slot, DeferBoundaries.back().Scope))
            {
                const std::string Name(core::NamePool::instance().text(Body->slot(Slot).Name));
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaDeferMovesOuterVar>(Expr.source(), Expr.span(), Name);
                HadError = true;
            }
            else if (IsMove && Slots[Slot.Index].ActiveDefer != nullptr)
            {
                const auto* Binding = Slots[Slot.Index].ActiveDefer;
                const core::DiagnosticRelatedInformation Note{core::DiagnosticRelatedKind::DeferBoundHere, Binding->source(), Binding->span(), {}};
                const std::string Name(core::NamePool::instance().text(Body->slot(Slot).Name));
                Session.diagEmitter().emitError<core::DiagnosticKind::SemaMoveDeferBoundVar>(Expr.source(), Expr.span(), {&Note, 1U}, Name);
                HadError = true;
            }
        }
        if (IsMove)
        {
            invalidateBorrows(ObjectPath{.Slot = Slot}, Expr, State, true);
            for (std::size_t Depth = Slots[Slot.Index].LoopDepth; Depth < ActiveLoops.size(); ++Depth)
            {
                State.PendingLoopMoves.emplace(ActiveLoops[Depth], Slot.Index);
            }
            Current = SlotState::MovedFrom;
        }
    }

    void FlowAnalyzer::diagnoseSlotReadState(hir::LocalSlotId Slot, SlotState State, core::SourceId Source, core::SourceRange Span)
    {
        const hir::HirLocalSlot& SlotMeta = Body->slot(Slot);
        const std::string NameStr = SlotMeta.Name != core::NAME_None ? std::string(core::NamePool::instance().text(SlotMeta.Name)) : std::string("<slot>");
        if (State == SlotState::Uninitialized)
        {
            Session.diagEmitter().reportError<core::DiagnosticKind::SemaUseOfUninitializedVar>(Source, Span, NameStr);
        }
        else if (State == SlotState::MovedFrom || State == SlotState::DeadAfterMaybeInit)
        {
            Session.diagEmitter().reportError<core::DiagnosticKind::SemaUseAfterMove>(Source, Span, NameStr);
        }
        else
        {
            Session.diagEmitter().reportError<core::DiagnosticKind::SemaUseOfMaybeInitializedVar>(Source, Span, NameStr);
        }
        HadError = true;
    }

    void FlowAnalyzer::analyzeBlock(const hir::HirBlockStmt* Block, FlowState& State, JumpAccumulator& Jumps, bool EmitDiags, const hir::HirExpr* Result, std::vector<const hir::HirSlotRefExpr*>* AssignmentBases)
    {
        INK_RETURN_IF(Block == nullptr);
        const auto Parent = ActiveScope;
        ActiveScope = Block->Scope;
        enterScope(Block->Scope, State, Block);
        const auto BindingBase = BoundSlots.size();
        const auto BorrowBase = ActiveCallBorrows.size();
        bool ReportedUnreachableInBlock = false;
        const hir::HirStmt* DivergedAtStmt = nullptr;
        std::size_t Index = 0;
        for (const hir::HirStmt* Stmt : Body->blockStatements(Block))
        {
            if (Session.pollStatementCancellation(Index++))
            {
                break;
            }
            if (Stmt == nullptr)
            {
                continue;
            }
            if (State.IsDiverged)
            {
                if (EmitDiags)
                {
                    if (Stmt->kind() == hir::HirStmtKind::SlotInit)
                    {
                        const auto* Init = static_cast<const hir::HirSlotInitStmt*>(Stmt);
                        if (Init->Slot.valid() && Init->Slot.Index < Slots.size())
                        {
                            Slots[Init->Slot.Index].UnreachableInit = true;
                        }
                    }
                    if (!ReportedUnreachableInBlock)
                    {
                        Session.diagEmitter().reportWarning<core::DiagnosticKind::SemaWarnUnreachableCode>(Stmt->source(), Stmt->span());
                        ReportedUnreachableInBlock = true;
                    }
                }
                continue;
            }
            analyzeStmt(Stmt, State, Jumps, EmitDiags);
            if (const auto End = ExpiringBorrowSlots.find(Stmt); End != ExpiringBorrowSlots.end())
            {
                for (const auto Slot : End->second)
                {
                    State.Borrows.erase(Slot);
                    forgetLocation(Slot, State);
                }
            }
            if (State.IsDiverged && DivergedAtStmt == nullptr)
            {
                DivergedAtStmt = Stmt;
            }
        }
        if (EmitDiags && DivergedAtStmt != nullptr && !Session.options().Cancel.isCancelled() && DivergedAtStmt->span().isValid() && Block->Scope.valid() && Block->Scope.Index < SlotsByScope.size())
        {
            const std::size_t DivergedEnd = DivergedAtStmt->span().getEnd().getByteOffset();
            for (const hir::LocalSlotId Slot : SlotsByScope[Block->Scope.Index])
            {
                const hir::HirLocalSlot& SlotMeta = Body->slot(Slot);
                if (SlotMeta.Kind == hir::LocalSlotKind::LocalVar && SlotMeta.Source == DivergedAtStmt->source() && SlotMeta.Span.isValid() && SlotMeta.Span.getBegin().getByteOffset() >= DivergedEnd)
                {
                    Slots[Slot.Index].UnreachableInit = true;
                }
            }
        }

        // A statement expression yields its value while its block locals are
        // still alive. A builder's finish call can use the builder slot here.
        if (Result && !State.IsDiverged)
        {
            analyzeExpr(Result, State, EmitDiags, AssignmentBases);
        }
        ActiveCallBorrows.resize(BorrowBase);
        if (Block->Scope.valid())
        {
            applyScopeExit(Block->Scope, Body->scope(Block->Scope).Parent, State, Block->span(), EmitDiags);
        }
        ActiveScope = Parent;
        // Each defer only adds bindings not already protected by an enclosing scope.
        while (BoundSlots.size() > BindingBase)
        {
            Slots[BoundSlots.back().Index].ActiveDefer = nullptr;
            BoundSlots.pop_back();
        }
        if (Block->BreakTargetId != 0U)
        {
            Jumps.Breaks.consume(Block->BreakTargetId, State);
        }
    }

    void FlowAnalyzer::enterScope(hir::CleanupScopeId Scope, FlowState& State, DeclaringHost Host)
    {
        if (Scope.valid() && Scope.Index < SlotsByScope.size())
        {
            DeferEnds[Scope.Index] = 0U;
            for (const hir::LocalSlotId Slot : SlotsByScope[Scope.Index])
            {
                State.LocalSlotStates[Slot.Index] = SlotState::Uninitialized;
                SlotMetaState& Meta = Slots[Slot.Index];
                Meta.ScopeEntered = true;
                Meta.LoopDepth = static_cast<std::uint32_t>(ActiveLoops.size());
                Meta.Host = Host;
            }
        }
    }

    void FlowAnalyzer::analyzeLoop(const hir::HirStmt* Loop, std::uint32_t Target, const hir::HirExpr* Cond, bool AlwaysTrue, const hir::HirBlockStmt* LoopBody, const hir::HirBlockStmt* Step, bool PostTest, FlowState& State, JumpAccumulator& Jumps, bool EmitDiags)
    {
        if (EmitDiags)
        {
            checkCasRetry(Cond, LoopBody, Step);
        }
        LoopSummary& Summary = LoopSummaries[Loop];
        const auto Apply = [&]()
        {
            State = Summary.Exit;
            Jumps.merge(Summary.Jumps);
        };
        const bool Cached = Summary.Valid && Summary.Entry == State;
        if (Cached && !EmitDiags)
        {
            Apply();
            return;
        }

        ActiveLoops.push_back(Target);
        const bool AddedDeferTarget = !DeferBoundaries.empty() && DeferBoundaries.back().LocalTargets.insert(Target).second;
        if (!Cached)
        {
            Summary.Entry = State;
            Summary.Head = State;
        }
        // Each slot rises at most twice. The independent lifetime sets also
        // grow monotonically, but their bound is the number of static paths.
        std::size_t Budget = (State.LocalSlotStates.size() + State.ConstructorFields.size()) * 2U + 1U;
        bool Formal = Cached;
        const auto LoopCondTemporaries = [&]() -> std::span<const hir::StmtTemporaryCleanup>
        {
            if (const auto* While = hir::dynCast<hir::HirWhileStmt>(Loop))
            {
                return While->CondTemporaries;
            }
            if (const auto* DoW = hir::dynCast<hir::HirDoWhileStmt>(Loop))
            {
                return DoW->CondTemporaries;
            }
            if (const auto* For = hir::dynCast<hir::HirForClassicStmt>(Loop))
            {
                return For->CondTemporaries;
            }
            return {};
        }();
        const auto CleanupTempGuards = [&](std::span<const hir::StmtTemporaryCleanup> Temps, FlowState& Cur, bool Diag)
        {
            for (auto I = Temps.size(); I > 0U && !Cur.IsDiverged; --I)
            {
                checkGuardCleanup(Temps[I - 1U].Slot, Cur, Diag);
            }
        };
        while (!Session.options().Cancel.isCancelled())
        {
            JumpAccumulator Local;
            FlowState BodyState = Summary.Head;
            if (!PostTest)
            {
                analyzeExpr(Cond, BodyState, Formal);
                CleanupTempGuards(LoopCondTemporaries, BodyState, Formal);
            }
            FlowState Exit = BodyState;
            if (!BodyState.IsDiverged)
            {
                analyzeBlock(LoopBody, BodyState, Local, Formal);
            }
            Local.Continues.consume(Target, BodyState);
            if (Step && !BodyState.IsDiverged)
            {
                finishLoopEdge(Target, BodyState, Step->span(), Formal);
            }
            if (PostTest)
            {
                analyzeExpr(Cond, BodyState, Formal);
                CleanupTempGuards(LoopCondTemporaries, BodyState, Formal);
                Exit = BodyState;
            }
            else if (Step != nullptr && !BodyState.IsDiverged)
            {
                analyzeBlock(Step, BodyState, Local, Formal);
            }
            finishLoopEdge(Target, BodyState, Loop->span(), Formal);
            if (!Formal)
            {
                FlowState Next = FlowState::join(Summary.Head, BodyState);
                if (Next != Summary.Head)
                {
                    if (Next.LocalSlotStates != Summary.Head.LocalSlotStates || Next.ConstructorFields != Summary.Head.ConstructorFields)
                    {
                        INK_PANIC_IF(--Budget == 0U, "loop flow lattice failed to converge");
                    }
                    Summary.Head = std::move(Next);
                    continue;
                }
                if (EmitDiags)
                {
                    Formal = true;
                    continue;
                }
            }
            if (AlwaysTrue)
            {
                Exit.IsDiverged = true;
            }
            Local.Breaks.consume(Target, Exit);
            // A break and a jump to an enclosing construct leave this loop.
            // Its moves still matter for any enclosing loop tracking the slot.
            finishLoopEdge(Target, Exit, {}, false);
            for (auto* Escapes : {&Local.Continues, &Local.Breaks})
            {
                for (auto& [Id, Edge] : Escapes->States)
                {
                    finishLoopEdge(Target, Edge, {}, false);
                }
            }
            Summary.Exit = std::move(Exit);
            Summary.Jumps = std::move(Local);
            Summary.Valid = true;
            Apply();
            break;
        }
        if (AddedDeferTarget)
        {
            DeferBoundaries.back().LocalTargets.erase(Target);
        }
        ActiveLoops.pop_back();
    }

    void FlowAnalyzer::finishLoopEdge(std::uint32_t Target, FlowState& State, core::SourceRange Span, bool Diagnose)
    {
        auto It = State.PendingLoopMoves.lower_bound({Target, 0U});
        while (It != State.PendingLoopMoves.end() && It->first == Target)
        {
            if (Diagnose && !State.IsDiverged)
            {
                const auto& Slot = Body->slot(hir::LocalSlotId{It->second});
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaMoveInLoopWithoutReinit>(Body->header().Source, Span, core::NamePool::instance().text(Slot.Name));
                HadError = true;
            }
            It = State.PendingLoopMoves.erase(It);
        }
    }

    void FlowAnalyzer::analyzeStmt(const hir::HirStmt* Stmt, FlowState& State, JumpAccumulator& Jumps, bool EmitDiags)
    {
        INK_RETURN_IF(Stmt == nullptr || State.IsDiverged);

        switch (Stmt->kind())
        {
        case hir::HirStmtKind::Block:
            analyzeBlock(static_cast<const hir::HirBlockStmt*>(Stmt), State, Jumps, EmitDiags);
            break;

        case hir::HirStmtKind::SlotInit:
            {
                const auto* Init = static_cast<const hir::HirSlotInitStmt*>(Stmt);
                if (Init->InitValue != nullptr)
                {
                    if (Init->Slot.valid())
                    {
                        transferGuard(ObjectPath{.Slot = Init->Slot}, Init->InitValue, State);
                    }
                    const bool Bound = analyzeBindingValue(Init->Slot, Init->InitValue, State, EmitDiags);
                    if (!State.IsDiverged && Init->Slot.valid())
                    {
                        if (checksBuffers(Session, Body->header().OwnerDef))
                        {
                            HadError |= !bindBuffer(Session, State, ObjectPath{.Slot = Init->Slot}, Init->InitValue, EmitDiags);
                        }
                        State.LocalSlotStates[Init->Slot.Index] = SlotState::Initialized;
                        if (!Bound)
                        {
                            recordBorrow(Init->Slot, Init->InitValue, State);
                        }
                        if (EmitDiags && Init->RetainDirectBorrow)
                        {
                            retainCallBorrow(hir::cast<hir::HirBindRefExpr>(Init->InitValue)->TargetPlace);
                        }
                        const auto& Local = Body->slot(Init->Slot);
                        if (!Local.IsMutable || Local.IsReferenceBinding)
                        {
                            if (auto Address = resolveFixedAddress(Init->InitValue))
                            {
                                FixedAddresses.insert_or_assign(Init->Slot.Index, std::move(*Address));
                            }
                        }
                        if (AssignmentSource.valid())
                        {
                            recordAssignmentWrite(ObjectPath{.Slot = Init->Slot}, Init->InitValue, State);
                        }
                    }
                    for (auto I = Init->StmtTemporaries.size(); I > 0U && !State.IsDiverged; --I)
                    {
                        checkGuardCleanup(Init->StmtTemporaries[I - 1U].Slot, State, EmitDiags);
                    }
                }
                break;
            }

        case hir::HirStmtKind::Assign:
            {
                const auto& Assign = static_cast<const hir::HirAssignStmt&>(*Stmt);
                analyzeAssignment(Assign, State, EmitDiags);
                for (auto I = Assign.StmtTemporaries.size(); I > 0U && !State.IsDiverged; --I)
                {
                    checkGuardCleanup(Assign.StmtTemporaries[I - 1U].Slot, State, EmitDiags);
                }
                break;
            }

        case hir::HirStmtKind::Expr:
            {
                const auto* ExprStmt = static_cast<const hir::HirExprStmt*>(Stmt);
                analyzeExpr(ExprStmt->Expr, State, EmitDiags);
                for (auto I = ExprStmt->StmtTemporaries.size(); I > 0U && !State.IsDiverged; --I)
                {
                    checkGuardCleanup(ExprStmt->StmtTemporaries[I - 1U].Slot, State, EmitDiags);
                }
                break;
            }

        case hir::HirStmtKind::If:
            {
                const auto* If = static_cast<const hir::HirIfStmt*>(Stmt);
                analyzeExpr(If->Cond, State, EmitDiags);
                for (auto I = If->CondTemporaries.size(); I > 0U && !State.IsDiverged; --I)
                {
                    checkGuardCleanup(If->CondTemporaries[I - 1U].Slot, State, EmitDiags);
                }
                if (State.IsDiverged)
                {
                    break;
                }
                FlowState ThenState = State;
                FlowState ElseState = State;
                if (!State.GuardOwners.empty())
                {
                    const auto* Condition = If->Cond;
                    const auto* Unary = hir::dynCast<hir::HirUnaryArithExpr>(Condition);
                    const bool Negated = Unary && Unary->Op == hir::HirUnaryOpKind::LogicalNot;
                    const auto* Test = hir::dynCast<hir::HirCallExpr>(Negated ? Unary->Operand : Condition);
                    const auto* Target = Test ? Test->directTarget() : nullptr;
                    const auto* Method = Target ? Session.findLoadedDeclHeader(Target->Callee) : nullptr;
                    if (Method && Target->Receiver && Session.wellKnownItems().identify(Method->OwnerDef) == WellKnownItemKind::OptionalType && core::NamePool::instance().text(Method->Name) == "hasValue")
                    {
                        if (const auto Owner = resolveFixedAddress(Target->Receiver))
                        {
                            (Negated ? ThenState : ElseState).GuardOwners.erase(*Owner);
                        }
                    }
                }
                analyzeBlock(If->ThenBlock, ThenState, Jumps, EmitDiags);
                if (If->ElseBlock != nullptr)
                {
                    analyzeBlock(If->ElseBlock, ElseState, Jumps, EmitDiags);
                }
                State = FlowState::join(ThenState, ElseState);
                break;
            }

        case hir::HirStmtKind::While:
            {
                const auto* While = static_cast<const hir::HirWhileStmt*>(Stmt);
                analyzeLoop(Stmt, While->LoopTargetId, While->Cond, While->CondIsLiteralTrue, While->BodyBlock, nullptr, false, State, Jumps, EmitDiags);
                break;
            }
        case hir::HirStmtKind::DoWhile:
            {
                const auto* DoW = static_cast<const hir::HirDoWhileStmt*>(Stmt);
                analyzeLoop(Stmt, DoW->LoopTargetId, DoW->Cond, DoW->CondIsLiteralTrue, DoW->BodyBlock, nullptr, true, State, Jumps, EmitDiags);
                break;
            }
        case hir::HirStmtKind::ForClassic:
            {
                const auto* For = hir::cast<hir::HirForClassicStmt>(Stmt);
                const auto Parent = ActiveScope;
                if (For->InitScope.valid())
                {
                    ActiveScope = For->InitScope;
                }
                if (analyzeInitializers(For->InitScope, For->InitStmts, For, State, Jumps, EmitDiags))
                {
                    analyzeLoop(Stmt, For->LoopTargetId, For->Cond, For->Cond == nullptr || For->CondIsLiteralTrue, For->BodyBlock, For->StepBlock, false, State, Jumps, EmitDiags);
                    if (For->InitScope.valid())
                    {
                        applyScopeExit(For->InitScope, Body->scope(For->InitScope).Parent, State, For->span(), EmitDiags);
                    }
                }
                ActiveScope = Parent;
                break;
            }
        case hir::HirStmtKind::Switch:
            {
                const auto Parent = ActiveScope;
                analyzeSwitch(static_cast<const hir::HirSwitchStmt&>(*Stmt), State, Jumps, EmitDiags);
                ActiveScope = Parent;
                break;
            }

        case hir::HirStmtKind::Yield:
            {
                const auto& Yield = *hir::cast<hir::HirYieldStmt>(Stmt);
                analyzeExpr(Yield.Value, State, EmitDiags);
                if (EmitDiags && !State.IsDiverged)
                {
                    recordSuspension(Yield.SuspendId, State, Yield.span());
                    FlowState Destruction = State;
                    for (auto I = Yield.StmtTemporaries.size(); I > 0U && !Destruction.IsDiverged; --I)
                    {
                        checkGuardCleanup(Yield.StmtTemporaries[I - 1U].Slot, Destruction, true);
                    }
                    applyScopeExit(ActiveScope, {}, Destruction, Yield.span(), true);
                }
                for (auto I = Yield.StmtTemporaries.size(); I > 0U && !State.IsDiverged; --I)
                {
                    checkGuardCleanup(Yield.StmtTemporaries[I - 1U].Slot, State, EmitDiags);
                }
                break;
            }
        case hir::HirStmtKind::Return:
            analyzeReturn(static_cast<const hir::HirReturnStmt&>(*Stmt), State, EmitDiags);
            break;

        case hir::HirStmtKind::Break:
        case hir::HirStmtKind::Continue:
            analyzeJump(static_cast<const hir::HirJumpStmt&>(*Stmt), State, Jumps, EmitDiags);
            break;

        case hir::HirStmtKind::DeferReg:
            {
                const auto& Reg = static_cast<const hir::HirDeferRegStmt&>(*Stmt);
                DeferEnds[Reg.Scope.Index] = Reg.ActionIndex + 1U;
                if (EmitDiags)
                {
                    analyzeDeferRegistration(Reg, State);
                }
            }
            break;

        case hir::HirStmtKind::Unreachable:
            State.IsDiverged = true;
            break;

        default:
            break;
        }
    }

    void FlowAnalyzer::analyzeAssignment(const hir::HirAssignStmt& Assign, FlowState& State, bool EmitDiags)
    {
        if (checksBuffers(Session, Body->header().OwnerDef) && !Assign.isCompoundAssign() && Assign.Target && (hir::dynCast<hir::HirSlotRefExpr>(Assign.Target) || bufferOwnerField(Session, Assign.Target)))
        {
            if (const auto Path = bufferPath(Assign.Target))
            {
                HadError |= !bindBuffer(Session, State, *Path, Assign.Value, EmitDiags);
            }
        }
        INK_RETURN_IF(ConstructorSelf.valid() && analyzeFieldInit(Assign, State, EmitDiags));
        // Resolve an indirect destination once, before the value. A compound
        // assignment to a slot instead reads that slot after the value.
        const bool IsSlot = Assign.Target != nullptr && Assign.Target->kind() == hir::HirExprKind::SlotRef;
        const auto AtLocation = IsSlot ? State.LocalSlotStates[hir::cast<hir::HirSlotRefExpr>(Assign.Target)->Slot.Index] : SlotState::Initialized;
        std::vector<const hir::HirSlotRefExpr*> Bases;
        if (!IsSlot)
        {
            analyzeExpr(Assign.Target, State, EmitDiags, EmitDiags ? &Bases : nullptr);
            // Only a change during RHS evaluation can invalidate a previously
            // checked base. A different target arm may have moved it already.
            std::erase_if(Bases, [&](const auto* Ref)
                          {
                              return State.LocalSlotStates[Ref->Slot.Index] != SlotState::Initialized;
                          });
        }
        const auto ErrorsBeforeValue = Bases.empty() ? 0U : Session.diagEmitter().hardErrorCount();
        const auto Destination = IsSlot && !Assign.isCompoundAssign() ? hir::cast<hir::HirSlotRefExpr>(Assign.Target)->Slot : hir::LocalSlotId{};
        if (const auto Place = resolveFixedPlace(Assign.Target); Place && !Assign.isCompoundAssign())
        {
            transferGuard(*Place, Assign.Value, State);
        }
        const bool Bound = analyzeBindingValue(Destination, Assign.Value, State, EmitDiags);
        if (!IsSlot && !State.IsDiverged)
        {
            checkAliasUse(Assign.Target, State, EmitDiags);
            if (!Assign.isCompoundAssign() && Session.typeTable().get(Assign.Target->type()).Kind == hir::SemTypeKind::Pointer)
            {
                // Writing through &p replaces the value of the pointer slot,
                // without promoting that rebindable value to a fixed origin.
                if (const auto Path = resolveFixedPlace(Assign.Target); Path && Path->Slot.valid() && Path->Components.empty() && Body->slot(Path->Slot).IsMutable)
                {
                    recordBorrow(Path->Slot, Assign.Value, State);
                }
            }
        }
        if (IsSlot && Assign.isCompoundAssign())
        {
            analyzeExpr(Assign.Target, State, EmitDiags);
        }
        INK_RETURN_IF(State.IsDiverged);

        if (AssignmentSource.valid())
        {
            if (const auto Target = resolveFixedPlace(Assign.Target))
            {
                recordAssignmentWrite(*Target, Assign.Value, State);
            }
            else
            {
                recordIndirectWrite(Assign.Target, Assign.Value, State);
            }
        }
        // Inspect the saved slots without evaluating the target a second time.
        // A rejected move (e.g. a defer conflict) already has its own diagnostic.
        if (!Bases.empty() && Session.diagEmitter().hardErrorCount() == ErrorsBeforeValue)
        {
            for (const auto* Ref : Bases)
            {
                const auto Current = State.LocalSlotStates[Ref->Slot.Index];
                if (Current != SlotState::Initialized)
                {
                    diagnoseSlotReadState(Ref->Slot, Current, Ref->source(), Ref->span());
                }
            }
        }
        if (EmitDiags)
        {
            ReachedAssigns.insert(&Assign);
        }
        // The global initializer already knows this is the first write. Its
        // operands still participate in the same reachability analysis.
        if (Assign.Mode == hir::AssignmentMode::FirstOrRebuildInit && Body->header().SynthTag == hir::SynthLifecycleTag::DynamicGlobalInit && !IsSlot)
        {
            INK_CHECK(Assign.Target != nullptr && Assign.Target->kind() == hir::HirExprKind::GlobalRef);
            INK_CHECK(hir::cast<hir::HirGlobalRefExpr>(Assign.Target)->GlobalDef == Body->header().OwnerDef);
            INK_CHECK(!Assign.isCompoundAssign());
            if (EmitDiags)
            {
                planAssignment(Assign, hir::AssignmentMode::FirstOrRebuildInit);
            }
            return;
        }
        if (IsSlot && !Assign.isCompoundAssign())
        {
            const auto Slot = static_cast<const hir::HirSlotRefExpr*>(Assign.Target)->Slot;
            if (EmitDiags && !DeferBoundaries.empty())
            {
                static_cast<void>(recordDeferOuterCapture(Slot));
            }
            auto& Current = State.LocalSlotStates[Slot.Index];
            if (EmitDiags)
            {
                patchSlotAssignment(Assign, Slot, Current, AtLocation);
            }
            restoreWholeSlotBorrows(Slot, State);
            State.ManuallyDestroyed.erase(Slot.Index);
            for (const auto Target : ActiveLoops)
            {
                State.PendingLoopMoves.erase({Target, Slot.Index});
            }
            if (!Bound)
            {
                recordBorrow(Slot, Assign.Value, State);
            }
            Current = SlotState::Initialized;
        }
        else if (EmitDiags)
        {
            planAssignment(Assign, hir::AssignmentMode::Update);
        }
    }

    void FlowAnalyzer::patchSlotAssignment(const hir::HirAssignStmt& Assign, hir::LocalSlotId Slot, SlotState Before, SlotState AtLocation)
    {
        const auto& Meta = Body->slot(Slot);
        if (!Meta.IsMutable && (Before != SlotState::Uninitialized || Slots[Slot.Index].LoopDepth < ActiveLoops.size()))
        {
            const std::string Name(core::NamePool::instance().text(Meta.Name));
            std::string Reason;
            if (Slots[Slot.Index].LoopDepth < ActiveLoops.size())
            {
                Reason = "loop may write the same binding repeatedly";
            }
            else if (Before == SlotState::Initialized)
            {
                Reason = "already initialized";
            }
            else if (Before == SlotState::MovedFrom)
            {
                Reason = "cannot reinitialize a moved const binding";
            }
            else
            {
                Reason = "already initialized on some control-flow paths";
            }
            Session.diagEmitter().reportError<core::DiagnosticKind::SemaConstDelayedInitInLoop>(Assign.source(), Assign.span(), Name, Reason);
            HadError = true;
            return;
        }

        switch (Before)
        {
        case SlotState::Uninitialized:
        case SlotState::MovedFrom:
        case SlotState::DeadAfterMaybeInit:
            {
                // A memberwise result needs storage before the first field,
                // even if a later argument moves the target. Calls choose
                // their sret address after all arguments have been evaluated.
                const auto* Ctor = hir::dynCast<hir::HirConstructExpr>(Assign.Value);
                const bool Inline = Ctor && (Ctor->Plan.InitKind == hir::ConstructInitKind::AggregateFieldList || Ctor->Plan.InitKind == hir::ConstructInitKind::ArrayElementsOrRepeat);
                const bool Reserve = Inline && (AtLocation == SlotState::Initialized || AtLocation == SlotState::MaybeInitialized);
                const auto Flag = Reserve && AtLocation == SlotState::MaybeInitialized ? ensureDropFlag(Slot) : Meta.DropFlag;
                return planAssignment(Assign, hir::AssignmentMode::FirstOrRebuildInit, Flag, Reserve);
            }
        case SlotState::Initialized:
            return planAssignment(Assign, hir::AssignmentMode::Update, Meta.DropFlag);
        case SlotState::MaybeInitialized:
            return planAssignment(Assign, hir::AssignmentMode::ConditionalInitOrUpdate, ensureDropFlag(Slot));
        }
    }

    bool FlowAnalyzer::analyzeInitializers(hir::CleanupScopeId Scope, std::span<const hir::HirStmt* const> Statements, DeclaringHost Host, FlowState& State, JumpAccumulator& Jumps, bool EmitDiags)
    {
        enterScope(Scope, State, Host);
        for (const auto* Init : Statements)
        {
            analyzeStmt(Init, State, Jumps, EmitDiags);
            INK_RETURN_IF(State.IsDiverged, false);
        }
        return true;
    }

    void FlowAnalyzer::analyzeSwitch(const hir::HirSwitchStmt& Switch, FlowState& State, JumpAccumulator& Jumps, bool EmitDiags)
    {
        // An await in the header has no enclosing block node for these lexical
        // scopes. Cancellation must still unwind their active bindings.
        if (Switch.InitScope.valid())
        {
            ActiveScope = Switch.InitScope;
        }
        INK_RETURN_IF(!analyzeInitializers(Switch.InitScope, Switch.InitStmts, &Switch, State, Jumps, EmitDiags));
        if (Switch.ScrutineeScope.valid() && Switch.ScrutineeScope != Switch.InitScope)
        {
            ActiveScope = Switch.ScrutineeScope;
            enterScope(Switch.ScrutineeScope, State, &Switch);
        }
        analyzeExpr(Switch.Scrutinee, State, EmitDiags);
        INK_RETURN_IF(State.IsDiverged);

        const bool AddedDeferTarget = !DeferBoundaries.empty() && DeferBoundaries.back().LocalTargets.insert(Switch.SwitchTargetId).second;

        FlowState Exit = State;
        Exit.IsDiverged = true;
        JumpAccumulator Local;
        const auto AnalyzeArm = [&](const hir::HirBlockStmt* Block)
        {
            FlowState ArmState = State;
            analyzeBlock(Block, ArmState, Local, EmitDiags);
            Exit = FlowState::join(Exit, ArmState);
        };
        for (const auto& Arm : Switch.Arms)
        {
            AnalyzeArm(Arm.Body);
        }
        // SwitchChecker already checked and warned about an unreachable default.
        // Only reachable arms may contribute reads, assignments or returns.
        if (!Switch.CasesCoverFullDomain)
        {
            // A missing default leaves the unmatched path unchanged.
            AnalyzeArm(Switch.DefaultBlock);
        }

        if (AddedDeferTarget)
        {
            DeferBoundaries.back().LocalTargets.erase(Switch.SwitchTargetId);
        }

        Local.Breaks.consume(Switch.SwitchTargetId, Exit);
        if (Switch.ScrutineeScope.valid() && Switch.InitScope.valid())
        {
            applyScopeExit(Switch.ScrutineeScope, Body->scope(Switch.InitScope).Parent, Exit, Switch.span(), EmitDiags);
        }
        Jumps.merge(Local);
        State = std::move(Exit);
    }

    void FlowAnalyzer::analyzeReturn(const hir::HirReturnStmt& Return, FlowState& State, bool EmitDiags)
    {
        // Enforce defer boundary invariants at the HIR level as well (guards manually constructed HIR in addition to AST lowering).
        if (!DeferBoundaries.empty())
        {
            if (EmitDiags)
            {
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaControlFlowCrossesBoundary>(Return.source(), Return.span(), "return");
                HadError = true;
            }
            State.IsDiverged = true;
            return;
        }
        if (Body->header().IsNoReturn && EmitDiags)
        {
            std::string FuncName = "<function>";
            if (const SemDeclHeader* H = Session.findLoadedDeclHeader(Body->header().OwnerDef); H != nullptr && H->Name != core::NAME_None)
            {
                FuncName = std::string(core::NamePool::instance().text(H->Name));
            }
            Session.diagEmitter().reportError<core::DiagnosticKind::SemaNoreturnFunctionReturns>(Return.source(), Return.span(), FuncName);
            HadError = true;
        }
        analyzeExpr(Return.Value, State, EmitDiags);
        if (Return.Value && Return.Value->kind() == hir::HirExprKind::SlotRef && Return.Value->type() == BodyResultType)
        {
            const auto Slot = hir::cast<hir::HirSlotRefExpr>(Return.Value)->Slot;
            const auto& Local = Body->slot(Slot);
            const auto Flags = Session.typeTable().get(Local.Type).Flags;
            const bool Owned = !Local.IsReferenceBinding && (Local.Kind == hir::LocalSlotKind::Param || Local.Kind == hir::LocalSlotKind::ReceiverSelf || Local.Kind == hir::LocalSlotKind::LocalVar);
            if (Owned && State.LocalSlotStates[Slot.Index] == SlotState::Initialized && !hir::hasTypeFlag(Flags, hir::TypeFlags::IsUnmanaged))
            {
                const auto Name = core::NamePool::instance().text(Local.Name);
                if (hir::hasTypeFlag(Flags, hir::TypeFlags::IsNonMovable))
                {
                    if (EmitDiags)
                    {
                        Session.diagEmitter().reportError<core::DiagnosticKind::SemaReturnNonMovableVar>(Return.source(), Return.span(), Name, formatTypeName(Session, Local.Type));
                        HadError = true;
                    }
                }
                else if (const auto* Binding = Slots[Slot.Index].ActiveDefer)
                {
                    if (EmitDiags)
                    {
                        const core::DiagnosticRelatedInformation Note{core::DiagnosticRelatedKind::DeferBoundHere, Binding->source(), Binding->span(), {}};
                        Session.diagEmitter().emitError<core::DiagnosticKind::SemaReturnBlockedByDefer>(Return.source(), Return.span(), {&Note, 1U}, Name);
                        HadError = true;
                    }
                }
                else
                {
                    invalidateBorrows(ObjectPath{.Slot = Slot}, *Return.Value, State, true);
                    State.LocalSlotStates[Slot.Index] = SlotState::MovedFrom;
                    if (EmitDiags)
                    {
                        Body->patchReturnTransfer(&Return, hir::ReturnTransferKind::ImplicitMove);
                    }
                }
            }
        }
        for (auto I = Return.StmtTemporaries.size(); I > 0U && !State.IsDiverged; --I)
        {
            checkGuardCleanup(Return.StmtTemporaries[I - 1U].Slot, State, EmitDiags);
        }
        applyScopeExit(Return.FromScope, {}, State, Return.span(), EmitDiags);
        if (EmitDiags)
        {
            verifyAssignmentExit(State, Return.span());
            verifyConstructorExit(State, Return.span());
            HadError |= !verifyBuffersRestored(Session, State, Return.source(), Return.span());
        }
        State.IsDiverged = true;
    }

    void FlowAnalyzer::analyzeJump(const hir::HirJumpStmt& Jump, FlowState& State, JumpAccumulator& Jumps, bool EmitDiags)
    {
        const bool IsBreak = Jump.kind() == hir::HirStmtKind::Break;
        if (!DeferBoundaries.empty() && !DeferBoundaries.back().LocalTargets.contains(Jump.TargetLoopOrSwitchId))
        {
            if (EmitDiags)
            {
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaControlFlowCrossesBoundary>(Jump.source(), Jump.span(), IsBreak ? "break" : "continue");
                HadError = true;
            }
        }
        else
        {
            auto& Targets = IsBreak ? Jumps.Breaks : Jumps.Continues;
            applyScopeExit(Jump.FromScope, Jump.TargetScope, State, Jump.span(), EmitDiags);
            if (!IsBreak)
            {
                finishLoopEdge(Jump.TargetLoopOrSwitchId, State, Jump.span(), EmitDiags);
            }
            Targets.record(Jump.TargetLoopOrSwitchId, State);
        }
        State.IsDiverged = true;
    }

    void FlowAnalyzer::analyzeDeferRegistration(const hir::HirDeferRegStmt& Registration, const FlowState& Snapshot)
    {
        const auto Actions = Body->scopeActions(Registration.Scope);
        INK_RETURN_IF(Registration.ActionIndex >= Actions.size());
        const auto& Action = Actions[Registration.ActionIndex];
        INK_RETURN_IF(Action.Kind != hir::CleanupActionKind::DeferStmtBlock || Action.DeferBody == nullptr);

        // Single-pass analysis of the deferred block: outer captures are checked against Snapshot inside analyzeSlotUse/analyzeAssignment.
        FlowState DeferState = Snapshot;
        JumpAccumulator DeferJumps;
        DeferBoundaries.push_back(DeferBoundary{Action.DeferBody->Scope, &Registration, &Snapshot, {}, {}, {}});
        analyzeBlock(Action.DeferBody, DeferState, DeferJumps, true);
        std::vector<hir::LocalSlotId> CapturedOuterSlots = std::move(DeferBoundaries.back().CapturedOuterSlots);
        DeferBoundaries.pop_back();

        for (const hir::LocalSlotId Slot : CapturedOuterSlots)
        {
            if (Slots[Slot.Index].ActiveDefer == nullptr)
            {
                Slots[Slot.Index].ActiveDefer = &Registration;
                BoundSlots.push_back(Slot);
            }
        }
    }

    void FlowAnalyzer::retainCallBorrow(const hir::HirExpr* Place)
    {
        // Inline projections share their owner's lifetime. A slice descriptor
        // and a dereferenced pointer do not own their pointees.
        if (const auto* Cast = hir::dynCast<hir::HirCastExpr>(Place); Cast && (Cast->CastKind == hir::HirCastKind::ClassPtrOrRefUpcast || Cast->CastKind == hir::HirCastKind::MakeInterfaceFatPtr || Cast->CastKind == hir::HirCastKind::ParentInterfaceUpcast))
        {
            if (const auto* Inner = hir::dynCast<hir::HirBindRefExpr>(Cast->Operand))
            {
                return retainCallBorrow(Inner->TargetPlace);
            }
            return retainCallBorrow(Cast->Operand);
        }
        if (const auto* Field = hir::dynCast<hir::HirFieldAccessExpr>(Place))
        {
            return retainCallBorrow(Field->Base);
        }
        if (const auto* Tuple = hir::dynCast<hir::HirTupleElementExpr>(Place))
        {
            return retainCallBorrow(Tuple->Base);
        }
        if (const auto* Index = hir::dynCast<hir::HirArrayOrSliceIndexExpr>(Place))
        {
            if (Session.typeTable().get(Index->Base->type()).Kind == hir::SemTypeKind::Array)
            {
                retainCallBorrow(Index->Base);
            }
            return;
        }
        if (const auto* Ref = hir::dynCast<hir::HirSlotRefExpr>(Place))
        {
            ActiveCallBorrows.push_back(Ref->Slot);
        }
        else if (const auto* Choice = hir::dynCast<hir::HirConditionalExpr>(Place))
        {
            retainCallBorrow(Choice->ThenExpr);
            retainCallBorrow(Choice->ElseExpr);
        }
    }

    void FlowAnalyzer::analyzeExpr(const hir::HirExpr* Expr, FlowState& State, bool EmitDiags, std::vector<const hir::HirSlotRefExpr*>* AssignmentBases)
    {
        INK_RETURN_IF(Expr == nullptr || State.IsDiverged);
        if (checksBuffers(Session, Body->header().OwnerDef))
        {
            const auto* Address = hir::dynCast<hir::HirAddressOfExpr>(Expr);
            const auto* Ref = hir::dynCast<hir::HirBindRefExpr>(Expr);
            const auto* Place = Address ? Address->PlaceExpr : Ref && !Ref->IsConstRef ? Ref->TargetPlace
                                                                                       : nullptr;
            if (Place && Session.typeTable().get(Place->type()).Kind == hir::SemTypeKind::Slice && fullBuffer(Session, State, Place))
            {
                invalidateBuffer(State, Place);
            }
        }

        const auto AnalyzeChild = [&](const hir::HirExpr& Child)
        {
            analyzeExpr(&Child, State, EmitDiags);
        };
        const auto IgnoreStmt = [](const hir::HirStmt&)
        {
        };

        switch (Expr->kind())
        {
        case hir::HirExprKind::FieldAccess:
            {
                const auto* Field = hir::cast<hir::HirFieldAccessExpr>(Expr);
                if (isConstructorSelf(Field->Base) && DeferBoundaries.empty())
                {
                    const auto Index = Field->FieldIndex;
                    if (EmitDiags && State.ConstructorFields[Index] != SlotState::Initialized)
                    {
                        const auto& Meta = Session.layoutTable().findNominalInfo(ConstructedType)->Fields[Index];
                        Session.diagEmitter().reportError<core::DiagnosticKind::SemaCtorReadUninitializedField>(Expr->source(), Expr->span(), core::NamePool::instance().text(Meta.Name));
                        HadError = true;
                    }
                    break;
                }
                analyzeExpr(Field->Base, State, EmitDiags, AssignmentBases);
                break;
            }
        case hir::HirExprKind::Await:
            {
                const auto& Await = *hir::cast<hir::HirAwaitExpr>(Expr);
                analyzeExpr(Await.Operand, State, EmitDiags);
                if (EmitDiags && !State.IsDiverged)
                {
                    recordSuspension(Await.SuspendId, State, Await.span(), Await.TaskSlot);
                    // Cancellation executes only the cleanups registered before this
                    // suspension. It cannot benefit from a later placement new.
                    FlowState Cancellation = State;
                    applyScopeExit(ActiveScope, {}, Cancellation, Await.span(), true);
                }
                break;
            }
        case hir::HirExprKind::SlotRef:
            {
                const auto* Ref = hir::cast<hir::HirSlotRefExpr>(Expr);
                if (ConstructorSelf.valid() && Ref->Slot == ConstructorSelf && EmitDiags)
                {
                    Session.diagEmitter().reportError<core::DiagnosticKind::SemaCtorStage1SelfEscape>(Expr->source(), Expr->span());
                    HadError = true;
                    break;
                }
                analyzeSlotUse(*Expr, Ref->Slot, State, EmitDiags);
                if (AssignmentBases && Ref->Slot.Index < State.LocalSlotStates.size() && !std::ranges::contains(*AssignmentBases, Ref->Slot, &hir::HirSlotRefExpr::Slot))
                {
                    AssignmentBases->push_back(Ref);
                }
                break;
            }

        // Only follow operands that form the destination. Conditions and
        // arguments to calls producing a pointer are evaluated independently.
        case hir::HirExprKind::TupleElement:
            analyzeExpr(hir::cast<hir::HirTupleElementExpr>(Expr)->Base, State, EmitDiags, AssignmentBases);
            break;
        case hir::HirExprKind::ArrayOrSliceIndex:
            {
                const auto* Index = hir::cast<hir::HirArrayOrSliceIndexExpr>(Expr);
                analyzeExpr(Index->Base, State, EmitDiags, AssignmentBases);
                analyzeExpr(Index->IndexExpr, State, EmitDiags);
                break;
            }
        case hir::HirExprKind::Deref:
            analyzeExpr(hir::cast<hir::HirDerefExpr>(Expr)->PtrExpr, State, EmitDiags, AssignmentBases);
            checkAliasUse(Expr, State, EmitDiags);
            break;
        case hir::HirExprKind::AddressOf:
            analyzeExpr(hir::cast<hir::HirAddressOfExpr>(Expr)->PlaceExpr, State, EmitDiags, AssignmentBases);
            break;
        case hir::HirExprKind::Cast:
            analyzeExpr(hir::cast<hir::HirCastExpr>(Expr)->Operand, State, EmitDiags, AssignmentBases);
            break;
        case hir::HirExprKind::CheckCast:
            analyzeExpr(hir::cast<hir::HirCheckCastExpr>(Expr)->Operand, State, EmitDiags, AssignmentBases);
            break;

        case hir::HirExprKind::MoveSlot:
            analyzeSlotUse(*Expr, hir::cast<hir::HirMoveSlotExpr>(Expr)->Slot, State, EmitDiags);
            break;

        case hir::HirExprKind::BinaryArith:
            {
                const auto* Binary = hir::cast<hir::HirBinaryArithExpr>(Expr);
                analyzeExpr(Binary->Lhs, State, EmitDiags);
                const auto Previous = ActiveCallBorrows.size();
                const auto Kind = Session.typeTable().get(Binary->Lhs->type()).Kind;
                if (EmitDiags && Binary->Lhs->category() != hir::PlaceCategory::Rvalue && (Kind == hir::SemTypeKind::String || Kind == hir::SemTypeKind::Array || Kind == hir::SemTypeKind::Tuple || Kind == hir::SemTypeKind::Slice))
                {
                    retainCallBorrow(Binary->Lhs);
                }
                analyzeExpr(Binary->Rhs, State, EmitDiags);
                ActiveCallBorrows.resize(Previous);
                break;
            }

        case hir::HirExprKind::ShortCircuitLogical:
            {
                const auto* L = static_cast<const hir::HirShortCircuitLogicalExpr*>(Expr);
                analyzeExpr(L->Lhs, State, EmitDiags);
                if (!State.IsDiverged)
                {
                    FlowState RhsState = State;
                    analyzeExpr(L->Rhs, RhsState, EmitDiags);
                    State = FlowState::join(State, RhsState);
                }
                break;
            }

        case hir::HirExprKind::HeapNew:
        case hir::HirExprKind::PlacementNew:
        case hir::HirExprKind::Construct:
        case hir::HirExprKind::Call:
            {
                const auto* C = hir::dynCast<hir::HirCallExpr>(Expr);
                if (C && checksBuffers(Session, Body->header().OwnerDef) && !C->OrderedEvalArgs.empty())
                {
                    if (const auto* Target = C->directTarget(); EmitDiags && Target && Session.wellKnownItems().identify(Target->Callee) == WellKnownItemKind::TakeBufferElementIntrinsic)
                    {
                        const auto Index = C->ParamToEvalOrderMap.empty() ? 0U : C->ParamToEvalOrderMap.front();
                        const auto* Arg = C->OrderedEvalArgs[Index];
                        if (!fullBuffer(Session, State, Arg))
                        {
                            Session.diagEmitter().reportError<core::DiagnosticKind::SemaInvalidBufferTakeSource>(Arg->source(), Arg->span(), "expected a complete live allocBuffer allocation owned by this collection");
                            HadError = true;
                        }
                    }
                    if (const auto* Target = C->intrinsicTarget(); Target && Target->Kind == hir::HirIntrinsicKind::RawFree && fullBuffer(Session, State, C->OrderedEvalArgs.front()))
                    {
                        invalidateBuffer(State, C->OrderedEvalArgs.front());
                    }
                }
                if (EmitDiags && C && C->indirectTarget())
                {
                    const auto Place = [&](const hir::HirExpr* Node)
                    {
                        return resolveFixedPlace(Node);
                    };
                    const auto Address = [&](const hir::HirExpr* Node)
                    {
                        return resolveFixedAddress(Node);
                    };
                    checkCalleeMutation(Session, *C, Place, Address);
                }
                const auto Previous = ActiveCallBorrows.size();
                const auto AnalyzeArgument = [&](const hir::HirExpr& Child)
                {
                    // A delegation or base subobject destination identifies the storage already
                    // supplied by the caller. It never reads a complete self.
                    const auto* Construction = hir::dynCast<hir::HirConstructExpr>(Expr);
                    INK_RETURN_IF(Construction && (Construction->Plan.TargetKind == hir::ConstructTargetKind::DelegatedSelf || Construction->Plan.TargetKind == hir::ConstructTargetKind::BaseSubobject) && Construction->Destination.placeExpr() == &Child);
                    // A reference-returning method may designate a subobject
                    // of the receiver. Save its base through the RHS evaluation.
                    const auto* Direct = C ? C->directTarget() : nullptr;
                    const auto* Bound = hir::dynCast<hir::HirBindRefExpr>(&Child);
                    if (!Bound)
                    {
                        if (const auto* Cast = hir::dynCast<hir::HirCastExpr>(&Child); Cast && (Cast->CastKind == hir::HirCastKind::ClassPtrOrRefUpcast || Cast->CastKind == hir::HirCastKind::MakeInterfaceFatPtr || Cast->CastKind == hir::HirCastKind::ParentInterfaceUpcast))
                        {
                            Bound = hir::dynCast<hir::HirBindRefExpr>(Cast->Operand);
                        }
                    }
                    if (AssignmentBases && Direct && Direct->Receiver == &Child && Bound && Session.typeTable().get(C->type()).Kind == hir::SemTypeKind::Reference)
                    {
                        analyzeExpr(Bound->TargetPlace, State, EmitDiags, AssignmentBases);
                    }
                    else
                    {
                        AnalyzeChild(Child);
                    }
                    INK_RETURN_IF(!EmitDiags || State.IsDiverged);
                    if (Bound)
                    {
                        retainCallBorrow(Bound->TargetPlace);
                    }
                    else if (const auto* Target = C ? C->indirectTarget() : nullptr; Target && Target->Callee == &Child && !Target->isSingleSlot() && !Target->isExplicitCalleeMove() && Child.category() != hir::PlaceCategory::Rvalue)
                    {
                        retainCallBorrow(&Child);
                    }
                };
                hir::forEachChild(*Expr, AnalyzeArgument, IgnoreStmt);
                if (C && !State.GuardOwners.empty())
                {
                    updateGuardCall(*C, State);
                }
                ActiveCallBorrows.resize(Previous);
                if (const auto* Ctor = hir::dynCast<hir::HirConstructExpr>(Expr); Ctor && !State.IsDiverged)
                {
                    if (Ctor->Plan.TargetKind == hir::ConstructTargetKind::DelegatedSelf)
                    {
                        std::ranges::fill(State.ConstructorFields, SlotState::Initialized);
                    }
                    else if (Ctor->Plan.TargetKind == hir::ConstructTargetKind::BaseSubobject)
                    {
                        if (const auto* Info = Session.layoutTable().findNominalInfo(ConstructedType))
                        {
                            const auto Limit = std::min<std::size_t>(Info->DirectFieldStartIndex, State.ConstructorFields.size());
                            std::fill_n(State.ConstructorFields.begin(), Limit, SlotState::Initialized);
                        }
                    }
                }
                if (C && C->IsNoReturn)
                {
                    State.IsDiverged = true;
                }
                break;
            }

        case hir::HirExprKind::Conditional:
            {
                const auto* Cond = static_cast<const hir::HirConditionalExpr*>(Expr);
                analyzeExpr(Cond->Cond, State, EmitDiags);
                if (!State.IsDiverged)
                {
                    FlowState ThenState = State;
                    FlowState ElseState = State;
                    analyzeExpr(Cond->ThenExpr, ThenState, EmitDiags, AssignmentBases);
                    analyzeExpr(Cond->ElseExpr, ElseState, EmitDiags, AssignmentBases);
                    State = FlowState::join(ThenState, ElseState);
                }
                break;
            }

        case hir::HirExprKind::StmtExpr:
            {
                const auto* SE = static_cast<const hir::HirStmtExpr*>(Expr);
                JumpAccumulator LocalJumps;
                analyzeBlock(SE->Block, State, LocalJumps, EmitDiags, SE->ResultExpr, AssignmentBases);
                break;
            }

        case hir::HirExprKind::Trap:
            State.IsDiverged = true;
            break;

        default:
            hir::forEachChild(*Expr, AnalyzeChild, IgnoreStmt);
            break;
        }
        updateRestoration(*Expr, State, EmitDiags);
        if (const auto* Placement = hir::dynCast<hir::HirPlacementNewExpr>(Expr); Placement && !State.IsDiverged && !DestructorSlots.empty())
        {
            const auto Targets = possibleLocations(Placement->PlacementAddress, State.Addresses);
            if (Targets.size() == 1U)
            {
                const auto& Target = *Targets.begin();
                if (Target.Slot.valid() && Target.Components.empty() && !Target.UnknownSuffix && DestructorSlots.contains(Target.Slot.Index) && Body->slot(Target.Slot).Type == Placement->Plan.ConstructedType)
                {
                    recordBorrow(Target.Slot, Placement, State);
                }
            }
        }
        if (AssignmentSelf.valid() && !State.IsDiverged)
        {
            trackAssignmentLifetime(*Expr, State, EmitDiags);
        }
    }
} // namespace ink::sema
