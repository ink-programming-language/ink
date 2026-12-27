#include "ink/sema/flow/flow_analyzer.h"

#include "ink/core/name/name_pool.h"
#include "ink/core/support/macro_utils.h"
#include "ink/hir/hir_visitor.h"
#include "ink/sema/diagnostics/sema_diag_emitter.h"
#include "ink/sema/session/constant_reader.h"
#include "ink/sema/session/sema_session.h"
#include "ink/sema/session/type_display.h"

#include <algorithm>
#include <string>

namespace ink::sema
{
    namespace
    {
        const hir::HirExpr* emptiedPlace(const hir::HirExpr* Expr)
        {
            if (const auto* Move = hir::dynCast<hir::HirMovePlaceExpr>(Expr))
            {
                return Move->PlaceExpr;
            }
            if (const auto* Deinit = hir::dynCast<hir::HirExplicitDeinitExpr>(Expr))
            {
                return Deinit->PlaceExpr;
            }
            return nullptr;
        }
    } // namespace

    AddressSet FlowAnalyzer::possibleLocations(const hir::HirExpr* Expr, const AddressTable& Addresses, bool IsPlace) const
    {
        if (const auto Fixed = IsPlace ? resolveFixedPlace(Expr) : resolveFixedAddress(Expr))
        {
            return {*Fixed};
        }
        if (const auto* Choice = hir::dynCast<hir::HirConditionalExpr>(Expr))
        {
            auto Result = possibleLocations(Choice->ThenExpr, Addresses, IsPlace);
            Result.merge(possibleLocations(Choice->ElseExpr, Addresses, IsPlace));
            return Result;
        }
        if (IsPlace)
        {
            if (const auto* Deref = hir::dynCast<hir::HirDerefExpr>(Expr))
            {
                return possibleLocations(Deref->PtrExpr, Addresses);
            }
            const auto Project = [&](const hir::HirExpr* Base, std::optional<std::uint64_t> Component)
            {
                AddressSet Result;
                for (auto Path : possibleLocations(Base, Addresses, true))
                {
                    if (!Path.UnknownSuffix && (Path.Slot.valid() || Path.Global.valid()))
                    {
                        if (Component)
                        {
                            Path.Components.push_back(*Component);
                        }
                        else
                        {
                            Path.UnknownSuffix = true;
                        }
                    }
                    Result.insert(std::move(Path));
                }
                return Result;
            };
            if (const auto* Field = hir::dynCast<hir::HirFieldAccessExpr>(Expr))
            {
                return Project(Field->Base, Field->FieldIndex);
            }
            if (const auto* Element = hir::dynCast<hir::HirTupleElementExpr>(Expr))
            {
                return Project(Element->Base, Element->ElementIndex);
            }
            if (const auto* Index = hir::dynCast<hir::HirArrayOrSliceIndexExpr>(Expr); Index && Session.typeTable().get(Index->Base->type()).Kind == hir::SemTypeKind::Array)
            {
                const auto* Number = hir::dynCast<hir::HirConstValExpr>(Index->IndexExpr);
                return Project(Index->Base, Number ? readConstantIndex(Session, Number->Value) : std::nullopt);
            }
            return {ObjectPath{}};
        }
        if (const auto* Address = hir::dynCast<hir::HirAddressOfExpr>(Expr))
        {
            return possibleLocations(Address->PlaceExpr, Addresses, true);
        }
        if (const auto* Bind = hir::dynCast<hir::HirBindRefExpr>(Expr))
        {
            return possibleLocations(Bind->TargetPlace, Addresses, true);
        }
        if (const auto* New = hir::dynCast<hir::HirPlacementNewExpr>(Expr))
        {
            return possibleLocations(New->PlacementAddress, Addresses);
        }
        if (const auto* Cast = hir::dynCast<hir::HirCastExpr>(Expr))
        {
            const auto Kind = Session.typeTable().get(Cast->Operand->type()).Kind;
            if (Kind == hir::SemTypeKind::Pointer || Kind == hir::SemTypeKind::Reference)
            {
                return possibleLocations(Cast->Operand, Addresses);
            }
        }
        const auto* Slot = hir::dynCast<hir::HirSlotRefExpr>(Expr);
        const auto* Move = hir::dynCast<hir::HirMoveSlotExpr>(Expr);
        if (Slot || (Move && Move->PartialMovePath.empty()))
        {
            const auto It = Addresses.find(Slot ? Slot->Slot.Index : Move->Slot.Index);
            INK_RETURN_IF(It != Addresses.end(), It->second);
        }
        return {ObjectPath{}};
    }

    bool FlowAnalyzer::restrictLocations(AddressTable& Addresses, const hir::HirExpr* Expr, bool IsPlace, const AddressSet& Selected, const FlowState& State) const
    {
        // A rebuild through a selected address can discharge just one arm.
        // Project the surviving arm onto the other aliases for later writes.
        INK_RETURN_IF(Selected.empty(), false);
        for (auto& [Slot, Choices] : Addresses)
        {
            const auto Rows = State.RelatedAddresses.find(Slot);
            if (Rows == State.RelatedAddresses.end())
            {
                continue;
            }
            std::erase_if(Choices, [&](const ObjectPath& Candidate)
                          {
                              const auto Row = Rows->second.find(Candidate);
                              INK_RETURN_IF(Row == Rows->second.end(), false);
                              for (const auto& Target : possibleLocations(Expr, Row->second, IsPlace))
                              {
                                  INK_RETURN_IF(Selected.contains(Target), false);
                              }
                              return true;
                          });
            if (Choices.empty())
            {
                // A delayed binding can exist only in the arm just removed.
                // Its absence cannot make the other arm unreachable.
                INK_RETURN_IF(State.LocalSlotStates[Slot] == SlotState::Initialized, false);
                Choices.insert(ObjectPath{});
            }
        }
        return true;
    }

    void FlowAnalyzer::recordLocation(hir::LocalSlotId Slot, const hir::HirExpr* Value, FlowState& State)
    {
        INK_RETURN_IF(!RequiredLocationSlots.contains(Slot.Index));
        const auto& Local = Body->slot(Slot);
        const auto Kind = Session.typeTable().get(Local.Type).Kind;
        const bool Cleanup = TrackAddressChoices && DestructorSlots.contains(Slot.Index);
        // A rebindable pointer can improve a warning, but its observed value
        // cannot establish a missing reconstruction or a definite lifetime end.
        INK_RETURN_IF(!Cleanup && ((Local.IsMutable && !Local.IsReferenceBinding) || (Kind != hir::SemTypeKind::Pointer && Kind != hir::SemTypeKind::Reference)));
        const auto Locations = [&](const AddressTable& Context)
        {
            // An owner carries its destructor's actual inputs past their last
            // local use. Project those inputs on each incoming choice before
            // expiring their slots, including when ownership is transferred.
            if (Cleanup)
            {
                if (const auto Reads = DestructorReads.find(Value); Reads != DestructorReads.end())
                {
                    AddressSet Result;
                    for (const auto& [Source, Access] : Reads->second)
                    {
                        Result.merge(possibleLocations(Source, Context));
                    }
                    return Result;
                }
            }
            return possibleLocations(Value, Context);
        };
        auto Values = Locations(State.Addresses);
        for (auto& [Check, Related] : State.PendingRestorations)
        {
            Related[Slot.Index] = Locations(Related);
        }
        for (auto& [Dest, Related] : State.SourceBorrows)
        {
            Related[Slot.Index] = Locations(Related);
        }
        if (TrackAddressChoices)
        {
            // Store only pairwise reaching addresses. A move through a selected
            // pointer later projects the matching row onto its own obligation.
            std::map<ObjectPath, AddressTable> Rows;
            for (const auto& Path : Values)
            {
                Rows[Path][Slot.Index].insert(Path);
            }
            for (auto& [Id, Others] : State.RelatedAddresses)
            {
                if (Id == Slot.Index)
                {
                    continue;
                }
                for (auto& [Path, Related] : Others)
                {
                    auto Choices = Locations(Related);
                    for (const auto& Choice : Choices)
                    {
                        Rows[Choice][Id].insert(Path);
                    }
                    Related[Slot.Index] = std::move(Choices);
                }
            }
            State.RelatedAddresses[Slot.Index] = std::move(Rows);
        }
        State.Addresses[Slot.Index] = std::move(Values);
    }

    void FlowAnalyzer::forgetLocation(std::uint32_t Slot, FlowState& State)
    {
        INK_RETURN_IF(!State.Addresses.erase(Slot));
        State.RelatedAddresses.erase(Slot);
        for (auto& [Id, Rows] : State.RelatedAddresses)
        {
            for (auto& [Path, Related] : Rows)
            {
                Related.erase(Slot);
            }
        }
        for (auto& [Check, Related] : State.PendingRestorations)
        {
            Related.erase(Slot);
        }
        for (auto& [Dest, Related] : State.SourceBorrows)
        {
            Related.erase(Slot);
        }
    }

    void FlowAnalyzer::updateRestoration(const hir::HirExpr& Expr, FlowState& State, bool EmitDiags)
    {
        INK_RETURN_IF(State.IsDiverged);
        if (const auto* Place = emptiedPlace(&Expr))
        {
            const auto Paths = possibleLocations(Place, State.Addresses, true);
            const auto Automatic = [&](const ObjectPath& Path)
            {
                INK_RETURN_IF(!Path.Slot.valid() || Path.UnknownSuffix, false);
                // A manually created resident in a moved binding has no
                // automatic cleanup until the binding itself is assigned.
                INK_RETURN_IF(Path.Components.empty() && State.LocalSlotStates[Path.Slot.Index] == SlotState::MovedFrom, false);
                return !Body->slot(Path.Slot).IsReferenceBinding && Body->slot(Path.Slot).Kind != hir::LocalSlotKind::SretTarget && !isUnionMember(Path);
            };
            if (EmitDiags && Expr.kind() == hir::HirExprKind::MovePlace)
            {
                const bool Owned = std::ranges::all_of(Paths, Automatic);
                const auto Name = Owned && Paths.size() == 1U ? std::string(core::NamePool::instance().text(Body->slot(Paths.begin()->Slot).Name)) : formatTypeName(Session, Place->type());
                Session.diagEmitter().reportWarning<core::DiagnosticKind::SemaWarnManualMove>(Expr.source(), Expr.span(), Name, Owned ? "Reconstruct the original slot with placement new before automatic cleanup." : "Reconstruct the slot before accessing it or allowing its owner to destroy it.");
            }
            for (const auto& Path : Paths)
            {
                if (Path.UnknownSuffix || (!Path.Slot.valid() && !Path.Global.valid()))
                {
                    continue;
                }
                auto Related = State.Addresses;
                if (Paths.size() == 1U)
                {
                    if (Path.Slot.valid() && Path.Components.empty())
                    {
                        State.ManuallyDestroyed.insert(Path.Slot.Index);
                        if (DestructorSlots.contains(Path.Slot.Index))
                        {
                            if ((EmitDiags || CheckingExitBorrows) && Expr.kind() == hir::HirExprKind::ExplicitDeinit)
                            {
                                checkDestructorReads(Path.Slot, State);
                            }
                            State.Borrows.erase(Path.Slot.Index);
                        }
                    }
                }
                else if (!restrictLocations(Related, Place, true, {Path}, State))
                {
                    continue;
                }
                invalidateBorrows(Path, Expr, State, false, &Related);
                const bool AssignmentPart = AssignmentSource.valid() && (Path.Slot == AssignmentSource || Path.Slot == AssignmentSelf) && !Path.Components.empty() && !isUnionMember(Path);
                if (Automatic(Path) || AssignmentPart)
                {
                    State.PendingRestorations.erase({&Expr, Path, true});
                    State.PendingRestorations[{&Expr, Path}] = std::move(Related);
                }
            }
            return;
        }

        const auto* Placement = hir::dynCast<hir::HirPlacementNewExpr>(&Expr);
        INK_RETURN_IF(!Placement);
        const auto Targets = possibleLocations(Placement->PlacementAddress, State.Addresses);
        for (const auto& Target : Targets)
        {
            if (!Target.Slot.valid() || !Target.Components.empty() || Target.UnknownSuffix)
            {
                continue;
            }
            const auto Slot = Target.Slot;
            const auto Before = State.LocalSlotStates[Slot.Index];
            const auto& Local = Body->slot(Slot);
            if (Before == SlotState::MovedFrom && !Local.IsReferenceBinding && !Placement->IsDirectUnionFieldAddr && Local.Type == Placement->Plan.ConstructedType)
            {
                restoreWholeSlotBorrows(Slot, State, Targets.size() == 1U ? nullptr : Placement->PlacementAddress);
            }
            const auto Flags = Session.typeTable().get(Local.Type).Flags;
            if (EmitDiags && !Placement->IsDirectUnionFieldAddr && !Local.IsReferenceBinding && !State.ManuallyDestroyed.contains(Slot.Index) && (Before == SlotState::Initialized || Before == SlotState::MaybeInitialized) && (!hir::hasTypeFlag(Flags, hir::TypeFlags::HasTrivialDrop) || hir::hasTypeFlag(Flags, hir::TypeFlags::IsNonMovable)))
            {
                Session.diagEmitter().reportWarning<core::DiagnosticKind::SemaWarnOverwriteLiveNonTrivial>(Expr.source(), Expr.span());
            }
            State.ManuallyDestroyed.erase(Slot.Index);
        }
        INK_RETURN_IF(State.PendingRestorations.empty());
        std::map<RestorationCheck, AddressTable> Remaining;
        for (const auto& [Check, Related] : State.PendingRestorations)
        {
            const auto Choices = possibleLocations(Placement->PlacementAddress, Related);
            AddressSet Unrestored;
            bool Uncertain = false;
            for (const auto& Address : Choices)
            {
                const bool Unknown = !Address.Slot.valid() && !Address.Global.valid();
                const bool SameType = Placement->Plan.ConstructedType == emptiedPlace(Check.Origin)->type();
                const bool Match = !Address.UnknownSuffix && Address.contains(Check.Path) && (Address != Check.Path || SameType);
                if (!Match)
                {
                    if (SameType && (Unknown || (Address.UnknownSuffix && Address.contains(Check.Path))))
                    {
                        Uncertain = true;
                    }
                    else
                    {
                        Unrestored.insert(Address);
                    }
                }
            }
            if (!Unrestored.empty() || Uncertain)
            {
                auto Next = Check;
                Next.Uncertain |= Unrestored.empty();
                auto Context = Related;
                if (!Unrestored.empty() && Unrestored.size() < Choices.size() && !restrictLocations(Context, Placement->PlacementAddress, false, Unrestored, State))
                {
                    continue;
                }
                auto& Kept = Remaining[Next];
                for (const auto& [Id, Paths] : Context)
                {
                    Kept[Id].insert(Paths.begin(), Paths.end());
                }
            }
        }
        State.PendingRestorations = std::move(Remaining);
    }

    void FlowAnalyzer::verifyRestoration(hir::CleanupScopeId Scope, FlowState& State, core::SourceRange Exit, bool EmitDiags, hir::LocalSlotId Drop)
    {
        std::set<const hir::HirExpr*> Reported;
        std::erase_if(State.PendingRestorations, [&](const auto& Entry)
                      {
                          const auto& Check = Entry.first;
                          const auto Id = Check.Path.Slot;
                          INK_RETURN_IF(Id == AssignmentSelf || Id == AssignmentSource || (Drop.valid() && Drop != Id), false);
                          const auto& Slot = Body->slot(Id);
                          INK_RETURN_IF(Slot.DeclarationScope != Scope, false);
                          const auto* Origin = Check.Origin;
                          if (EmitDiags && !Check.Uncertain && Reported.insert(Origin).second)
                          {
                              const core::DiagnosticRelatedInformation Note{core::DiagnosticRelatedKind::FirstMovedHere, Origin->source(), Origin->span(), {}};
                              Session.diagEmitter().emitError<core::DiagnosticKind::SemaUnrestoredManualMove>(Body->header().Source, Exit, {&Note, 1U}, core::NamePool::instance().text(Slot.Name));
                              HadError = true;
                          }
                          return true;
                      });
    }
} // namespace ink::sema
