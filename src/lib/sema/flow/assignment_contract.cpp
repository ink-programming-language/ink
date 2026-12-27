#include "ink/sema/flow/flow_analyzer.h"

#include "ink/core/support/macro_utils.h"
#include "ink/hir/hir_visitor.h"
#include "ink/sema/diagnostics/sema_diag_emitter.h"
#include "ink/sema/session/sema_session.h"

#include <algorithm>

namespace ink::sema
{
    void FlowAnalyzer::enterAssignmentMethod()
    {
        AssignmentSelf = {};
        AssignmentSource = {};
        const auto& Header = Body->header();
        INK_RETURN_IF(!Header.Signature.ReceiverType.valid() || !Header.OwnerDef.valid());
        const auto& Receiver = Session.typeTable().get(Header.Signature.ReceiverType);
        INK_RETURN_IF(Receiver.Kind != hir::SemTypeKind::Reference);
        const auto* Info = Session.layoutTable().findNominalInfo(Receiver.ElementType);
        INK_RETURN_IF(!Info);
        const bool Move = Info->MoveAssign.MethodDef == Header.OwnerDef;
        INK_RETURN_IF(!Move && Info->CopyAssign.MethodDef != Header.OwnerDef);
        for (std::uint32_t I = 0; I < Body->slotCount(); ++I)
        {
            const hir::LocalSlotId Slot{I};
            const auto Kind = Body->slot(Slot).Kind;
            if (Kind == hir::LocalSlotKind::ReceiverSelf)
            {
                AssignmentSelf = Slot;
            }
            if (Move && Kind == hir::LocalSlotKind::Param)
            {
                AssignmentSource = Slot;
            }
        }
    }

    void FlowAnalyzer::recordAssignmentWrite(const ObjectPath& Target, const hir::HirExpr* Value, FlowState& State, const hir::HirPlacementNewExpr* Placement)
    {
        // The pointer stored in other.ptr may transfer an independent resource.
        // Only &other.ptr (or an equivalent borrow) points into source storage.
        // Snapshot before killing the destination to make self-copy harmless.
        std::map<ObjectPath, AddressTable> Written;
        const auto Transfer = [&](const ObjectPath& Dest, const AddressTable& Related)
        {
            auto& Context = Written[Dest];
            for (const auto& [Id, Choices] : Related)
            {
                Context[Id].insert(Choices.begin(), Choices.end());
            }
        };
        const auto GatherInit = [](const ObjectPath& Dest, const auto& Init, const auto& Visit)
        {
            const auto Args = Init.OrderedEvalArgs;
            const auto Kind = Init.Plan.InitKind;
            if ((Kind == hir::ConstructInitKind::DirectValueInit || Kind == hir::ConstructInitKind::SynthesizedMemberwiseCopy) && !Args.empty())
            {
                Visit(Visit, Dest, Args.front());
            }
            else if (Kind == hir::ConstructInitKind::AggregateFieldList || Kind == hir::ConstructInitKind::ArrayElementsOrRepeat || Kind == hir::ConstructInitKind::ActiveUnionField)
            {
                const auto Map = Init.ParamToEvalOrderMap;
                for (std::size_t I = 0; I < Args.size(); ++I)
                {
                    ObjectPath Part = Dest;
                    Part.Components.push_back(Kind == hir::ConstructInitKind::ActiveUnionField ? Init.Plan.ActiveUnionFieldIndex : I);
                    Visit(Visit, Part, Args[Map.empty() ? I : Map[I]]);
                }
            }
        };
        const auto Gather = [&](auto&& Recurse, const ObjectPath& Dest, const hir::HirExpr* Source) -> void
        {
            INK_RETURN_IF(!Source);
            if (const auto* Choice = hir::dynCast<hir::HirConditionalExpr>(Source))
            {
                Recurse(Recurse, Dest, Choice->ThenExpr);
                Recurse(Recurse, Dest, Choice->ElseExpr);
                return;
            }
            if (const auto* Cast = hir::dynCast<hir::HirCastExpr>(Source))
            {
                if (Cast->CastKind == hir::HirCastKind::ArrayToSliceView)
                {
                    if (const auto Array = resolveFixedPlace(Cast->Operand); Array && Array->Slot == AssignmentSource)
                    {
                        Transfer(Dest, State.Addresses);
                    }
                }
                else
                {
                    Recurse(Recurse, Dest, Cast->Operand);
                }
                return;
            }
            if (const auto* Ctor = hir::dynCast<hir::HirConstructExpr>(Source))
            {
                GatherInit(Dest, *Ctor, Recurse);
                return;
            }
            if (const auto Address = resolveFixedAddress(Source); Address && Address->Slot == AssignmentSource)
            {
                Transfer(Dest, State.Addresses);
                return;
            }
            auto Read = resolveFixedPlace(Source);
            if (const auto* Move = hir::dynCast<hir::HirMoveSlotExpr>(Source))
            {
                Read = ObjectPath{.Slot = Move->Slot};
            }
            if (const auto* Move = hir::dynCast<hir::HirMovePlaceExpr>(Source))
            {
                Read = resolveFixedPlace(Move->PlaceExpr);
            }
            INK_RETURN_IF(!Read);
            for (const auto& [Borrow, Related] : State.SourceBorrows)
            {
                if (Read->contains(Borrow))
                {
                    ObjectPath Copy = Dest;
                    Copy.Components.insert(Copy.Components.end(), Borrow.Components.begin() + Read->Components.size(), Borrow.Components.end());
                    Transfer(Copy, Related);
                }
            }
        };
        // Placement writes the initialized object here. A separate assignment
        // of its pointer result must instead track the designated storage.
        auto Replaced = Target;
        if (Placement)
        {
            GatherInit(Target, *Placement, Gather);
            if (Placement->IsDirectUnionFieldAddr && !Replaced.Components.empty())
            {
                Replaced.Components.pop_back();
            }
        }
        else
        {
            Gather(Gather, Target, Value);
        }
        std::erase_if(State.SourceBorrows, [&](const auto& Entry)
                      {
                          return Replaced.contains(Entry.first);
                      });
        State.SourceBorrows.merge(Written);
    }

    void FlowAnalyzer::recordIndirectWrite(const hir::HirExpr* Target, const hir::HirExpr* Value, FlowState& State, const hir::HirPlacementNewExpr* Placement)
    {
        // The definition of a saved writeback address and the destination
        // carrying an escaping borrow may come from the same branch. Consult
        // only the addresses that reached this particular destination.
        const bool IsPlace = !Placement;
        auto Previous = State.SourceBorrows;
        for (auto It = Previous.begin(); It != Previous.end();)
        {
            auto Choices = possibleLocations(Target, It->second, IsPlace);
            std::erase_if(Choices, [&](const ObjectPath& Path)
                          {
                              return (!Path.Slot.valid() && !Path.Global.valid()) || Path.contains(It->first);
                          });
            if (!restrictLocations(It->second, Target, IsPlace, Choices, State))
            {
                It = Previous.erase(It);
            }
            else
            {
                ++It;
            }
        }
        const auto Choices = possibleLocations(Target, State.Addresses, IsPlace);
        for (const auto& Path : Choices)
        {
            if (Path.UnknownSuffix || (!Path.Slot.valid() && !Path.Global.valid()))
            {
                continue;
            }
            auto Edge = State;
            recordAssignmentWrite(Path, Value, Edge, Placement);
            for (auto& [Dest, Related] : Edge.SourceBorrows)
            {
                if (Path.contains(Dest) && restrictLocations(Related, Target, IsPlace, {Path}, State))
                {
                    auto& Into = Previous[Dest];
                    for (const auto& [Id, Addresses] : Related)
                    {
                        Into[Id].insert(Addresses.begin(), Addresses.end());
                    }
                }
            }
        }
        State.SourceBorrows = std::move(Previous);
    }

    void FlowAnalyzer::trackAssignmentLifetime(const hir::HirExpr& Expr, FlowState& State, bool EmitDiags)
    {
        std::optional<ObjectPath> Target;
        const auto* New = hir::dynCast<hir::HirPlacementNewExpr>(&Expr);
        if (New)
        {
            Target = resolveFixedAddress(New->PlacementAddress);
        }
        else if (const auto* Drop = hir::dynCast<hir::HirExplicitDeinitExpr>(&Expr))
        {
            Target = resolveFixedPlace(Drop->PlaceExpr);
        }
        else if (const auto* Take = hir::dynCast<hir::HirMovePlaceExpr>(&Expr))
        {
            Target = resolveFixedPlace(Take->PlaceExpr);
        }
        else if (const auto* Delete = hir::dynCast<hir::HirHeapDeleteExpr>(&Expr))
        {
            Target = resolveFixedAddress(Delete->PtrExpr);
        }
        if (!Target && New && AssignmentSource.valid())
        {
            recordIndirectWrite(New->PlacementAddress, nullptr, State, New);
        }
        INK_RETURN_IF(!Target);
        if (Target->Slot == AssignmentSelf && Target->Components.empty())
        {
            // A replacement at the same address is still a lifetime break.
            if (EmitDiags)
            {
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaAssignmentLifetimeViolation>(Expr.source(), Expr.span());
                HadError = true;
            }
            return;
        }
        INK_RETURN_IF(!AssignmentSource.valid());
        if (New)
        {
            recordAssignmentWrite(*Target, nullptr, State, New);
        }
    }

    void FlowAnalyzer::verifyAssignmentExit(const FlowState& State, core::SourceRange Exit)
    {
        INK_RETURN_IF(State.IsDiverged || !AssignmentSource.valid());
        const bool Escape = std::ranges::any_of(State.SourceBorrows, [&](const auto& Entry)
                                                {
                                                    const auto& Path = Entry.first;
                                                    return Path.Slot == AssignmentSelf || Path.Global.valid();
                                                });
        const bool Vacant = std::ranges::any_of(State.PendingRestorations, [&](const auto& Entry)
                                                {
                                                    const auto& Check = Entry.first;
                                                    return !Check.Uncertain && (Check.Path.Slot == AssignmentSelf || Check.Path.Slot == AssignmentSource);
                                                });
        INK_RETURN_IF(!Escape && !Vacant);
        Session.diagEmitter().reportError<core::DiagnosticKind::SemaMoveAssignContractViolation>(Body->header().Source, Exit, Escape ? "a borrow of the source escapes the assignment" : "the source or destination still contains a vacant slot on return");
        HadError = true;
    }
} // namespace ink::sema
