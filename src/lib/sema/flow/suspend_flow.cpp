#include "ink/sema/flow/flow_analyzer.h"

#include "ink/core/support/macro_utils.h"
#include "ink/hir/hir_visitor.h"
#include "ink/sema/diagnostics/sema_diag_emitter.h"
#include "ink/sema/session/sema_session.h"

#include <algorithm>
#include <type_traits>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace ink::sema
{
    // The first walk identifies the last child that may suspend. The second
    // walk follows evaluation order and reserves storage at the beginning of
    // each operand, before any nested reservations. The prefixes are structural
    // facts only. Reachability, live values and scope exits come from flow.
    class FlowAnalyzer::SuspensionPlanner final
    {
        public:
            SuspensionPlanner(SemaSession& Session, hir::HirBuilder& Builder, std::vector<SuspensionPrefix>& Prefixes)
                : Session(Session),
                  Builder(Builder),
                  Prefixes(Prefixes)
            {
            }

            void run(const hir::HirBlockStmt& Root)
            {
                Prefixes.clear();
                if (markSuspending(&Root))
                {
                    visitStmt(&Root);
                }
            }

        private:
            struct Target
            {
                    hir::LocalSlotId Slot;
                    hir::PartialMovePath Path;
                    const hir::HirAssignStmt* Assignment = nullptr;
            };

            struct Checkpoint
            {
                    SuspensionPrefix& Prefix;
                    std::size_t Pending = Prefix.Pending.size();
                    std::size_t PartialHosts = Prefix.PartialHosts.size();
                    std::size_t PartialWrites = Prefix.PartialWrites.size();
                    std::size_t Places = Prefix.Places.size();
                    std::size_t Cleanup = Prefix.Cleanup.size();

                    ~Checkpoint()
                    {
                        Prefix.Pending.resize(Pending);
                        Prefix.PartialHosts.resize(PartialHosts);
                        Prefix.PartialWrites.resize(PartialWrites);
                        Prefix.Places.resize(Places);
                        // Full-expression temporaries survive the invocation
                        // that accepted a view or borrowed a reference.
                        auto End = Cleanup;
                        for (auto I = Cleanup; I < Prefix.Cleanup.size(); ++I)
                        {
                            if (Prefix.Cleanup[I].Kind == hir::SuspendCleanupKind::Temporary)
                            {
                                Prefix.Cleanup[End++] = Prefix.Cleanup[I];
                            }
                        }
                        Prefix.Cleanup.resize(End);
                    }
            };

            template <class Node>
            bool markSuspending(const Node* Value)
            {
                bool Found = false;
                if constexpr (std::is_base_of_v<hir::HirExpr, Node>)
                {
                    Found = hir::isa<hir::HirAwaitExpr>(Value);
                }
                const auto Mark = [&](const auto& Child)
                {
                    Found |= markSuspending(&Child);
                };
                hir::forEachChild(*Value, Mark, Mark);
                if (Found)
                {
                    Suspending.insert(Value);
                }
                return Found;
            }

            void visitChildren(const auto& Value)
            {
                const auto OnExpr = [&](const hir::HirExpr& Child)
                {
                    visitExpr(&Child, {});
                    if constexpr (std::is_base_of_v<hir::HirStmt, std::remove_cvref_t<decltype(Value)>>)
                    {
                        endTemporaries(conditionTemporaries(Value));
                    }
                };
                const auto OnStmt = [&](const hir::HirStmt& Child)
                {
                    visitStmt(&Child);
                };
                hir::forEachChild(Value, OnExpr, OnStmt);
            }

            static std::span<const hir::StmtTemporaryCleanup> conditionTemporaries(const hir::HirStmt& Stmt)
            {
                std::span<const hir::StmtTemporaryCleanup> Result;
                const auto Read = [&](const auto& Node)
                {
                    if constexpr (requires { Node.CondTemporaries; })
                    {
                        Result = Node.CondTemporaries;
                    }
                };
                hir::visitHir(Stmt, Read);
                return Result;
            }

            void endTemporaries(std::span<const hir::StmtTemporaryCleanup> Values)
            {
                INK_RETURN_IF(Values.empty());
                for (const auto& Value : Values)
                {
                    Temporaries.erase(Value.Slot.Index);
                }
                const auto Ended = [&](const hir::HirSuspendCleanup& Action)
                {
                    return Action.Kind == hir::SuspendCleanupKind::Temporary && !Temporaries.contains(Action.Value.Slot.Index);
                };
                std::erase_if(Active.Cleanup, Ended);
            }

            void visitStmt(const hir::HirStmt* Stmt)
            {
                INK_RETURN_IF(!Stmt || (Temporaries.empty() && !Suspending.contains(Stmt)));
                std::span<const hir::StmtTemporaryCleanup> Temps;
                const auto Read = [&](const auto& Node)
                {
                    if constexpr (requires { Node.StmtTemporaries; })
                    {
                        Temps = Node.StmtTemporaries;
                    }
                };
                hir::visitHir(*Stmt, Read);
                for (const auto& Value : Temps.empty() ? conditionTemporaries(*Stmt) : Temps)
                {
                    Temporaries.emplace(Value.Slot.Index, Value);
                }
                const auto Previous = Scope;
                if (const auto* Block = hir::dynCast<hir::HirBlockStmt>(Stmt))
                {
                    Scope = Block->Scope;
                }
                if (const auto* Init = hir::dynCast<hir::HirSlotInitStmt>(Stmt))
                {
                    visitExpr(Init->InitValue, {Init->Slot});
                    if (const auto It = Temporaries.find(Init->Slot.Index); It != Temporaries.end())
                    {
                        // A projection's index may itself suspend before the
                        // move, in which case the whole host still belongs to us.
                        auto Cleanup = It->second;
                        Cleanup.PartialMoveExclusions = {};
                        Active.Cleanup.push_back({.Kind = hir::SuspendCleanupKind::Temporary, .Value = Cleanup});
                    }
                }
                else if (const auto* Assign = hir::dynCast<hir::HirAssignStmt>(Stmt))
                {
                    visitExpr(Assign->Target, {});
                    Checkpoint Guard{Active};
                    if (Assign->Target && !hir::isa<hir::HirSlotRefExpr>(Assign->Target))
                    {
                        savePlace(Assign->Target);
                    }
                    visitExpr(Assign->Value, {.Assignment = Assign});
                }
                else
                {
                    visitChildren(*Stmt);
                }
                Scope = Previous;
                endTemporaries(Temps);
            }

            hir::LocalSlotId reserve(const hir::HirExpr& Owner, const hir::HirExpr& Operand, hir::ReservationKind Kind, std::optional<std::uint32_t> Index)
            {
                const auto Slot = Builder.allocateSlot({.Kind = hir::LocalSlotKind::StmtTemporary, .Type = Operand.type(), .Span = Operand.span(), .DeclarationScope = Scope});
                Builder.registerReservation({&Owner, Kind, Index, Slot});
                return Slot;
            }

            void savePlace(const hir::HirExpr* Place)
            {
                INK_RETURN_IF(!Place || std::ranges::contains(Active.Places, Place));
                Active.Places.push_back(Place);
            }

            void visitArgument(const hir::HirExpr& Owner, const hir::HirExpr* Operand, std::optional<std::uint32_t> Index)
            {
                const auto* Bind = hir::dynCast<hir::HirBindRefExpr>(Operand);
                if (Bind || Session.typeTable().get(Operand->type()).Kind == hir::SemTypeKind::Reference)
                {
                    visitExpr(Operand, {});
                    savePlace(Bind ? Bind->TargetPlace : Operand);
                    return;
                }
                const auto Slot = reserve(Owner, *Operand, Index ? hir::ReservationKind::Argument : hir::ReservationKind::Receiver, Index);
                Active.Pending.push_back(Slot);
                Active.Cleanup.push_back({.Kind = hir::SuspendCleanupKind::ArgumentStorage, .Value = {Slot}});
                visitExpr(Operand, {Slot});
                Active.Cleanup.push_back({.Kind = hir::SuspendCleanupKind::PendingArg, .Value = {Slot}});
            }

            static std::size_t crossingArgs(std::span<const hir::HirExpr* const> Args, const std::unordered_set<const void*>& Nodes)
            {
                while (!Args.empty() && !Nodes.contains(Args.back()))
                {
                    Args = Args.first(Args.size() - 1U);
                }
                return Args.size();
            }

            void visitCall(const hir::HirCallExpr& Call)
            {
                const auto Count = crossingArgs(Call.OrderedEvalArgs, Suspending);
                if (const auto* Receiver = Call.calleeOrReceiver())
                {
                    const auto* Indirect = Call.indirectTarget();
                    const bool NeedsOwnedTwoSlotReserve = Indirect && !Indirect->isSingleSlot() && Count > 0U && Receiver->category() == hir::PlaceCategory::Rvalue;
                    const bool NeedsSingleSlotReserve = Indirect && Indirect->isSingleSlot() && Count > 0U;
                    if ((Call.directTarget() && (Count || Suspending.contains(Receiver))) || NeedsOwnedTwoSlotReserve || NeedsSingleSlotReserve)
                    {
                        visitArgument(Call, Receiver, {});
                    }
                    else
                    {
                        visitExpr(Receiver, {});
                        if (!Indirect || !Indirect->isSingleSlot())
                        {
                            savePlace(Receiver);
                        }
                    }
                }
                for (std::uint32_t I = 0; I < Count; ++I)
                {
                    visitArgument(Call, Call.OrderedEvalArgs[I], I);
                }
                for (const auto* Value : Call.OrderedEvalArgs.subspan(Count))
                {
                    visitExpr(Value, {});
                }
                visitExpr(Call.elementInit(), {});
            }

            Target subobject(Target Host, hir::PartialMoveStep Step)
            {
                INK_RETURN_IF(!Host.Slot.valid() && !Host.Assignment, Target{});
                std::vector<hir::PartialMoveStep> Steps(Host.Path.Steps.begin(), Host.Path.Steps.end());
                Steps.push_back(Step);
                return {Host.Slot, {Session.hirArena().copySlice<hir::PartialMoveStep>(Steps)}, Host.Assignment};
            }

            void visitConstruction(const auto& Node, Target Host)
            {
                using enum hir::ConstructInitKind;
                const auto Count = crossingArgs(Node.OrderedEvalArgs, Suspending);
                const auto Kind = Node.Plan.InitKind;
                const bool Array = Kind == ArrayElementsOrRepeat;
                const auto* Construct = hir::dynCast<hir::HirConstructExpr>(static_cast<const hir::HirExpr*>(&Node));
                std::vector<std::uint32_t> Ordinals(Count);
                for (std::uint32_t I = 0; I < Count; ++I)
                {
                    Ordinals[I] = I;
                }
                for (std::uint32_t I = 0; I < Node.ParamToEvalOrderMap.size(); ++I)
                {
                    const auto Eval = Node.ParamToEvalOrderMap[I];
                    if (Eval < Count)
                    {
                        Ordinals[Eval] = I;
                    }
                }
                for (std::uint32_t I = 0; I < Count; ++I)
                {
                    const auto* Value = Node.OrderedEvalArgs[I];
                    if (Kind == UserConstructorCall || Kind == UserCopyCtorCall)
                    {
                        visitArgument(Node, Value, I);
                        continue;
                    }
                    if (Kind != AggregateFieldList && Kind != ActiveUnionField && !Array)
                    {
                        visitExpr(Value, Host);
                        continue;
                    }
                    const auto Ordinal = Kind == ActiveUnionField ? Node.Plan.ActiveUnionFieldIndex : Ordinals[I];
                    const auto Projection = Array && Construct && I < Construct->ArrayProjections.size() ? Construct->ArrayProjections[I] : hir::HirArrayProjection{I};
                    const auto Step = Array ? hir::PartialMoveStep{.Kind = hir::PartialMoveStepKind::ConstArrayIndex, .ConstArrayIndex = Projection.FirstElement} : hir::PartialMoveStep{.FieldOrTupleOrdinal = Ordinal};
                    const auto Part = subobject(Host, Step);
                    visitExpr(Value, Projection.IsSpread ? Target{} : Part);
                    // Completed trivial fields occupy the final destination too,
                    // even when there is no destructor for the cancellation edge.
                    if (I == 0U && Host.Slot.valid() && Count > 1U)
                    {
                        Active.PartialHosts.push_back(Host.Slot);
                    }
                    if ((!Host.Slot.valid() && !Host.Assignment) || I + 1U == Count)
                    {
                        continue;
                    }
                    const auto Begin = Active.Cleanup.size();
                    if (!hir::hasTypeFlag(Session.typeTable().get(Value->type()).Flags, hir::TypeFlags::HasTrivialDrop))
                    {
                        for (std::uint64_t J = 0; J < Projection.Length; ++J)
                        {
                            const auto Item = J == 0U ? Part : subobject(Host, {.Kind = hir::PartialMoveStepKind::ConstArrayIndex, .ConstArrayIndex = Projection.FirstElement + J});
                            Active.Cleanup.push_back({.Kind = hir::SuspendCleanupKind::InitializedPart, .Value = {Host.Slot}, .Part = Item.Path});
                        }
                    }
                    if (Host.Assignment)
                    {
                        Active.PartialWrites.push_back({Host.Assignment, Begin, Active.Cleanup.size()});
                    }
                }
                for (const auto* Value : Node.OrderedEvalArgs.subspan(Count))
                {
                    visitExpr(Value, {});
                }
            }

            void visitExpr(const hir::HirExpr* Expr, Target Destination)
            {
                INK_RETURN_IF(!Expr);
                if (!Suspending.contains(Expr))
                {
                    INK_RETURN_IF(Temporaries.empty());
                    visitChildren(*Expr);
                    const auto* Move = hir::dynCast<hir::HirMoveSlotExpr>(Expr);
                    if (const auto It = Move ? Temporaries.find(Move->Slot.Index) : Temporaries.end(); It != Temporaries.end())
                    {
                        for (auto& Action : Active.Cleanup)
                        {
                            if (Action.Kind == hir::SuspendCleanupKind::Temporary && Action.Value.Slot == Move->Slot)
                            {
                                Action.Value = It->second;
                            }
                        }
                    }
                    return;
                }
                Checkpoint Guard{Active};
                if (const auto* Await = hir::dynCast<hir::HirAwaitExpr>(Expr))
                {
                    visitExpr(Await->Operand, {Await->TaskSlot});
                    if (Prefixes.size() <= Await->SuspendId)
                    {
                        Prefixes.resize(Await->SuspendId + 1U);
                    }
                    Prefixes[Await->SuspendId] = Active;
                }
                else if (const auto* Call = hir::dynCast<hir::HirCallExpr>(Expr))
                {
                    visitCall(*Call);
                }
                else if (const auto* Construct = hir::dynCast<hir::HirConstructExpr>(Expr))
                {
                    if (Construct->Destination.isSlot())
                    {
                        Destination = {Construct->Destination.slotId()};
                    }
                    visitConstruction(*Construct, Destination);
                }
                else if (const auto* Closure = hir::dynCast<hir::HirMakeClosureExpr>(Expr))
                {
                    if (Closure->Destination.isSlot())
                    {
                        Destination = {Closure->Destination.slotId()};
                    }
                    const auto Count = crossingArgs(Closure->CaptureInits, Suspending);
                    for (std::uint32_t I = 0U; I < Count; ++I)
                    {
                        const auto* CapInit = Closure->CaptureInits[I];
                        const auto Part = subobject(Destination, {.FieldOrTupleOrdinal = I});
                        visitExpr(CapInit, Part);
                        if (I == 0U && Destination.Slot.valid() && Count > 1U)
                        {
                            Active.PartialHosts.push_back(Destination.Slot);
                        }
                        if ((!Destination.Slot.valid() && !Destination.Assignment) || I + 1U == Count)
                        {
                            continue;
                        }
                        if (!hir::hasTypeFlag(Session.typeTable().get(CapInit->type()).Flags, hir::TypeFlags::HasTrivialDrop))
                        {
                            Active.Cleanup.push_back({.Kind = hir::SuspendCleanupKind::InitializedPart, .Value = {Destination.Slot}, .Part = Part.Path});
                        }
                    }
                    for (const auto* CapInit : Closure->CaptureInits.subspan(Count))
                    {
                        visitExpr(CapInit, {});
                    }
                }
                else if (const auto* Heap = hir::dynCast<hir::HirHeapNewExpr>(Expr))
                {
                    const auto Slot = reserve(*Heap, *Heap, hir::ReservationKind::Allocation, {});
                    Active.Cleanup.push_back({.Kind = hir::SuspendCleanupKind::Allocation, .Value = {Slot}});
                    visitConstruction(*Heap, {Slot});
                }
                else if (const auto* Placement = hir::dynCast<hir::HirPlacementNewExpr>(Expr))
                {
                    visitExpr(Placement->PlacementAddress, {});
                    savePlace(Placement->PlacementAddress);
                    const auto* Address = hir::dynCast<hir::HirSlotRefExpr>(Placement->PlacementAddress);
                    visitConstruction(*Placement, Address ? Target{Address->Slot} : Target{});
                }
                else if (const auto* Choice = hir::dynCast<hir::HirConditionalExpr>(Expr))
                {
                    visitExpr(Choice->Cond, {});
                    const auto Start = Active.Cleanup.size();
                    visitExpr(Choice->ThenExpr, Destination);
                    // Branch-local temporaries do not exist on the opposite
                    // edge. The join retains both guarded cleanup prefixes.
                    std::vector<hir::HirSuspendCleanup> Then(Active.Cleanup.begin() + Start, Active.Cleanup.end());
                    Active.Cleanup.resize(Start);
                    visitExpr(Choice->ElseExpr, Destination);
                    Active.Cleanup.insert(Active.Cleanup.end(), Then.begin(), Then.end());
                }
                else if (const auto* Sequence = hir::dynCast<hir::HirStmtExpr>(Expr))
                {
                    visitStmt(Sequence->Block);
                    visitExpr(Sequence->ResultExpr, Destination);
                }
                else if (const auto* Index = hir::dynCast<hir::HirArrayOrSliceIndexExpr>(Expr))
                {
                    visitExpr(Index->Base, {});
                    savePlace(Index->Base);
                    visitExpr(Index->IndexExpr, {});
                }
                else if (const auto* Binary = hir::dynCast<hir::HirBinaryArithExpr>(Expr))
                {
                    visitExpr(Binary->Lhs, {});
                    if (Binary->Lhs->category() != hir::PlaceCategory::Rvalue && !hir::hasTypeFlag(Session.typeTable().get(Binary->Lhs->type()).Flags, hir::TypeFlags::HasTrivialDrop))
                    {
                        savePlace(Binary->Lhs);
                    }
                    visitExpr(Binary->Rhs, {});
                }
                else
                {
                    visitChildren(*Expr);
                }
            }

            SemaSession& Session;
            hir::HirBuilder& Builder;
            std::vector<SuspensionPrefix>& Prefixes;
            std::unordered_set<const void*> Suspending;
            std::unordered_map<std::uint32_t, hir::StmtTemporaryCleanup> Temporaries;
            hir::CleanupScopeId Scope;
            SuspensionPrefix Active;
    };

    void FlowAnalyzer::prepareCoroutine(hir::HirBuilder& Builder, const hir::HirBlockStmt& Root)
    {
        SuspensionPlanner(Session, Builder, SuspensionPrefixes).run(Root);
    }

    void FlowAnalyzer::recordSuspension(std::uint32_t Id, const FlowState& State, core::SourceRange Span, hir::LocalSlotId Task)
    {
        // Only the diagnostic pass sees the fixed point of every enclosing
        // loop. Speculative traversals must never publish a suspension plan.
        INK_RETURN_IF(Id >= RecordedSuspensions.size() || RecordedSuspensions[Id].Reached);
        auto& Snapshot = RecordedSuspensions[Id];
        Snapshot.Reached = true;
        const SuspensionPrefix Empty;
        const auto& Prefix = Id < SuspensionPrefixes.size() ? SuspensionPrefixes[Id] : Empty;
        Snapshot.Cleanup.assign(Prefix.Cleanup.rbegin(), Prefix.Cleanup.rend());
        std::vector<bool> InProgress(Body->slotCount(), false);
        std::vector<bool> Complete(Body->slotCount(), false);
        for (const auto& Action : Snapshot.Cleanup)
        {
            if (Action.Value.Slot.valid())
            {
                InProgress[Action.Value.Slot.Index] = true;
                if (Action.Kind == hir::SuspendCleanupKind::Temporary || Action.Kind == hir::SuspendCleanupKind::PendingArg)
                {
                    Complete[Action.Value.Slot.Index] = true;
                }
            }
        }
        std::vector<bool> Enclosing(Body->scopeCount(), false);
        for (auto Cursor = ActiveScope; Cursor.valid(); Cursor = Body->scope(Cursor).Parent)
        {
            Enclosing[Cursor.Index] = true;
            Snapshot.Cleanup.push_back({.Kind = hir::SuspendCleanupKind::Scope, .Scope = Cursor, .DeferEnd = DeferEnds[Cursor.Index]});
        }
        const auto RawGuard = Session.wellKnownItems().tryGet(WellKnownItemKind::RawMutexGuardType);
        const auto Guard = Session.wellKnownItems().tryGet(WellKnownItemKind::MutexGuardType);
        const auto RwReadGuard = Session.wellKnownItems().tryGet(WellKnownItemKind::RwLockReadGuardType);
        const auto RwWriteGuard = Session.wellKnownItems().tryGet(WellKnownItemKind::RwLockWriteGuardType);
        std::vector<core::DiagnosticRelatedInformation> Related;
        for (std::uint32_t I = 0; I < State.LocalSlotStates.size(); ++I)
        {
            const hir::LocalSlotId IdOfSlot{I};
            const auto& Slot = Body->slot(IdOfSlot);
            if (!InProgress[I] && Slot.DeclarationScope.valid() && !Enclosing[Slot.DeclarationScope.Index])
            {
                continue;
            }
            const auto Status = State.LocalSlotStates[I];
            const auto& Type = Session.typeTable().get(Slot.Type);
            const bool IsTemporary = Slot.Kind == hir::LocalSlotKind::StmtTemporary && !hir::hasTypeFlag(Type.Flags, hir::TypeFlags::HasTrivialDrop);
            const bool Initialized = Complete[I] || (!IsTemporary && (Status == SlotState::Initialized || Status == SlotState::MaybeInitialized));
            if (InProgress[I] || IdOfSlot == Task || Initialized)
            {
                Snapshot.Initialized.push_back(IdOfSlot);
            }
            const bool IsMutexGuard = (RawGuard && Type.NominalDef == *RawGuard) || (Guard && Type.NominalDef == *Guard) || (RwReadGuard && Type.NominalDef == *RwReadGuard) || (RwWriteGuard && Type.NominalDef == *RwWriteGuard);
            if (IsMutexGuard && Initialized && !Slot.IsReferenceBinding)
            {
                Related.push_back({core::DiagnosticRelatedKind::PreviousDeclaration, Slot.Source, Slot.Span, {}});
            }
        }
        if (!Related.empty())
        {
            Session.diagEmitter().emitWarning<core::DiagnosticKind::SemaWarnSuspendWithLock>(Body->header().Source, Span, Related, Task.valid() ? "await" : "yield");
        }
    }
} // namespace ink::sema
