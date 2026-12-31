#include "ink/sema/flow/flow_analyzer.h"

#include "ink/core/support/macro_utils.h"
#include "ink/hir/hir_visitor.h"
#include "ink/sema/session/sema_session.h"

#include <algorithm>
#include <limits>
#include <type_traits>
#include <unordered_map>
#include <vector>

namespace ink::sema
{
    // Edges follow evaluation order, including abrupt exits. A read propagates
    // backwards until a complete write. Taking an address propagates forwards
    // until the next lifetime: a child operation can retain it without the
    // parent ever reading the object after resumption.
    class FlowAnalyzer::SuspensionLiveness final
    {
        public:
            explicit SuspensionLiveness(FlowAnalyzer& Flow)
                : Flow(Flow),
                  Body(*Flow.Body),
                  Points(Flow.RecordedSuspensions.size()),
                  DeferEnds(Body.scopeCount())
            {
            }

            void run()
            {
                resolveAssignmentStorage();
                visitStmt(Body.rootBlock());
                cleanupScope(Body.paramCleanupScope(), 0U);
                propagate();
                for (std::uint32_t Id = 0; Id < Points.size(); ++Id)
                {
                    publish(Id);
                }
            }

        private:
            using Index = std::size_t;
            static constexpr Index None = std::numeric_limits<Index>::max();

            struct Node
            {
                    std::vector<Index> Previous;
                    std::vector<Index> Next;
                    Index Written = None;
                    Index LifetimeBoundary = None;
                    hir::CleanupScopeId EndedScope;
                    Index Suspension = None;
            };

            struct Point
            {
                    std::vector<hir::LocalSlotId> Live;
                    std::vector<hir::DropFlagId> Flags;
                    std::vector<hir::LocalSlotId> Addresses;
            };

            Index newNode()
            {
                Graph.emplace_back();
                return Graph.size() - 1U;
            }

            void edge(Index From, Index To)
            {
                Graph[From].Next.push_back(To);
                Graph[To].Previous.push_back(From);
            }

            Index advance()
            {
                const auto Next = newNode();
                edge(Current, Next);
                Current = Next;
                return Current;
            }

            template <typename T>
            void fork(const T* Then, const T* Else = nullptr)
            {
                const auto Visit = [&](const T* Arm)
                {
                    if constexpr (std::is_base_of_v<hir::HirExpr, T>)
                    {
                        visitExpr(Arm);
                    }
                    else
                    {
                        visitStmt(Arm);
                    }
                };
                const auto Start = Current;
                advance();
                Visit(Then);
                const auto End = advance();
                Current = Start;
                advance();
                Visit(Else);
                edge(Current, End);
                Current = End;
            }

            Index flagKey(hir::DropFlagId Flag) const
            {
                return static_cast<Index>(Body.slotCount()) + Flag.Index;
            }

            void read(hir::LocalSlotId Slot)
            {
                if (Slot.valid())
                {
                    Reads[Slot.Index].push_back(Current);
                }
            }

            void test(hir::DropFlagId Flag)
            {
                if (Flag.valid())
                {
                    Reads[flagKey(Flag)].push_back(Current);
                }
            }

            void writeFlag(hir::DropFlagId Flag)
            {
                if (Flag.valid())
                {
                    Graph[advance()].Written = flagKey(Flag);
                }
            }

            void write(hir::LocalSlotId Slot, bool Begin = false)
            {
                INK_RETURN_IF(!Slot.valid());
                auto& Node = Graph[advance()];
                Node.Written = Slot.Index;
                if (Begin)
                {
                    Node.LifetimeBoundary = Slot.Index;
                }
                writeFlag(Body.slot(Slot).DropFlag);
            }

            void readPath(std::span<const hir::PartialMoveStep> Steps)
            {
                for (const auto& Step : Steps)
                {
                    if (Step.Kind == hir::PartialMoveStepKind::DynamicArrayIndex)
                    {
                        read(Step.DynamicIndexSlot);
                    }
                }
            }

            void cleanupValue(hir::LocalSlotId Slot, hir::DropFlagId Flag, std::span<const hir::PartialMovePath> Paths)
            {
                read(Slot);
                test(Flag);
                for (const auto& Path : Paths)
                {
                    readPath(Path.Steps);
                }
            }

            void cleanupScope(hir::CleanupScopeId Scope, std::size_t End)
            {
                INK_RETURN_IF(!Scope.valid());
                const auto Actions = Body.scopeActions(Scope);
                for (auto I = Actions.size(); I > 0U; --I)
                {
                    const auto& Action = Actions[I - 1U];
                    if (Action.Kind == hir::CleanupActionKind::DeferStmtBlock)
                    {
                        if (I <= End)
                        {
                            visitStmt(Action.DeferBody);
                        }
                    }
                    else if (Action.Kind != hir::CleanupActionKind::Inactive)
                    {
                        cleanupValue(Action.TargetSlot, Action.ConditionFlag, Action.PartialMoveExclusions);
                    }
                }
                Graph[advance()].EndedScope = Scope;
            }

            void exitScopes(hir::CleanupScopeId Scope, hir::CleanupScopeId Stop)
            {
                for (; Scope.valid() && Scope != Stop; Scope = Body.scope(Scope).Parent)
                {
                    cleanupScope(Scope, DeferEnds[Scope.Index]);
                }
            }

            // Record the storage behind the location, without replaying an
            // index, a call, or any other side effect which located it.
            void retainPlace(const hir::HirExpr* Expr, Point* Saved = nullptr)
            {
                INK_RETURN_IF(!Expr);
                if (const auto* Ref = hir::dynCast<hir::HirSlotRefExpr>(Expr))
                {
                    if (Saved)
                    {
                        Saved->Addresses.push_back(Ref->Slot);
                    }
                    else
                    {
                        Exposures[Ref->Slot.Index].push_back(Current);
                        if (Body.slot(Ref->Slot).Kind == hir::LocalSlotKind::StmtTemporary)
                        {
                            ExposedTemporaries.push_back(Ref->Slot);
                        }
                    }
                }
                else if (const auto* Field = hir::dynCast<hir::HirFieldAccessExpr>(Expr))
                {
                    retainPlace(Field->Base, Saved);
                }
                else if (const auto* Tuple = hir::dynCast<hir::HirTupleElementExpr>(Expr))
                {
                    retainPlace(Tuple->Base, Saved);
                }
                else if (const auto* Element = hir::dynCast<hir::HirArrayOrSliceIndexExpr>(Expr))
                {
                    if (Flow.Session.typeTable().get(Element->Base->type()).Kind == hir::SemTypeKind::Array)
                    {
                        retainPlace(Element->Base, Saved);
                    }
                }
                else if (const auto* Seq = hir::dynCast<hir::HirStmtExpr>(Expr))
                {
                    retainPlace(Seq->ResultExpr, Saved);
                }
                else if (const auto* Choice = hir::dynCast<hir::HirConditionalExpr>(Expr))
                {
                    retainPlace(Choice->ThenExpr, Saved);
                    retainPlace(Choice->ElseExpr, Saved);
                }
                else if (const auto* Cast = hir::dynCast<hir::HirCastExpr>(Expr))
                {
                    retainPlace(Cast->Operand, Saved);
                }
                else if (const auto* Bind = hir::dynCast<hir::HirBindRefExpr>(Expr))
                {
                    retainPlace(Bind->TargetPlace, Saved);
                }
                else if (const auto* Deref = hir::dynCast<hir::HirDerefExpr>(Expr))
                {
                    retainPlace(Deref->PtrExpr, Saved);
                }
            }

            const SuspensionPrefix& prefix(std::uint32_t Id) const
            {
                static const SuspensionPrefix Empty;
                return Id < Flow.SuspensionPrefixes.size() ? Flow.SuspensionPrefixes[Id] : Empty;
            }

            // Assignment modes are not known when reservations are made.
            // Recover the actual RHS storage and account for both locations
            // when the runtime flag selects between update and initialization.
            void resolveAssignmentStorage()
            {
                for (std::size_t Id = 0; Id < std::min(Flow.SuspensionPrefixes.size(), Points.size()); ++Id)
                {
                    auto& Prefix = Flow.SuspensionPrefixes[Id];
                    auto& Snapshot = Flow.RecordedSuspensions[Id];
                    if (!Snapshot.Reached)
                    {
                        continue;
                    }
                    for (const auto& Write : Prefix.PartialWrites)
                    {
                        const auto& Assign = *Write.Assign;
                        auto Storage = Assign.Plan.OwnedSourceSlot;
                        const auto* Target = hir::dynCast<hir::HirSlotRefExpr>(Assign.Target);
                        if (Target && (!Storage.valid() || Assign.Mode != hir::AssignmentMode::Update))
                        {
                            Prefix.PartialHosts.push_back(Target->Slot);
                            if (!Storage.valid())
                            {
                                Storage = Target->Slot;
                            }
                        }
                        if (Storage.valid())
                        {
                            Prefix.PartialHosts.push_back(Storage);
                            for (auto I = Write.Begin; I < Write.End; ++I)
                            {
                                Snapshot.Cleanup[Prefix.Cleanup.size() - 1U - I].Value.Slot = Storage;
                            }
                        }
                    }
                }
            }

            void suspend(std::uint32_t Id, hir::LocalSlotId Task = {})
            {
                INK_RETURN_IF(Id >= Points.size() || !Flow.RecordedSuspensions[Id].Reached);
                write(Task, true);
                const auto Site = advance();
                Graph[Site].Suspension = Id;
                if (Task.valid())
                {
                    read(Task);
                    test(Body.slot(Task).DropFlag);
                }
                for (const auto* Place : prefix(Id).Places)
                {
                    retainPlace(Place, &Points[Id]);
                }
                // This path terminates independently. A deferred store must
                // neither kill a resumption read nor feed an enclosing loop.
                advance();
                for (const auto& Action : Flow.RecordedSuspensions[Id].Cleanup)
                {
                    if (Action.Kind == hir::SuspendCleanupKind::Scope)
                    {
                        cleanupScope(Action.Scope, Action.DeferEnd);
                    }
                    else
                    {
                        cleanupValue(Action.Value.Slot, Action.Value.ConditionFlag, Action.Value.PartialMoveExclusions);
                        readPath(Action.Part.Steps);
                    }
                }
                Current = Site;
                advance();
            }

            // A child can borrow even a trivial argument temporary across an
            // await. Its address stops escaping at the full expression's end.
            void visitFullExpr(const hir::HirExpr* First, const hir::HirExpr* Second = nullptr)
            {
                const auto Start = ExposedTemporaries.size();
                visitExpr(First);
                visitExpr(Second);
                while (ExposedTemporaries.size() > Start)
                {
                    Graph[advance()].LifetimeBoundary = ExposedTemporaries.back().Index;
                    ExposedTemporaries.pop_back();
                }
            }

            void visitExpr(const hir::HirExpr* Expr)
            {
                INK_RETURN_IF(!Expr);
                if (const auto* Cond = hir::dynCast<hir::HirConditionalExpr>(Expr))
                {
                    visitExpr(Cond->Cond);
                    fork(Cond->ThenExpr, Cond->ElseExpr);
                    return;
                }
                if (const auto* Logic = hir::dynCast<hir::HirShortCircuitLogicalExpr>(Expr))
                {
                    visitExpr(Logic->Lhs);
                    fork(Logic->Rhs);
                    return;
                }
                if (const auto* Seq = hir::dynCast<hir::HirStmtExpr>(Expr))
                {
                    visitBlock(Seq->Block, Seq->ResultExpr);
                    return;
                }
                const auto Visit = [&](const hir::HirExpr& Value)
                {
                    visitExpr(&Value);
                };
                hir::forEachChild(*Expr, Visit, [](const hir::HirStmt&)
                                  {
                                  });
                if (const auto* Ref = hir::dynCast<hir::HirSlotRefExpr>(Expr))
                {
                    read(Ref->Slot);
                }
                else if (const auto* Move = hir::dynCast<hir::HirMoveSlotExpr>(Expr))
                {
                    read(Move->Slot);
                    readPath(Move->PartialMovePath);
                    if (Move->PartialMovePath.empty())
                    {
                        write(Move->Slot);
                    }
                }
                else if (const auto* Addr = hir::dynCast<hir::HirAddressOfExpr>(Expr))
                {
                    retainPlace(Addr->PlaceExpr);
                }
                else if (const auto* Bind = hir::dynCast<hir::HirBindRefExpr>(Expr))
                {
                    retainPlace(Bind->TargetPlace);
                }
                else if (const auto* Slice = hir::dynCast<hir::HirSliceRangeExpr>(Expr))
                {
                    retainPlace(Slice->Base);
                }
                else if (const auto* Cast = hir::dynCast<hir::HirCastExpr>(Expr); Cast && Cast->CastKind == hir::HirCastKind::ArrayToSliceView)
                {
                    retainPlace(Cast->Operand);
                }
                else if (const auto* Await = hir::dynCast<hir::HirAwaitExpr>(Expr))
                {
                    suspend(Await->SuspendId, Await->TaskSlot);
                }
                else if (const auto* Call = hir::dynCast<hir::HirCallExpr>(Expr); (Call && Call->IsNoReturn) || hir::isa<hir::HirTrapExpr>(Expr))
                {
                    Current = newNode();
                }
            }

            void visitBlock(const hir::HirBlockStmt* Block, const hir::HirExpr* Result = nullptr)
            {
                INK_RETURN_IF(!Block);
                const auto Exit = Block->BreakTargetId ? newNode() : None;
                if (Exit != None)
                {
                    Breaks[Block->BreakTargetId] = Exit;
                }
                if (Block->Scope.valid())
                {
                    DeferEnds[Block->Scope.Index] = 0;
                }
                for (const auto* Stmt : Body.blockStatements(Block))
                {
                    visitStmt(Stmt);
                }
                visitExpr(Result);
                if (Block->Scope.valid())
                {
                    cleanupScope(Block->Scope, DeferEnds[Block->Scope.Index]);
                }
                if (Exit != None)
                {
                    edge(Current, Exit);
                    Current = Exit;
                }
            }

            void visitLoop(const auto& Loop, bool PostTest, const hir::HirBlockStmt* Step = nullptr)
            {
                const auto Header = advance();
                const auto Continue = newNode();
                const auto Exit = newNode();
                Breaks[Loop.LoopTargetId] = Exit;
                Continues[Loop.LoopTargetId] = Continue;
                const auto Condition = [&]()
                {
                    visitFullExpr(Loop.Cond);
                    if (!Loop.CondIsLiteralTrue)
                    {
                        edge(Current, Exit);
                        advance();
                    }
                };
                if (!PostTest)
                {
                    Condition();
                }
                visitStmt(Loop.BodyBlock);
                edge(Current, Continue);
                Current = Continue;
                visitStmt(Step);
                if (PostTest)
                {
                    Condition();
                }
                edge(Current, Header);
                Current = Exit;
            }

            void visitSwitch(const hir::HirSwitchStmt& Switch)
            {
                for (const auto* Init : Switch.InitStmts)
                {
                    visitStmt(Init);
                }
                visitFullExpr(Switch.Scrutinee);
                const auto Test = Current;
                const auto Exit = newNode();
                Breaks[Switch.SwitchTargetId] = Exit;
                const auto Branch = [&](const hir::HirBlockStmt* Arm)
                {
                    Current = Test;
                    advance();
                    visitStmt(Arm);
                    edge(Current, Exit);
                };
                for (const auto& Arm : Switch.Arms)
                {
                    Branch(Arm.Body);
                }
                if (Switch.DefaultBlock || !Switch.CasesCoverFullDomain)
                {
                    Branch(Switch.DefaultBlock);
                }
                Current = Exit;
                cleanupScope(Switch.ScrutineeScope, 0U);
                cleanupScope(Switch.InitScope, 0U);
            }

            static bool readsPriorValue(const hir::AssignmentUpdate& Update)
            {
                using Kind = hir::AssignmentUpdateKind;
                switch (Update.Kind)
                {
                case Kind::None:
                case Kind::TrivialBitwiseStore:
                case Kind::UnalignedPackedScalarOp:
                    return false;
                case Kind::Elementwise:
                    return std::ranges::any_of(Update.Elements, readsPriorValue);
                default:
                    return true;
                }
            }

            void visitAssign(const hir::HirAssignStmt& Assign)
            {
                const auto* Target = hir::dynCast<hir::HirSlotRefExpr>(Assign.Target);
                visitFullExpr(Target ? nullptr : Assign.Target, Assign.Value);
                INK_RETURN_IF(!Target);
                const auto Flag = Body.slot(Target->Slot).DropFlag;
                if (Assign.Mode == hir::AssignmentMode::ConditionalInitOrUpdate || (Assign.Mode == hir::AssignmentMode::FirstOrRebuildInit && Assign.Plan.OwnedSourceSlot.valid()))
                {
                    test(Flag);
                }
                // A builtin whole-value store kills the old value. Compound
                // and user-defined updates can inspect its previous value.
                if (Assign.isCompoundAssign() || readsPriorValue(Assign.Plan.Update))
                {
                    read(Target->Slot);
                }
                write(Target->Slot);
            }

            void visitStmt(const hir::HirStmt* Stmt)
            {
                INK_RETURN_IF(!Stmt);
                using enum hir::HirStmtKind;
                switch (Stmt->kind())
                {
                case Block:
                    visitBlock(hir::cast<hir::HirBlockStmt>(Stmt));
                    break;
                case SlotInit:
                    {
                        const auto& Init = *hir::cast<hir::HirSlotInitStmt>(Stmt);
                        visitFullExpr(Init.InitValue);
                        write(Init.Slot, true);
                        break;
                    }
                case Assign:
                    visitAssign(*hir::cast<hir::HirAssignStmt>(Stmt));
                    break;
                case Expr:
                    visitFullExpr(hir::cast<hir::HirExprStmt>(Stmt)->Expr);
                    break;
                case SetDropFlag:
                    writeFlag(hir::cast<hir::HirSetDropFlagStmt>(Stmt)->Flag);
                    break;
                case If:
                    {
                        const auto& Branch = *hir::cast<hir::HirIfStmt>(Stmt);
                        visitFullExpr(Branch.Cond);
                        fork(Branch.ThenBlock, Branch.ElseBlock);
                        break;
                    }
                case While:
                    visitLoop(*hir::cast<hir::HirWhileStmt>(Stmt), false);
                    break;
                case DoWhile:
                    visitLoop(*hir::cast<hir::HirDoWhileStmt>(Stmt), true);
                    break;
                case ForClassic:
                    {
                        const auto& Loop = *hir::cast<hir::HirForClassicStmt>(Stmt);
                        for (const auto* Init : Loop.InitStmts)
                        {
                            visitStmt(Init);
                        }
                        visitLoop(Loop, false, Loop.StepBlock);
                        cleanupScope(Loop.InitScope, 0U);
                        break;
                    }
                case Switch:
                    visitSwitch(*hir::cast<hir::HirSwitchStmt>(Stmt));
                    break;
                case Yield:
                    {
                        const auto& Out = *hir::cast<hir::HirYieldStmt>(Stmt);
                        visitFullExpr(Out.Value);
                        suspend(Out.SuspendId);
                        break;
                    }
                case Return:
                    {
                        const auto& Ret = *hir::cast<hir::HirReturnStmt>(Stmt);
                        visitFullExpr(Ret.Value);
                        exitScopes(Ret.FromScope, {});
                        Current = newNode();
                        break;
                    }
                case Break:
                case Continue:
                    {
                        const auto& Jump = *hir::cast<hir::HirJumpStmt>(Stmt);
                        exitScopes(Jump.FromScope, Jump.TargetScope);
                        auto& Targets = Stmt->kind() == Break ? Breaks : Continues;
                        const auto It = Targets.find(Jump.TargetLoopOrSwitchId);
                        if (It != Targets.end())
                        {
                            edge(Current, It->second);
                        }
                        Current = newNode();
                        break;
                    }
                case DeferReg:
                    {
                        const auto& Reg = *hir::cast<hir::HirDeferRegStmt>(Stmt);
                        DeferEnds[Reg.Scope.Index] = Reg.ActionIndex + 1U;
                        break;
                    }
                case Unreachable:
                    Current = newNode();
                    break;
                case RollbackClassVptr:
                    break;
                }
            }

            void propagate()
            {
                std::vector<Index> Work{0U};
                std::vector<bool> Reachable(Graph.size());
                while (!Work.empty())
                {
                    const auto I = Work.back();
                    Work.pop_back();
                    if (!Reachable[I])
                    {
                        Reachable[I] = true;
                        Work.insert(Work.end(), Graph[I].Next.begin(), Graph[I].Next.end());
                    }
                }
                // Each (fact, node) pair is visited at most once per direction,
                // including on backedges and jumps to an enclosing loop.
                std::vector<Index> Seen(Graph.size(), None);
                const auto Solve = [&](auto& Seeds, bool Forward)
                {
                    for (auto& [Key, Pending] : Seeds)
                    {
                        const auto Scope = Forward ? Body.slot({static_cast<std::uint32_t>(Key)}).DeclarationScope : hir::CleanupScopeId{};
                        while (!Pending.empty())
                        {
                            const auto I = Pending.back();
                            Pending.pop_back();
                            if (!Reachable[I] || Seen[I] == Key)
                            {
                                continue;
                            }
                            Seen[I] = Key;
                            const auto& Node = Graph[I];
                            if (Node.Suspension != None)
                            {
                                auto& Result = Points[Node.Suspension];
                                if (Forward)
                                {
                                    Result.Addresses.push_back({static_cast<std::uint32_t>(Key)});
                                }
                                else if (Key < Body.slotCount())
                                {
                                    Result.Live.push_back({static_cast<std::uint32_t>(Key)});
                                }
                                else
                                {
                                    Result.Flags.push_back({static_cast<std::uint32_t>(Key - Body.slotCount())});
                                }
                            }
                            if (!Forward && Node.Written == Key)
                            {
                                continue;
                            }
                            for (const auto Next : Forward ? Node.Next : Node.Previous)
                            {
                                if (Forward && (Graph[Next].LifetimeBoundary == Key || (Scope.valid() && Graph[Next].EndedScope == Scope)))
                                {
                                    continue;
                                }
                                Pending.push_back(Next);
                            }
                        }
                    }
                };
                Solve(Reads, false);
                std::ranges::fill(Seen, None);
                Solve(Exposures, true);
            }

            void publish(std::uint32_t Id)
            {
                const auto& Snapshot = Flow.RecordedSuspensions[Id];
                if (!Snapshot.Reached)
                {
                    Body.setSuspendPoint(Id, {});
                    return;
                }
                const auto& Prefix = prefix(Id);
                auto& [Live, Flags, Addresses] = Points[Id];
                // A false flag can still be read on cancellation, even when
                // there is no initialized object to preserve behind it.
                std::erase_if(Live, [&](hir::LocalSlotId Slot)
                              {
                                  return !std::ranges::binary_search(Snapshot.Initialized, Slot.Index, {}, &hir::LocalSlotId::Index);
                              });
                // Moving out invalidates the value, but a direct borrow can
                // be used again after rebuilding the very same storage.
                Live.insert(Live.end(), Addresses.begin(), Addresses.end());
                Live.insert(Live.end(), Prefix.PartialHosts.begin(), Prefix.PartialHosts.end());
                const auto Deduplicate = [](auto& Values)
                {
                    using IdType = typename std::remove_reference_t<decltype(Values)>::value_type;
                    std::ranges::sort(Values, {}, &IdType::Index);
                    Values.erase(std::unique(Values.begin(), Values.end()), Values.end());
                };
                Deduplicate(Live);
                Deduplicate(Flags);
                Body.setSuspendPoint(Id, {.IsReachable = true, .LiveSlots = Live, .LiveFlags = Flags, .SavedPlaces = Prefix.Places, .PendingArgs = Prefix.Pending, .Cleanup = Snapshot.Cleanup});
            }

            FlowAnalyzer& Flow;
            hir::MutableHirFuncBody& Body;
            std::vector<Point> Points;
            std::vector<std::uint32_t> DeferEnds;
            std::vector<Node> Graph{1U};
            Index Current = 0U;
            std::unordered_map<Index, std::vector<Index>> Reads;
            std::unordered_map<Index, std::vector<Index>> Exposures;
            std::vector<hir::LocalSlotId> ExposedTemporaries;
            std::unordered_map<std::uint32_t, Index> Breaks;
            std::unordered_map<std::uint32_t, Index> Continues;
    };

    void FlowAnalyzer::finalizeSuspensions()
    {
        INK_RETURN_IF(RecordedSuspensions.empty());
        SuspensionLiveness(*this).run();
    }
} // namespace ink::sema
