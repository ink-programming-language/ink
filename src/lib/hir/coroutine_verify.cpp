#include "coroutine_verify.h"

#include "ink/core/support/macro_utils.h"
#include "ink/hir/hir_visitor.h"

#include <algorithm>
#include <cstdint>
#include <unordered_map>
#include <unordered_set>
#include <variant>
#include <vector>

namespace ink::hir
{
    namespace
    {
        // Each interval contains the static suspension points reached through
        // evaluation edges below its owner. Metadata links do not extend it.
        struct Interval
        {
                std::size_t Begin = 0;
                std::size_t End = 0;

                bool contains(std::size_t Index) const noexcept
                {
                    return Begin <= Index && Index < End;
                }
        };

        struct Suspension
        {
                std::size_t Order = 0;
                LocalSlotId Task;
                bool Present = false;
        };

        struct Graph
        {
                std::unordered_map<const HirExpr*, Interval> Expressions;
                std::vector<Suspension> Points;
        };

        bool collectGraph(const HirFuncBody& Body, Graph& Result)
        {
            const auto& Plan = *Body.CoroutinePlan;
            Result.Points.resize(Plan.SuspendPoints.size());
            std::size_t Count = 0U;
            const auto Record = [&](std::uint32_t Id, LocalSlotId Task = {})
            {
                INK_RETURN_IF(Id >= Result.Points.size() || Result.Points[Id].Present, false);
                Result.Points[Id] = {Count++, Task, true};
                return true;
            };
            using Edge = std::variant<const HirExpr*, const HirStmt*, Interval*>;
            std::vector<Edge> Work{Body.RootBlock};
            const auto Push = [&](const auto& Child)
            {
                Work.emplace_back(&Child);
            };
            while (!Work.empty())
            {
                const auto Current = Work.back();
                Work.pop_back();
                if (auto* const* Exit = std::get_if<Interval*>(&Current))
                {
                    (*Exit)->End = Count;
                    continue;
                }
                if (const auto* Stmt = std::get_if<const HirStmt*>(&Current))
                {
                    if (const auto* Yield = dynCast<HirYieldStmt>(*Stmt))
                    {
                        INK_RETURN_IF(!Plan.isGenerator() || !Record(Yield->SuspendId), false);
                    }
                    forEachChild(**Stmt, Push, Push);
                    continue;
                }
                const auto* Expr = std::get<const HirExpr*>(Current);
                const auto [It, Inserted] = Result.Expressions.try_emplace(Expr, Interval{Count});
                if (!Inserted)
                {
                    // Reusing a pure expression is fine. Sharing a suspension
                    // would make one continuation serve two distinct paths.
                    INK_RETURN_IF(It->second.Begin != It->second.End, false);
                    continue;
                }
                Work.emplace_back(&It->second);
                if (const auto* Await = dynCast<HirAwaitExpr>(Expr))
                {
                    INK_RETURN_IF(!Plan.isAsync() || !Await->Operand || Await->TaskSlot.Index >= Body.LocalSlots.size(), false);
                    const auto& Slot = Body.LocalSlots[Await->TaskSlot.Index];
                    INK_RETURN_IF(Slot.Type != Await->Operand->type() || !Record(Await->SuspendId, Await->TaskSlot), false);
                }
                forEachChild(*Expr, Push, Push);
            }
            return Count == Result.Points.size();
        }

        const HirExpr* reservedOperand(const HirReservation& Entry)
        {
            if (Entry.Kind == ReservationKind::Allocation)
            {
                return !Entry.EvalIndex ? dynCast<HirHeapNewExpr>(Entry.Owner) : nullptr;
            }
            if (Entry.Kind == ReservationKind::Receiver)
            {
                const auto* Call = dynCast<HirCallExpr>(Entry.Owner);
                const bool ValidTarget = Call && !Entry.EvalIndex && (Call->directTarget() || (Call->indirectTarget() && !Call->indirectTarget()->isSingleSlot()));
                return ValidTarget ? Call->calleeOrReceiver() : nullptr;
            }
            INK_RETURN_IF(Entry.Kind != ReservationKind::Argument || !Entry.EvalIndex, nullptr);
            const auto Select = [&](const auto& Expr) -> const HirExpr*
            {
                if constexpr (requires { Expr.OrderedEvalArgs; })
                {
                    INK_RETURN_IF(*Entry.EvalIndex < Expr.OrderedEvalArgs.size(), Expr.OrderedEvalArgs[*Entry.EvalIndex]);
                }
                return nullptr;
            };
            return visitHir(*Entry.Owner, Select);
        }

        using Reservations = std::unordered_map<std::uint32_t, const HirReservation*>;

        bool collectReservations(const HirFuncBody& Body, const Graph& Nodes, Reservations& BySlot)
        {
            std::unordered_map<const HirExpr*, std::unordered_set<std::uint64_t>> Keys;
            for (const auto& Entry : Body.CoroutinePlan->Reservations)
            {
                INK_RETURN_IF(Entry.Slot.Index >= Body.LocalSlots.size() || !Nodes.Expressions.contains(Entry.Owner), false);
                const auto* Operand = reservedOperand(Entry);
                INK_RETURN_IF(!Operand || Operand->type() != Body.LocalSlots[Entry.Slot.Index].Type, false);
                const auto Key = (static_cast<std::uint64_t>(Entry.Kind) << 32U) | Entry.EvalIndex.value_or(0U);
                INK_RETURN_IF(!Keys[Entry.Owner].insert(Key).second || !BySlot.emplace(Entry.Slot.Index, &Entry).second, false);
            }
            return true;
        }

        bool verifyPoint(const HirFuncBody& Body, const Graph& Nodes, const Reservations& BySlot, std::size_t Id)
        {
            const auto& Point = Body.CoroutinePlan->SuspendPoints[Id];
            if (!Point.IsReachable)
            {
                return Point.LiveSlots.empty() && Point.LiveFlags.empty() && Point.SavedPlaces.empty() && Point.PendingArgs.empty() && Point.Cleanup.empty();
            }
            const auto& Site = Nodes.Points[Id];
            std::unordered_set<std::uint32_t> Live, Flags;
            std::unordered_set<const HirExpr*> Places;
            for (const auto Slot : Point.LiveSlots)
            {
                INK_RETURN_IF(Slot.Index >= Body.LocalSlots.size() || !Live.insert(Slot.Index).second, false);
            }
            for (const auto Flag : Point.LiveFlags)
            {
                INK_RETURN_IF(Flag.Index >= Body.DropFlagCount || !Flags.insert(Flag.Index).second, false);
            }
            for (const auto* Place : Point.SavedPlaces)
            {
                INK_RETURN_IF(!Nodes.Expressions.contains(Place) || !Places.insert(Place).second, false);
            }
            if (Site.Task.valid())
            {
                const auto Flag = Body.LocalSlots[Site.Task.Index].DropFlag;
                INK_RETURN_IF(!Live.contains(Site.Task.Index) || (Flag.valid() && !Flags.contains(Flag.Index)), false);
            }
            const auto ValidPath = [&](PartialMovePath Path)
            {
                for (const auto& Step : Path.Steps)
                {
                    INK_RETURN_IF(Step.Kind == PartialMoveStepKind::DynamicArrayIndex && !Live.contains(Step.DynamicIndexSlot.Index), false);
                }
                return !Path.Steps.empty();
            };
            std::unordered_set<std::uint32_t> Scopes, Storage, Complete, Parts;
            auto Pending = Point.PendingArgs.size();
            for (const auto& Action : Point.Cleanup)
            {
                using enum SuspendCleanupKind;
                if (Action.Kind == Scope)
                {
                    const auto Index = Action.Scope.Index;
                    INK_RETURN_IF(Index >= Body.CleanupScopes.size() || !Scopes.insert(Index).second || Action.DeferEnd > Body.CleanupScopes[Index].Actions.size(), false);
                    continue;
                }
                const auto Index = Action.Value.Slot.Index;
                INK_RETURN_IF(!Live.contains(Index) || Storage.contains(Index), false);
                INK_RETURN_IF(Action.Value.ConditionFlag.valid() && !Flags.contains(Action.Value.ConditionFlag.Index), false);
                INK_RETURN_IF(!std::ranges::all_of(Action.Value.PartialMoveExclusions, ValidPath), false);
                if (Action.Kind == InitializedPart)
                {
                    INK_RETURN_IF(!ValidPath(Action.Part) || Complete.contains(Index), false);
                    Parts.insert(Index);
                    continue;
                }
                if (Action.Kind == Temporary)
                {
                    INK_RETURN_IF(!Complete.insert(Index).second || Parts.contains(Index) || BySlot.contains(Index), false);
                    continue;
                }
                const auto Found = BySlot.find(Index);
                INK_RETURN_IF(Found == BySlot.end(), false);
                const auto& Entry = *Found->second;
                INK_RETURN_IF(!Nodes.Expressions.find(Entry.Owner)->second.contains(Site.Order), false);
                INK_RETURN_IF((Entry.Kind == ReservationKind::Allocation) != (Action.Kind == Allocation), false);
                if (Action.Kind == PendingArg)
                {
                    INK_RETURN_IF(!Complete.insert(Index).second || Parts.contains(Index), false);
                    continue;
                }
                if (Action.Kind == ArgumentStorage)
                {
                    INK_RETURN_IF(Pending == 0U || Point.PendingArgs[--Pending].Index != Index, false);
                }
                Storage.insert(Index);
            }
            for (const auto Index : Complete)
            {
                INK_RETURN_IF(BySlot.contains(Index) && !Storage.contains(Index), false);
            }
            for (const auto Index : Parts)
            {
                INK_RETURN_IF(BySlot.contains(Index) && !Storage.contains(Index), false);
            }
            return Pending == 0U;
        }
    } // namespace

    bool verifyCoroutinePlan(const HirFuncBody& Body, const TypeTable& Types)
    {
        const auto& Plan = *Body.CoroutinePlan;
        INK_RETURN_IF(!Body.Signature.ReturnType.valid() || Types.get(Body.Signature.ReturnType).InstanceKey != Plan.HandleCtor.InstanceKey, false);
        Graph Nodes;
        Reservations BySlot;
        INK_RETURN_IF(!collectGraph(Body, Nodes) || !collectReservations(Body, Nodes, BySlot), false);
        for (std::size_t Id = 0; Id < Plan.SuspendPoints.size(); ++Id)
        {
            INK_RETURN_IF(!verifyPoint(Body, Nodes, BySlot, Id), false);
        }
        return true;
    }
} // namespace ink::hir
