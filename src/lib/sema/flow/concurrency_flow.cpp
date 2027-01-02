#include "ink/sema/flow/flow_analyzer.h"
#include "ink/core/name/name_pool.h"
#include "ink/core/support/macro_utils.h"
#include "ink/hir/hir_visitor.h"
#include "ink/sema/diagnostics/sema_diag_emitter.h"
#include "ink/sema/session/sema_session.h"

#include <algorithm>
#include <type_traits>

namespace ink::sema
{
    void FlowAnalyzer::checkCasRetry(const hir::HirExpr* Cond, const hir::HirBlockStmt* LoopBody, const hir::HirBlockStmt* Step) const
    {
        INK_RETURN_IF(!Cond || !LoopBody || !LoopBody->Statements.empty());
        const auto* Not = hir::dynCast<hir::HirUnaryArithExpr>(Cond);
        INK_RETURN_IF(!Not || Not->Op != hir::HirUnaryOpKind::LogicalNot);
        const auto* Call = hir::dynCast<hir::HirCallExpr>(Not->Operand);
        INK_RETURN_IF(!Call || !Call->directTarget() || Call->OrderedEvalArgs.empty());
        const auto Kind = Session.wellKnownItems().identify(Call->directTarget()->Callee);
        INK_RETURN_IF(Kind != WellKnownItemKind::AtomicCompareExchangeOrder && Kind != WellKnownItemKind::AtomicCompareExchangeOrders);
        const auto Index = Call->ParamToEvalOrderMap.empty() ? 0U : Call->ParamToEvalOrderMap.front();
        INK_RETURN_IF(Index >= Call->OrderedEvalArgs.size());
        const auto* Expected = hir::dynCast<hir::HirSlotRefExpr>(Call->OrderedEvalArgs[Index]);
        INK_RETURN_IF(!Expected || !Expected->Slot.valid());
        const auto& Local = Body->slot(Expected->Slot);
        INK_RETURN_IF(Local.Kind != hir::LocalSlotKind::LocalVar || Local.IsReferenceBinding || Local.Name == core::NAME_None);
        // Only warn if the back edge cannot update expected. A nested call may mutate an alias.
        bool MayUpdate = false;
        const auto Visit = [&, &Analyzer = *this](this auto&& Self, const auto& Node) -> void
        {
            INK_RETURN_IF(MayUpdate);
            if constexpr (std::is_base_of_v<hir::HirExpr, std::remove_cvref_t<decltype(Node)>>)
            {
                const auto* Ref = hir::dynCast<hir::HirBindRefExpr>(&Node);
                MayUpdate = hir::dynCast<hir::HirCallExpr>(&Node) || hir::dynCast<hir::HirAddressOfExpr>(&Node) || hir::dynCast<hir::HirMoveSlotExpr>(&Node) || (Ref && !Ref->IsConstRef);
            }
            else if (const auto* Assign = hir::dynCast<hir::HirAssignStmt>(&Node))
            {
                const auto Place = Analyzer.resolveFixedPlace(Assign->Target);
                MayUpdate = !Place || Place->Slot == Expected->Slot;
            }
            hir::forEachChild(Node, Self, Self);
        };
        for (const auto* Arg : Call->OrderedEvalArgs)
        {
            Visit(*Arg);
        }
        if (Step)
        {
            Visit(static_cast<const hir::HirStmt&>(*Step));
        }
        if (!MayUpdate)
        {
            Session.diagEmitter().reportWarning<core::DiagnosticKind::SemaWarnStaleCasExpected>(Cond->source(), Cond->span(), core::NamePool::instance().text(Local.Name));
        }
    }

    void FlowAnalyzer::transferGuard(const ObjectPath& Destination, const hir::HirExpr* Value, FlowState& State) const
    {
        INK_RETURN_IF(!Destination.Slot.valid() || Destination.UnknownSuffix || !Value);
        const auto* Call = hir::dynCast<hir::HirCallExpr>(Value);
        const auto* Direct = Call ? Call->directTarget() : nullptr;
        if (Direct && Direct->Receiver)
        {
            const auto Op = Session.wellKnownItems().identify(Direct->Callee);
            const auto Receiver = resolveFixedAddress(Direct->Receiver);
            if (Op == WellKnownItemKind::RawMutexLock || Op == WellKnownItemKind::RawMutexTryLock || Op == WellKnownItemKind::MutexLock || Op == WellKnownItemKind::MutexTryLock || Op == WellKnownItemKind::RwLockRead || Op == WellKnownItemKind::RwLockTryRead || Op == WellKnownItemKind::RwLockWrite || Op == WellKnownItemKind::RwLockTryWrite)
            {
                State.GuardOwners.erase(Destination);
                if (Receiver && Receiver->Slot.valid() && !Receiver->UnknownSuffix)
                {
                    State.GuardOwners[Destination].insert(*Receiver);
                }
                return;
            }
            const auto* Header = Session.findLoadedDeclHeader(Direct->Callee);
            if (Header && Receiver && Session.wellKnownItems().identify(Header->OwnerDef) == WellKnownItemKind::OptionalType && core::NamePool::instance().text(Header->Name) == "take")
            {
                if (auto Owners = State.GuardOwners.extract(*Receiver))
                {
                    State.GuardOwners.insert_or_assign(Destination, std::move(Owners.mapped()));
                    return;
                }
            }
        }
        INK_RETURN_IF(State.GuardOwners.empty());
        State.GuardOwners.erase(Destination);
        if (const auto* Move = hir::dynCast<hir::HirMoveSlotExpr>(Value); Move && Move->PartialMovePath.empty())
        {
            if (auto Owners = State.GuardOwners.extract(ObjectPath{.Slot = Move->Slot}))
            {
                State.GuardOwners.insert_or_assign(Destination, std::move(Owners.mapped()));
            }
        }
    }

    void FlowAnalyzer::updateGuardCall(const hir::HirCallExpr& Call, FlowState& State) const
    {
        const auto* Direct = Call.directTarget();
        const auto* Intrinsic = Call.intrinsicTarget();
        if ((Intrinsic && Intrinsic->Kind == hir::HirIntrinsicKind::Swap) || (Direct && Session.wellKnownItems().identify(Direct->Callee) == WellKnownItemKind::SwapFunc))
        {
            INK_RETURN_IF(Call.OrderedEvalArgs.size() != 2U);
            const auto Left = resolveFixedAddress(Call.OrderedEvalArgs[0]);
            const auto Right = resolveFixedAddress(Call.OrderedEvalArgs[1]);
            INK_RETURN_IF(!Left || !Right || Left == Right);
            auto A = State.GuardOwners.extract(*Left);
            auto B = State.GuardOwners.extract(*Right);
            if (A)
            {
                State.GuardOwners.emplace(*Right, std::move(A.mapped()));
            }
            if (B)
            {
                State.GuardOwners.emplace(*Left, std::move(B.mapped()));
            }
            return;
        }
        const auto Invalidate = [&](const hir::HirExpr* Arg)
        {
            if (const auto* Ref = hir::dynCast<hir::HirBindRefExpr>(Arg); Ref && !Ref->IsConstRef)
            {
                if (auto Place = resolveFixedPlace(Ref->TargetPlace))
                {
                    State.GuardOwners.erase(*Place);
                }
            }
            if (const auto* Move = hir::dynCast<hir::HirMoveSlotExpr>(Arg))
            {
                State.GuardOwners.erase(ObjectPath{.Slot = Move->Slot});
            }
        };
        if (Direct && Direct->Receiver)
        {
            Invalidate(Direct->Receiver);
        }
        for (const auto* Arg : Call.OrderedEvalArgs)
        {
            Invalidate(Arg);
        }
    }

    void FlowAnalyzer::checkGuardCleanup(hir::LocalSlotId Slot, FlowState& State, bool EmitDiags)
    {
        INK_RETURN_IF(State.GuardOwners.empty() || !Slot.valid());
        std::erase_if(State.GuardOwners, [&](const auto& Entry)
                      {
                          return Entry.first.Slot == Slot;
                      });
        for (auto& [Guard, Mutexes] : State.GuardOwners)
        {
            const auto Removed = std::erase_if(Mutexes, [&](const ObjectPath& Mutex)
                                               {
                                                   return Mutex.Slot == Slot;
                                               });
            if (Removed && EmitDiags)
            {
                const auto& Local = Body->slot(Slot);
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaGuardOutlivesMutex>(Local.Source, Local.Span, core::NamePool::instance().text(Local.Name));
                HadError = true;
            }
        }
    }
} // namespace ink::sema
