#include "ink/sema/flow/flow_analyzer.h"

#include "ink/core/name/name_pool.h"
#include "ink/core/support/macro_utils.h"
#include "ink/hir/hir_visitor.h"
#include "ink/sema/diagnostics/sema_diag_emitter.h"
#include "ink/sema/session/sema_session.h"

#include <algorithm>
#include <array>

namespace ink::sema
{
    namespace
    {
        // Enumerate just the slots providing an address. In particular, a
        // condition or an index may read a pointer unrelated to the result.
        void addressSources(const hir::HirExpr* Expr, auto& Sources, bool IsPlace = false)
        {
            INK_RETURN_IF(!Expr);
            if (const auto* Choice = hir::dynCast<hir::HirConditionalExpr>(Expr))
            {
                addressSources(Choice->ThenExpr, Sources, IsPlace);
                addressSources(Choice->ElseExpr, Sources, IsPlace);
            }
            else if (IsPlace)
            {
                if (const auto* Deref = hir::dynCast<hir::HirDerefExpr>(Expr))
                {
                    addressSources(Deref->PtrExpr, Sources);
                }
                else if (const auto* Field = hir::dynCast<hir::HirFieldAccessExpr>(Expr))
                {
                    addressSources(Field->Base, Sources, true);
                }
                else if (const auto* Element = hir::dynCast<hir::HirTupleElementExpr>(Expr))
                {
                    addressSources(Element->Base, Sources, true);
                }
                else if (const auto* Index = hir::dynCast<hir::HirArrayOrSliceIndexExpr>(Expr))
                {
                    addressSources(Index->Base, Sources, true);
                }
            }
            else if (const auto* Slot = hir::dynCast<hir::HirSlotRefExpr>(Expr))
            {
                Sources.insert(Slot->Slot.Index);
            }
            else if (const auto* Move = hir::dynCast<hir::HirMoveSlotExpr>(Expr))
            {
                Sources.insert(Move->Slot.Index);
            }
            else if (const auto* Cast = hir::dynCast<hir::HirCastExpr>(Expr))
            {
                addressSources(Cast->Operand, Sources);
            }
            else if (const auto* Placement = hir::dynCast<hir::HirPlacementNewExpr>(Expr))
            {
                addressSources(Placement->PlacementAddress, Sources);
            }
            else
            {
                const auto* Address = hir::dynCast<hir::HirAddressOfExpr>(Expr);
                const auto* Bind = hir::dynCast<hir::HirBindRefExpr>(Expr);
                const auto* Place = Address ? Address->PlaceExpr : Bind ? Bind->TargetPlace
                                                                        : nullptr;
                addressSources(Place, Sources, true);
            }
        }
    } // namespace

    void FlowAnalyzer::checkDestructorReads(hir::LocalSlotId Slot, const FlowState& State)
    {
        const auto It = State.Borrows.find(Slot.Index);
        const auto Status = State.LocalSlotStates[Slot.Index];
        INK_RETURN_IF(It == State.Borrows.end() || (Status != SlotState::Initialized && Status != SlotState::MaybeInitialized));
        for (const auto& Fact : It->second)
        {
            if (!Fact.Fixed || !Fact.InvalidatedBy || !Fact.CleanupAccess || !ReportedAliasUses.insert(Fact.Origin).second)
            {
                continue;
            }
            const std::array Notes = {
                core::DiagnosticRelatedInformation{core::DiagnosticRelatedKind::BorrowedHere, Fact.Origin->source(), Fact.Origin->span(), {}},
                core::DiagnosticRelatedInformation{core::DiagnosticRelatedKind::FirstMovedHere, Fact.InvalidatedBy->source(), Fact.InvalidatedBy->span(), {}},
            };
            Session.diagEmitter().emitError<core::DiagnosticKind::SemaInvalidatedAliasAccess>(Fact.CleanupAccess->source(), Fact.CleanupAccess->span(), Notes, "destructor", core::NamePool::instance().text(Body->slot(Slot).Name));
            HadError = true;
        }
    }

    void FlowAnalyzer::collectBorrowRequirements(const hir::HirBlockStmt& Root)
    {
        RequiredFactsByCheck.clear();
        RequiredBorrowSlots.clear();
        RequiredLocationSlots.clear();
        TrackAddressChoices = false;
        ExpiringBorrowSlots.clear();
        DestructorSlots.clear();
        DestructorReads.clear();
        std::unordered_map<std::uint32_t, std::set<std::uint32_t>> Inputs;
        std::set<std::uint32_t> MoveInputs;
        std::unordered_set<std::uint32_t> PlacementTypes;
        const auto RequireCleanup = [&](this auto&& Self, hir::LocalSlotId Slot, const hir::HirExpr* Value) -> void
        {
            if (const auto* Choice = hir::dynCast<hir::HirConditionalExpr>(Value))
            {
                Self(Slot, Choice->ThenExpr);
                Self(Slot, Choice->ElseExpr);
                return;
            }
            collectDestructorReads(Slot, Value);
            INK_RETURN_IF(!DestructorSlots.contains(Slot.Index));
            RequiredBorrowSlots.insert(Slot.Index);
            if (const auto Found = DestructorReads.find(Value); Found != DestructorReads.end())
            {
                for (const auto& [Source, Access] : Found->second)
                {
                    addressSources(Source, Inputs[Slot.Index]);
                }
            }
        };
        // Use the enclosing structured statement as the last-use boundary.
        // A slot read on a loop backedge remains live until the whole loop
        // finishes. A read on a cleanup edge pins its input until scope exit.
        const hir::HirStmt* Boundary = nullptr;
        std::vector<const hir::HirStmt*> LastUse(Body->slotCount());
        // The static dependency graph includes deferred bodies, even if their
        // only use is on a return or cancellation edge. The forward pass later
        // drops unreachable definitions and kills overwritten alternatives.
        const auto Visit = [&](this auto&& Self, const auto& Node) -> void
        {
            if constexpr (std::is_base_of_v<hir::HirExpr, std::remove_cvref_t<decltype(Node)>>)
            {
                if (const auto* Ref = hir::dynCast<hir::HirSlotRefExpr>(&Node))
                {
                    LastUse[Ref->Slot.Index] = Boundary;
                }
                if (const auto* Read = hir::dynCast<hir::HirDerefExpr>(&Node))
                {
                    addressSources(Read->PtrExpr, RequiredFactsByCheck[Read]);
                }
                else if (const auto* Take = hir::dynCast<hir::HirAddressOfExpr>(&Node))
                {
                    addressSources(Take->PlaceExpr, RequiredLocationSlots, true);
                }
                else if (const auto* Bind = hir::dynCast<hir::HirBindRefExpr>(&Node))
                {
                    addressSources(Bind->TargetPlace, RequiredLocationSlots, true);
                }
                else if (const auto* Placement = hir::dynCast<hir::HirPlacementNewExpr>(&Node))
                {
                    addressSources(Placement->PlacementAddress, MoveInputs);
                    collectDestructorReads({}, Placement);
                    if (const auto Found = DestructorReads.find(Placement); Found != DestructorReads.end())
                    {
                        PlacementTypes.insert(Placement->Plan.ConstructedType.Index);
                        for (const auto& [Source, Access] : Found->second)
                        {
                            addressSources(Source, RequiredBorrowSlots);
                        }
                    }
                }
                else if (const auto* Move = hir::dynCast<hir::HirMovePlaceExpr>(&Node))
                {
                    addressSources(Move->PlaceExpr, MoveInputs, true);
                }
                else if (const auto* Drop = hir::dynCast<hir::HirExplicitDeinitExpr>(&Node))
                {
                    addressSources(Drop->PlaceExpr, MoveInputs, true);
                }
                if (const auto* Move = hir::dynCast<hir::HirMoveSlotExpr>(&Node))
                {
                    LastUse[Move->Slot.Index] = Boundary;
                }
            }
            else
            {
                if (const auto* Init = hir::dynCast<hir::HirSlotInitStmt>(&Node))
                {
                    if (Init->Slot.valid())
                    {
                        addressSources(Init->InitValue, Inputs[Init->Slot.Index]);
                        RequireCleanup(Init->Slot, Init->InitValue);
                    }
                }
                else if (const auto* Assign = hir::dynCast<hir::HirAssignStmt>(&Node))
                {
                    if (const auto* Target = hir::dynCast<hir::HirSlotRefExpr>(Assign->Target))
                    {
                        addressSources(Assign->Value, Inputs[Target->Slot.Index]);
                        RequireCleanup(Target->Slot, Assign->Value);
                    }
                    else if (Session.typeTable().get(Assign->Target->type()).Kind == hir::SemTypeKind::Pointer)
                    {
                        addressSources(Assign->Value, RequiredBorrowSlots);
                    }
                }
            }
            hir::forEachChild(Node, Self, Self);
        };
        for (const auto* Stmt : Root.Statements)
        {
            Boundary = Stmt;
            Visit(*Stmt);
        }
        Boundary = nullptr;
        for (std::uint32_t I = 0; I < Body->scopeCount(); ++I)
        {
            for (const auto& Action : Body->scopeActions(hir::CleanupScopeId{I}))
            {
                if (Action.Kind == hir::CleanupActionKind::DeferStmtBlock && Action.DeferBody)
                {
                    Visit(static_cast<const hir::HirStmt&>(*Action.DeferBody));
                }
            }
        }
        // A saved placement address may be a delayed const or a chain of
        // aliases. Keep candidate owners until the forward pass identifies
        // the particular slot that receives each new object.
        if (!PlacementTypes.empty())
        {
            for (std::uint32_t I = 0; I < Body->slotCount(); ++I)
            {
                if (PlacementTypes.contains(Body->slot(hir::LocalSlotId{I}).Type.Index))
                {
                    DestructorSlots.insert(I);
                    RequiredBorrowSlots.insert(I);
                }
            }
        }
        // Intern common dependencies across uses. Each static slot enters the
        // worklist once, including cycles through loop-carried pointer writes.
        const auto Propagate = [&](auto& Required)
        {
            std::vector<std::uint32_t> Work(Required.begin(), Required.end());
            while (!Work.empty())
            {
                const auto Id = Work.back();
                Work.pop_back();
                if (const auto It = Inputs.find(Id); It != Inputs.end())
                {
                    for (const auto Slot : It->second)
                    {
                        if (Required.insert(Slot).second)
                        {
                            Work.push_back(Slot);
                        }
                    }
                }
            }
        };
        for (const auto& [Check, Sources] : RequiredFactsByCheck)
        {
            RequiredBorrowSlots.insert(Sources.begin(), Sources.end());
        }
        Propagate(RequiredBorrowSlots);
        TrackAddressChoices = !MoveInputs.empty() || AssignmentSelf.valid();
        if (TrackAddressChoices)
        {
            RequiredLocationSlots.insert(MoveInputs.begin(), MoveInputs.end());
            RequiredLocationSlots.insert(RequiredBorrowSlots.begin(), RequiredBorrowSlots.end());
        }
        Propagate(RequiredLocationSlots);
        RequiredBorrowSlots.insert(RequiredLocationSlots.begin(), RequiredLocationSlots.end());
        for (const auto Slot : RequiredBorrowSlots)
        {
            if (LastUse[Slot] && !DestructorSlots.contains(Slot))
            {
                ExpiringBorrowSlots[LastUse[Slot]].push_back(Slot);
            }
        }
    }

    void FlowAnalyzer::recordBorrow(hir::LocalSlotId Slot, const hir::HirExpr* Value, FlowState& State)
    {
        INK_RETURN_IF(!RequiredBorrowSlots.contains(Slot.Index));
        recordLocation(Slot, Value, State);
        const auto& Local = Body->slot(Slot);
        const auto Kind = Session.typeTable().get(Local.Type).Kind;
        const bool Cleanup = DestructorSlots.contains(Slot.Index);
        INK_RETURN_IF(Kind != hir::SemTypeKind::Pointer && Kind != hir::SemTypeKind::Reference && !Cleanup);
        const hir::HirDerefExpr* Read = nullptr;
        const bool Fixed = !Local.IsMutable || Local.IsReferenceBinding || Cleanup;
        std::set<BorrowAlternative> Definitions;
        const auto Bind = [&](this auto&& Self, const hir::HirExpr* Expr) -> void
        {
            INK_RETURN_IF(!Expr);
            if (const auto* Conditional = hir::dynCast<hir::HirConditionalExpr>(Expr))
            {
                Self(Conditional->ThenExpr);
                Self(Conditional->ElseExpr);
                return;
            }
            if (const auto* Cast = hir::dynCast<hir::HirCastExpr>(Expr))
            {
                const auto SourceKind = Session.typeTable().get(Cast->Operand->type()).Kind;
                if (SourceKind == hir::SemTypeKind::Pointer || SourceKind == hir::SemTypeKind::Reference)
                {
                    Self(Cast->Operand);
                }
                return;
            }
            const auto* Ref = hir::dynCast<hir::HirSlotRefExpr>(Expr);
            const auto* Take = hir::dynCast<hir::HirMoveSlotExpr>(Expr);
            if (Ref || (Take && Take->PartialMovePath.empty()))
            {
                if (const auto It = State.Borrows.find(Ref ? Ref->Slot.Index : Take->Slot.Index); It != State.Borrows.end())
                {
                    for (auto Def : It->second)
                    {
                        Def.Fixed &= Fixed;
                        Def.CleanupAccess = Read;
                        Definitions.insert(std::move(Def));
                    }
                }
                return;
            }
            const auto* Address = hir::dynCast<hir::HirAddressOfExpr>(Expr);
            const auto* BindRef = hir::dynCast<hir::HirBindRefExpr>(Expr);
            const auto* Place = Address ? Address->PlaceExpr : BindRef ? BindRef->TargetPlace
                                                                       : nullptr;
            if (const auto* Deref = hir::dynCast<hir::HirDerefExpr>(Place))
            {
                Self(Deref->PtrExpr);
                return;
            }
            for (const auto& Path : possibleLocations(Expr, State.Addresses))
            {
                if (!Path.Slot.valid() && !Path.Global.valid())
                {
                    continue;
                }
                BorrowAlternative Fact{.Target = Path, .Origin = Expr, .Fixed = Fixed, .CleanupAccess = Read};
                // An address taken while the slot is vacant is usable only to
                // locate the storage for placement new, not to read its result.
                for (const auto& [Check, Addresses] : State.PendingRestorations)
                {
                    if (!Check.Uncertain && Check.Path.contains(Path) && possibleLocations(Expr, Addresses).contains(Path))
                    {
                        Fact.InvalidatedBy = Check.Origin;
                        break;
                    }
                }
                Definitions.insert(std::move(Fact));
            }
        };
        if (!Cleanup)
        {
            Bind(Value);
        }
        else if (const auto Found = DestructorReads.find(Value); Found != DestructorReads.end())
        {
            for (const auto& [Source, Access] : Found->second)
            {
                Read = Access;
                Bind(Source);
            }
        }
        else if (const auto* Move = hir::dynCast<hir::HirMoveSlotExpr>(Value); Move && Move->PartialMovePath.empty())
        {
            if (const auto It = State.Borrows.find(Move->Slot.Index); It != State.Borrows.end())
            {
                Definitions = It->second;
            }
        }
        if (Definitions.empty())
        {
            State.Borrows.erase(Slot.Index);
        }
        else
        {
            State.Borrows.insert_or_assign(Slot.Index, std::move(Definitions));
        }
    }

    void FlowAnalyzer::invalidateBorrows(const ObjectPath& Path, const hir::HirExpr& Move, FlowState& State, bool WholeBinding, const AddressTable* Related)
    {
        for (auto& [Id, Alternatives] : State.Borrows)
        {
            std::set<BorrowAlternative> Updated;
            for (auto Fact : Alternatives)
            {
                const bool Compatible = !Fact.Fixed || !Related || !Related->contains(Id) || Related->find(Id)->second.contains(Fact.Target);
                if (Compatible && !Fact.InvalidatedBy && Path.contains(Fact.Target))
                {
                    Fact.InvalidatedBy = &Move;
                    Fact.RebindOnRebuild = WholeBinding && Fact.Target == Path;
                }
                Updated.insert(std::move(Fact));
            }
            Alternatives.swap(Updated);
        }
    }

    void FlowAnalyzer::restoreWholeSlotBorrows(hir::LocalSlotId Slot, FlowState& State, const hir::HirExpr* SelectedAddress)
    {
        for (auto& [Id, Alternatives] : State.Borrows)
        {
            std::set<BorrowAlternative> Updated;
            for (auto Fact : Alternatives)
            {
                const auto Reconstructed = [&]()
                {
                    INK_RETURN_IF(!SelectedAddress, true);
                    // With several placement targets only restore an alias
                    // whose own origin implies this exact selected address.
                    const auto Rows = State.RelatedAddresses.find(Id);
                    INK_RETURN_IF(Rows == State.RelatedAddresses.end(), false);
                    const auto Row = Rows->second.find(Fact.Target);
                    INK_RETURN_IF(Row == Rows->second.end(), false);
                    const auto Choices = possibleLocations(SelectedAddress, Row->second);
                    return Choices.size() == 1U && *Choices.begin() == Fact.Target;
                };
                if (Fact.RebindOnRebuild && Fact.Target.Slot == Slot && Reconstructed())
                {
                    Fact.InvalidatedBy = nullptr;
                    Fact.RebindOnRebuild = false;
                }
                Updated.insert(std::move(Fact));
            }
            Alternatives.swap(Updated);
        }
    }

    void FlowAnalyzer::checkAliasUse(const hir::HirExpr* Access, const FlowState& State, bool EmitDiags)
    {
        INK_RETURN_IF(!Access || (!EmitDiags && !CheckingExitBorrows) || (!DeferBoundaries.empty() && !CheckingExitBorrows));
        const auto* Place = Access;
        while (Place)
        {
            if (const auto* Field = hir::dynCast<hir::HirFieldAccessExpr>(Place))
            {
                Place = Field->Base;
            }
            else if (const auto* Element = hir::dynCast<hir::HirTupleElementExpr>(Place))
            {
                Place = Element->Base;
            }
            else if (const auto* Index = hir::dynCast<hir::HirArrayOrSliceIndexExpr>(Place))
            {
                Place = Index->Base;
            }
            else
            {
                break;
            }
        }
        const auto* Deref = hir::dynCast<hir::HirDerefExpr>(Place);
        INK_RETURN_IF(!Deref);
        const auto Check = RequiredFactsByCheck.find(Deref);
        INK_RETURN_IF(Check == RequiredFactsByCheck.end() || ReportedAliasUses.contains(Deref));
        if (const auto& Observe = Session.options().ObserveBorrowCheck)
        {
            std::size_t Selected = 0;
            std::size_t Total = 0;
            for (const auto& [Slot, Alternatives] : State.Borrows)
            {
                Total += Alternatives.size();
                if (Check->second.contains(Slot))
                {
                    Selected += Alternatives.size();
                }
            }
            Observe(Access->span(), Selected, Total);
        }
        const BorrowAlternative* Evidence = nullptr;
        hir::LocalSlotId Source;
        for (const auto Id : Check->second)
        {
            const auto It = State.Borrows.find(Id);
            if (It == State.Borrows.end())
            {
                continue;
            }
            for (const auto& Fact : It->second)
            {
                if (Fact.InvalidatedBy && (Fact.Fixed || CheckingExitBorrows) && (!Evidence || (!Evidence->Fixed && Fact.Fixed)))
                {
                    Evidence = &Fact;
                    Source = hir::LocalSlotId{Id};
                }
            }
        }
        INK_RETURN_IF(!Evidence);
        const auto Name = core::NamePool::instance().text(Body->slot(Source).Name);
        const std::array Notes = {
            core::DiagnosticRelatedInformation{core::DiagnosticRelatedKind::BorrowedHere, Evidence->Origin->source(), Evidence->Origin->span(), {}},
            core::DiagnosticRelatedInformation{core::DiagnosticRelatedKind::FirstMovedHere, Evidence->InvalidatedBy->source(), Evidence->InvalidatedBy->span(), {}},
        };
        if (Evidence->Fixed)
        {
            Session.diagEmitter().emitError<core::DiagnosticKind::SemaInvalidatedAliasAccess>(Access->source(), Access->span(), Notes, "access", Name);
            HadError = true;
        }
        else
        {
            Session.diagEmitter().emitWarning<core::DiagnosticKind::SemaWarnDanglingDeferAlias>(Access->source(), Access->span(), Notes, Name);
        }
        ReportedAliasUses.insert(Deref);
    }
} // namespace ink::sema
