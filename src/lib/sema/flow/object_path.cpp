#include "ink/sema/flow/flow_analyzer.h"

#include "ink/core/support/macro_utils.h"
#include "ink/hir/hir_visitor.h"
#include "ink/sema/session/constant_reader.h"
#include "ink/sema/session/sema_session.h"

#include <algorithm>

namespace ink::sema
{
    bool ObjectPath::contains(const ObjectPath& Other) const noexcept
    {
        return Slot == Other.Slot && Global == Other.Global && std::ranges::starts_with(Other.Components, Components);
    }

    std::optional<ObjectPath> FlowAnalyzer::resolveFixedPlace(const hir::HirExpr* Place) const
    {
        INK_RETURN_IF(!Place, std::nullopt);
        if (const auto* Slot = hir::dynCast<hir::HirSlotRefExpr>(Place))
        {
            return ObjectPath{.Slot = Slot->Slot};
        }
        if (const auto* Global = hir::dynCast<hir::HirGlobalRefExpr>(Place))
        {
            return ObjectPath{.Global = Global->GlobalDef};
        }
        if (const auto* Deref = hir::dynCast<hir::HirDerefExpr>(Place))
        {
            return resolveFixedAddress(Deref->PtrExpr);
        }
        if (const auto* Choice = hir::dynCast<hir::HirConditionalExpr>(Place))
        {
            const auto Left = resolveFixedPlace(Choice->ThenExpr);
            INK_RETURN_IF(Left && Left == resolveFixedPlace(Choice->ElseExpr), Left);
            return std::nullopt;
        }
        const auto Project = [&](const hir::HirExpr* Base, std::uint64_t Component)
        {
            auto Root = resolveFixedPlace(Base);
            if (Root)
            {
                Root->Components.push_back(Component);
            }
            return Root;
        };
        if (const auto* Field = hir::dynCast<hir::HirFieldAccessExpr>(Place))
        {
            return Project(Field->Base, Field->FieldIndex);
        }
        if (const auto* Element = hir::dynCast<hir::HirTupleElementExpr>(Place))
        {
            return Project(Element->Base, Element->ElementIndex);
        }
        if (const auto* Subscript = hir::dynCast<hir::HirArrayOrSliceIndexExpr>(Place))
        {
            // A slice owns its descriptor, never the designated storage.
            INK_RETURN_IF(Session.typeTable().get(Subscript->Base->type()).Kind != hir::SemTypeKind::Array, std::nullopt);
            const auto* Index = hir::dynCast<hir::HirConstValExpr>(Subscript->IndexExpr);
            INK_RETURN_IF(!Index, std::nullopt);
            if (const auto Number = readConstantIndex(Session, Index->Value))
            {
                return Project(Subscript->Base, *Number);
            }
        }
        return std::nullopt;
    }

    std::optional<ObjectPath> FlowAnalyzer::resolveFixedAddress(const hir::HirExpr* Address) const
    {
        INK_RETURN_IF(!Address, std::nullopt);
        if (const auto* Block = hir::dynCast<hir::HirStmtExpr>(Address))
        {
            return resolveFixedAddress(Block->ResultExpr);
        }
        if (const auto* Take = hir::dynCast<hir::HirAddressOfExpr>(Address))
        {
            return resolveFixedPlace(Take->PlaceExpr);
        }
        if (const auto* Bind = hir::dynCast<hir::HirBindRefExpr>(Address))
        {
            return resolveFixedPlace(Bind->TargetPlace);
        }
        if (const auto* New = hir::dynCast<hir::HirPlacementNewExpr>(Address))
        {
            return resolveFixedAddress(New->PlacementAddress);
        }
        if (const auto* Slot = hir::dynCast<hir::HirSlotRefExpr>(Address))
        {
            const auto It = FixedAddresses.find(Slot->Slot.Index);
            INK_RETURN_IF(It != FixedAddresses.end(), It->second);
            const auto& Storage = Body->slot(Slot->Slot);
            // An incoming reference designates an external object. Give that
            // object the parameter identity, never ownership of the slot.
            if ((Storage.Kind == hir::LocalSlotKind::Param || Storage.Kind == hir::LocalSlotKind::ReceiverSelf) && Session.typeTable().get(Storage.Type).Kind == hir::SemTypeKind::Reference)
            {
                return ObjectPath{.Slot = Slot->Slot};
            }
        }
        if (const auto* Cast = hir::dynCast<hir::HirCastExpr>(Address))
        {
            switch (Cast->CastKind)
            {
            case hir::HirCastKind::ImplicitAddConst:
            case hir::HirCastKind::ExplicitConstCast:
            case hir::HirCastKind::PtrBitCast:
            case hir::HirCastKind::ClassPtrOrRefUpcast:
                return resolveFixedAddress(Cast->Operand);
            default:
                return std::nullopt;
            }
        }
        if (const auto* Choice = hir::dynCast<hir::HirConditionalExpr>(Address))
        {
            const auto Left = resolveFixedAddress(Choice->ThenExpr);
            INK_RETURN_IF(Left && Left == resolveFixedAddress(Choice->ElseExpr), Left);
        }
        return std::nullopt;
    }

    bool FlowAnalyzer::isUnionMember(const ObjectPath& Path) const
    {
        INK_RETURN_IF(!Path.Slot.valid() || Path.Components.empty(), false);
        auto Type = Body->slot(Path.Slot).Type;
        const auto& Types = Session.typeTable();
        if (Types.get(Type).Kind == hir::SemTypeKind::Reference)
        {
            Type = Types.get(Type).ElementType;
        }
        for (std::size_t I = 0; I < Path.Components.size(); ++I)
        {
            const auto& Value = Types.get(Type);
            if (Value.Kind == hir::SemTypeKind::Array)
            {
                Type = Value.ElementType;
                continue;
            }
            const auto* Info = Session.layoutTable().findNominalInfo(Type);
            const auto* Layout = Session.layoutTable().findLayout(Type);
            const auto Index = Path.Components[I];
            if (Layout != nullptr)
            {
                INK_RETURN_IF(Index >= Layout->Fields.size(), false);
                // Only the immediate member can become inactive. Moving a field
                // inside that member leaves a live but incomplete subobject.
                INK_RETURN_IF(I + 1U == Path.Components.size(), Layout->IsUnion);
                Type = Layout->Fields[Index].FieldType;
            }
            else if (Info != nullptr)
            {
                INK_RETURN_IF(Index >= Info->Fields.size(), false);
                INK_RETURN_IF(I + 1U == Path.Components.size(), Info->IsUnion);
                Type = Info->Fields[Index].FieldType;
            }
            else
            {
                return false;
            }
        }
        return false;
    }

    void FlowAnalyzer::applyScopeExit(hir::CleanupScopeId From, hir::CleanupScopeId To, FlowState& State, core::SourceRange Exit, bool EmitDiags)
    {
        for (auto Scope = From; Scope.valid() && Scope != To && !State.IsDiverged; Scope = Body->scope(Scope).Parent)
        {
            const auto Actions = Body->scopeActions(Scope);
            // Registration already checked captures and patched the HIR. Replay
            // only the reached prefix in reverse on each actual outgoing edge.
            for (auto I = Actions.size(); I && !State.IsDiverged; --I)
            {
                const auto& Action = Actions[I - 1U];
                if (Action.Kind == hir::CleanupActionKind::DropSlotIfFlagged || Action.Kind == hir::CleanupActionKind::DropSlotUnconditional)
                {
                    if (EmitDiags || CheckingExitBorrows)
                    {
                        checkDestructorReads(Action.TargetSlot, State);
                    }
                    checkGuardCleanup(Action.TargetSlot, State, EmitDiags || CheckingExitBorrows);
                    verifyRestoration(Scope, State, Exit, EmitDiags, Action.TargetSlot);
                }
                if (Action.Kind == hir::CleanupActionKind::DeferStmtBlock && Action.DeferBody && I <= DeferEnds[Scope.Index])
                {
                    DeferBoundaries.push_back(DeferBoundary{.Scope = Action.DeferBody->Scope});
                    JumpAccumulator Local;
                    const bool Outer = CheckingExitBorrows;
                    CheckingExitBorrows = Outer || EmitDiags;
                    analyzeBlock(Action.DeferBody, State, Local, false);
                    CheckingExitBorrows = Outer;
                    DeferBoundaries.pop_back();
                }
            }
            if (!State.IsDiverged)
            {
                verifyRestoration(Scope, State, Exit, EmitDiags);
                for (const auto Slot : SlotsByScope[Scope.Index])
                {
                    State.Borrows.erase(Slot.Index);
                    State.ManuallyDestroyed.erase(Slot.Index);
                    forgetLocation(Slot.Index, State);
                    std::erase_if(State.SourceBorrows, [&](const auto& Entry)
                                  {
                                      return Entry.first.Slot == Slot && Slot != AssignmentSelf;
                                  });
                }
            }
        }
    }
} // namespace ink::sema
