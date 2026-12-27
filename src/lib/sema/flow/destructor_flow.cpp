#include "ink/sema/flow/flow_analyzer.h"

#include "ink/core/support/macro_utils.h"
#include "ink/hir/hir_visitor.h"
#include "ink/sema/session/constant_reader.h"
#include "ink/sema/session/sema_session.h"

#include <algorithm>
#include <map>

namespace ink::sema
{
    namespace
    {
        // A source is an argument in the owning function, never a slot number
        // from a callee. Keep a pointer to a field distinct from its value.
        struct Projection
        {
                const hir::HirExpr* Source = nullptr;
                std::optional<bool> Bool;
                std::vector<Projection> Fields;
                std::uint32_t Indirections = 0;

                bool containsBorrow() const
                {
                    return Source || std::ranges::any_of(Fields, &Projection::containsBorrow);
                }

                Projection address() const
                {
                    Projection Result = *this;
                    ++Result.Indirections;
                    return Result;
                }

                Projection field(std::size_t I) const
                {
                    return !Indirections && I < Fields.size() ? Fields[I] : Projection{};
                }

                void intersect(const Projection& Other)
                {
                    if (Indirections != Other.Indirections || Fields.size() != Other.Fields.size())
                    {
                        *this = {};
                        return;
                    }
                    if (Source != Other.Source)
                    {
                        Source = nullptr;
                    }
                    if (Bool != Other.Bool)
                    {
                        Bool.reset();
                    }
                    for (std::size_t I = 0; I < Fields.size(); ++I)
                    {
                        Fields[I].intersect(Other.Fields[I]);
                    }
                }
        };

        using Accesses = std::map<const hir::HirExpr*, const hir::HirDerefExpr*>;

        // Only accesses common to all incoming paths are proven at cleanup.
        // Returns and jumps bypass the ordinary fallthrough join.
        struct Edge
        {
                bool Reached = false;
                std::vector<Projection> Slots;
                Projection Result;
                Accesses Reads;

                void merge(const Edge& Other)
                {
                    INK_RETURN_IF(!Other.Reached);
                    if (!Reached)
                    {
                        *this = Other;
                        return;
                    }
                    std::erase_if(Reads, [&](const auto& Read)
                                  {
                                      return !Other.Reads.contains(Read.first);
                                  });
                    for (std::size_t I = 0; I < Slots.size(); ++I)
                    {
                        Slots[I].intersect(Other.Slots[I]);
                    }
                    Result.intersect(Other.Result);
                }
        };

        class CleanupAnalysis
        {
            public:
                CleanupAnalysis(SemaSession& Session, const FlowAnalyzer::BodyLookup& Lookup)
                    : Session(Session),
                      Lookup(Lookup)
                {
                }

                template <typename Construction>
                Accesses inspect(const Construction& Init)
                {
                    Accesses Reads;
                    const auto Object = aggregate(Init, [&](const hir::HirExpr* Arg)
                                                  {
                                                      return construct(*Arg);
                                                  });
                    drop(Init.Plan.ConstructedType, Object, Init, Reads);
                    return Reads;
                }

            private:
                struct Frame
                {
                        const hir::HirFuncBody& Body;
                        Edge Returns;
                        std::unordered_map<std::uint32_t, Edge> Breaks;
                        std::unordered_map<std::uint32_t, Edge> Continues;
                        std::vector<const hir::HirDeferRegStmt*> Deferred;
                };

                Projection construct(const hir::HirExpr& Expr)
                {
                    const auto& Type = Session.typeTable().get(Expr.type());
                    if (Type.Kind == hir::SemTypeKind::Pointer || Type.Kind == hir::SemTypeKind::Reference)
                    {
                        return {.Source = &Expr};
                    }
                    if (const auto* Literal = hir::dynCast<hir::HirConstValExpr>(&Expr))
                    {
                        return {.Bool = readConstantBool(Session, Literal->Value)};
                    }
                    const auto* Init = hir::dynCast<hir::HirConstructExpr>(&Expr);
                    return Init ? aggregate(*Init, [&](const hir::HirExpr* Arg)
                                            {
                                                return construct(*Arg);
                                            })
                                : Projection{};
                }

                template <typename Construction, typename Evaluate>
                Projection aggregate(const Construction& Init, Evaluate Eval)
                {
                    INK_RETURN_IF(Init.Plan.InitKind == hir::ConstructInitKind::ActiveUnionField, {});
                    if (Init.Plan.InitKind == hir::ConstructInitKind::DirectValueInit && Init.OrderedEvalArgs.size() == 1U)
                    {
                        return Eval(Init.OrderedEvalArgs.front());
                    }
                    std::vector<Projection> Evaluated;
                    for (const auto* Arg : Init.OrderedEvalArgs)
                    {
                        Evaluated.push_back(Eval(Arg));
                    }
                    Projection Object;
                    if (Init.ParamToEvalOrderMap.empty())
                    {
                        Object.Fields = std::move(Evaluated);
                    }
                    for (const auto Index : Init.ParamToEvalOrderMap)
                    {
                        INK_RETURN_IF(Index >= Evaluated.size(), {});
                        Object.Fields.push_back(Evaluated[Index]);
                    }
                    const auto* Info = Session.layoutTable().findNominalInfo(Init.Plan.ConstructedType);
                    INK_RETURN_IF(!Info, Object);
                    if (Init.Plan.SelectedCtorOrCopy.valid() && Object.containsBorrow())
                    {
                        Projection Self;
                        Self.Fields.resize(Info->Fields.size());
                        const auto Exit = invoke(Init.Plan.SelectedCtorOrCopy, Init, Self.address(), Object.Fields, true);
                        Object = Exit.Result;
                    }
                    INK_RETURN_IF(Info->Fields.size() != Object.Fields.size(), {});
                    for (std::size_t I = 0; I < Info->Fields.size(); ++I)
                    {
                        const auto& Field = Info->Fields[I];
                        if (!Field.IsRef && !Field.IsConst)
                        {
                            Object.Fields[I].Source = nullptr;
                            Object.Fields[I].Bool.reset();
                        }
                    }
                    return Object;
                }

                void drop(hir::TypeId Type, const Projection& Object, const hir::HirExpr& Site, Accesses& Reads)
                {
                    INK_RETURN_IF(Object.Fields.empty() || Object.Indirections || !Object.containsBorrow());
                    const auto& T = Session.typeTable().get(Type);
                    INK_RETURN_IF(hir::hasTypeFlag(T.Flags, hir::TypeFlags::HasTrivialDrop));
                    if (T.Kind == hir::SemTypeKind::Array)
                    {
                        INK_RETURN_IF(!T.ArrayCount);
                        // A repeat has only one source, regardless of its count.
                        for (const auto& Child : Object.Fields)
                        {
                            drop(T.ElementType, Child, Site, Reads);
                        }
                        return;
                    }
                    const auto* Info = Session.layoutTable().findNominalInfo(Type);
                    INK_RETURN_IF(!Info && T.Kind != hir::SemTypeKind::Tuple);
                    INK_RETURN_IF(Object.Fields.size() != (Info ? Info->Fields.size() : T.TupleElements.size()));
                    if (Info && Info->LayerDeinit.valid())
                    {
                        const auto Exit = invoke(Info->LayerDeinit, Site, Object.address(), {});
                        Reads.insert(Exit.Reads.begin(), Exit.Reads.end());
                    }
                    for (std::size_t I = Object.Fields.size(); I--;)
                    {
                        const auto Part = Info ? Info->Fields[I].FieldType : T.TupleElements[I];
                        drop(Part, Object.Fields[I], Site, Reads);
                    }
                }

                Edge invoke(hir::ResolvedMethodRef Method, const hir::HirExpr& Site, const Projection& Receiver, std::span<const Projection> Arguments, bool Constructor = false)
                {
                    const auto* Body = Lookup ? Lookup(Method, Site.source(), Site.span()) : Session.readFunctionBody(Method, Site.source(), Site.span());
                    INK_RETURN_IF(!Body || !Body->RootBlock || Body->CoroutinePlan || !Active.insert(Body).second, {});
                    Frame Context{*Body};
                    Edge Path{.Reached = true};
                    Path.Slots.resize(Body->LocalSlots.size());
                    std::size_t Param = 0;
                    for (const auto& Slot : Body->LocalSlots)
                    {
                        if (Slot.Kind == hir::LocalSlotKind::ReceiverSelf)
                        {
                            Path.Slots[Slot.Id.Index] = Receiver;
                        }
                        else if (Slot.Kind == hir::LocalSlotKind::Param && Param < Arguments.size())
                        {
                            Path.Slots[Slot.Id.Index] = Arguments[Param++];
                        }
                    }
                    statement(Context, Path, Body->RootBlock);
                    Context.Returns.merge(Path);
                    if (Constructor && Context.Returns.Reached)
                    {
                        for (const auto& Slot : Body->LocalSlots)
                        {
                            if (Slot.Kind == hir::LocalSlotKind::ReceiverSelf)
                            {
                                Context.Returns.Result = Context.Returns.Slots[Slot.Id.Index];
                                Context.Returns.Result.Indirections = 0;
                            }
                        }
                    }
                    Active.erase(Body);
                    return std::move(Context.Returns);
                }

                Projection expression(Frame& Context, Edge& Path, const hir::HirExpr* Expr)
                {
                    INK_RETURN_IF(!Expr || !Path.Reached, {});
                    const auto Eval = [&](const hir::HirExpr* Child)
                    {
                        return expression(Context, Path, Child);
                    };
                    const auto BindPlace = [&](const hir::HirExpr* Place)
                    {
                        // Rebinding a reference forwards the original address.
                        // The pointee itself need not contain a tracked value.
                        if (const auto* Deref = hir::dynCast<hir::HirDerefExpr>(Place))
                        {
                            auto Value = Eval(Deref->PtrExpr);
                            if (!Value.Indirections && Value.Source)
                            {
                                Path.Reads.try_emplace(Value.Source, Deref);
                            }
                            return Value;
                        }
                        return Eval(Place).address();
                    };
                    if (const auto* Slot = hir::dynCast<hir::HirSlotRefExpr>(Expr))
                    {
                        return Path.Slots[Slot->Slot.Index];
                    }
                    if (const auto* Field = hir::dynCast<hir::HirFieldAccessExpr>(Expr))
                    {
                        return Eval(Field->Base).field(Field->FieldIndex);
                    }
                    if (const auto* Item = hir::dynCast<hir::HirTupleElementExpr>(Expr))
                    {
                        return Eval(Item->Base).field(Item->ElementIndex);
                    }
                    if (const auto* Index = hir::dynCast<hir::HirArrayOrSliceIndexExpr>(Expr))
                    {
                        auto Base = Eval(Index->Base);
                        Eval(Index->IndexExpr);
                        const auto* Literal = hir::dynCast<hir::HirConstValExpr>(Index->IndexExpr);
                        const auto& Type = Session.typeTable().get(Index->Base->type());
                        INK_RETURN_IF(!Literal || Type.Kind != hir::SemTypeKind::Array || Base.Fields.size() != Type.ArrayCount, {});
                        const auto I = readConstantIndex(Session, Literal->Value);
                        return I ? Base.field(*I) : Projection{};
                    }
                    if (const auto* Deref = hir::dynCast<hir::HirDerefExpr>(Expr))
                    {
                        auto Value = Eval(Deref->PtrExpr);
                        if (Value.Indirections)
                        {
                            --Value.Indirections;
                            return Value;
                        }
                        if (Value.Source)
                        {
                            Path.Reads.try_emplace(Value.Source, Deref);
                        }
                        return {};
                    }
                    if (const auto* Bind = hir::dynCast<hir::HirBindRefExpr>(Expr))
                    {
                        if (const auto* Ref = hir::dynCast<hir::HirSlotRefExpr>(Bind->TargetPlace); Ref && !Bind->IsConstRef)
                        {
                            Path.Slots[Ref->Slot.Index] = {};
                        }
                        return BindPlace(Bind->TargetPlace);
                    }
                    if (const auto* Take = hir::dynCast<hir::HirAddressOfExpr>(Expr))
                    {
                        if (const auto* Ref = hir::dynCast<hir::HirSlotRefExpr>(Take->PlaceExpr); Ref && Context.Body.LocalSlots[Ref->Slot.Index].IsMutable)
                        {
                            Path.Slots[Ref->Slot.Index] = {};
                        }
                        return BindPlace(Take->PlaceExpr);
                    }
                    if (const auto* Cast = hir::dynCast<hir::HirCastExpr>(Expr))
                    {
                        const auto Value = Eval(Cast->Operand);
                        const auto Kind = Session.typeTable().get(Expr->type()).Kind;
                        return Kind == hir::SemTypeKind::Pointer || Kind == hir::SemTypeKind::Reference ? Value : Projection{};
                    }
                    if (const auto* Literal = hir::dynCast<hir::HirConstValExpr>(Expr))
                    {
                        return {.Bool = readConstantBool(Session, Literal->Value)};
                    }
                    if (const auto* Unary = hir::dynCast<hir::HirUnaryArithExpr>(Expr))
                    {
                        const auto Operand = Eval(Unary->Operand);
                        INK_RETURN_IF(Unary->Op == hir::HirUnaryOpKind::LogicalNot && Operand.Bool, {.Bool = !*Operand.Bool});
                        return {};
                    }
                    if (const auto* Logical = hir::dynCast<hir::HirShortCircuitLogicalExpr>(Expr))
                    {
                        const auto Lhs = Eval(Logical->Lhs);
                        INK_RETURN_IF(!Lhs.Bool, {});
                        return *Lhs.Bool == (Logical->Op == hir::HirLogicalOpKind::And) ? Eval(Logical->Rhs) : Lhs;
                    }
                    if (const auto* Select = hir::dynCast<hir::HirConditionalExpr>(Expr))
                    {
                        const auto Cond = Eval(Select->Cond);
                        INK_RETURN_IF(Cond.Bool, Eval(*Cond.Bool ? Select->ThenExpr : Select->ElseExpr));
                        auto Other = Path;
                        auto Result = Eval(Select->ThenExpr);
                        Result.intersect(expression(Context, Other, Select->ElseExpr));
                        Path.merge(Other);
                        return Result;
                    }
                    if (const auto* Block = hir::dynCast<hir::HirStmtExpr>(Expr))
                    {
                        statement(Context, Path, Block->Block);
                        return Eval(Block->ResultExpr);
                    }
                    if (const auto* Init = hir::dynCast<hir::HirConstructExpr>(Expr); Init && Init->Plan.TargetKind == hir::ConstructTargetKind::DelegatedSelf)
                    {
                        auto Result = aggregate(*Init, Eval);
                        for (const auto& Slot : Context.Body.LocalSlots)
                        {
                            if (Slot.Kind == hir::LocalSlotKind::ReceiverSelf)
                            {
                                Path.Slots[Slot.Id.Index] = Result.address();
                            }
                        }
                        return Result;
                    }
                    if (const auto* Call = hir::dynCast<hir::HirCallExpr>(Expr))
                    {
                        const auto Receiver = Eval(Call->calleeOrReceiver());
                        std::vector<Projection> Evaluated;
                        for (const auto* Arg : Call->OrderedEvalArgs)
                        {
                            Evaluated.push_back(Eval(Arg));
                        }
                        // Even for an indirect call the receiver and arguments
                        // are evaluated. Its dynamic target is not proof of an
                        // additional invalidated access (escape-ub-contract).
                        const auto* Direct = Call->directTarget();
                        Path.Reached &= !Call->IsNoReturn;
                        INK_RETURN_IF(!Direct || !Path.Reached || (!Receiver.containsBorrow() && std::ranges::none_of(Evaluated, &Projection::containsBorrow)), {});
                        std::vector<Projection> Args;
                        for (const auto Index : Call->ParamToEvalOrderMap)
                        {
                            Args.push_back(Evaluated[Index]);
                        }
                        const auto Exit = invoke({Direct->Callee, Direct->Instance}, *Expr, Receiver, Args);
                        Path.Reads.insert(Exit.Reads.begin(), Exit.Reads.end());
                        return Exit.Result;
                    }
                    hir::forEachChild(*Expr, [&](const hir::HirExpr& Child)
                                      {
                                          Eval(&Child);
                                      },
                                      [&](const hir::HirStmt& Child)
                                      {
                                          statement(Context, Path, &Child);
                                      });
                    Path.Reached &= !hir::isa<hir::HirTrapExpr>(Expr);
                    return {};
                }

                void cleanup(Frame& Context, Edge& Path, hir::CleanupScopeId Scope, hir::CleanupScopeId To)
                {
                    for (auto I = Context.Deferred.size(); I && Scope.valid() && Scope != To && Path.Reached; Scope = Context.Body.CleanupScopes[Scope.Index].Parent)
                    {
                        const auto& Actions = Context.Body.CleanupScopes[Scope.Index].Actions;
                        while (I && Context.Deferred[I - 1U]->Scope == Scope)
                        {
                            const auto* Reg = Context.Deferred[--I];
                            statement(Context, Path, Actions[Reg->ActionIndex].DeferBody);
                        }
                    }
                }

                void statement(Frame& Context, Edge& Path, const hir::HirStmt* Stmt)
                {
                    INK_RETURN_IF(!Stmt || !Path.Reached);
                    const auto Eval = [&](const hir::HirExpr* Expr)
                    {
                        return expression(Context, Path, Expr);
                    };
                    const auto Visit = [&](const hir::HirStmt* Child)
                    {
                        statement(Context, Path, Child);
                    };
                    if (const auto* Block = hir::dynCast<hir::HirBlockStmt>(Stmt))
                    {
                        const auto Prefix = Context.Deferred.size();
                        for (const auto* Child : Block->Statements)
                        {
                            Visit(Child);
                        }
                        if (Block->Scope.valid() && Prefix < Context.Deferred.size())
                        {
                            cleanup(Context, Path, Block->Scope, Context.Body.CleanupScopes[Block->Scope.Index].Parent);
                        }
                        Context.Deferred.resize(Prefix);
                        if (Block->BreakTargetId)
                        {
                            Path.merge(Context.Breaks[Block->BreakTargetId]);
                        }
                    }
                    else if (const auto* Init = hir::dynCast<hir::HirSlotInitStmt>(Stmt))
                    {
                        const auto Value = Eval(Init->InitValue);
                        if (Init->Slot.valid() && !Context.Body.LocalSlots[Init->Slot.Index].IsMutable)
                        {
                            Path.Slots[Init->Slot.Index] = Value;
                        }
                    }
                    else if (const auto* Assign = hir::dynCast<hir::HirAssignStmt>(Stmt))
                    {
                        Eval(Assign->Target);
                        const auto Value = Eval(Assign->Value);
                        if (const auto* Slot = hir::dynCast<hir::HirSlotRefExpr>(Assign->Target))
                        {
                            Path.Slots[Slot->Slot.Index] = Context.Body.LocalSlots[Slot->Slot.Index].IsMutable ? Projection{} : Value;
                        }
                        else if (const auto* Field = hir::dynCast<hir::HirFieldAccessExpr>(Assign->Target))
                        {
                            const auto* Base = hir::dynCast<hir::HirDerefExpr>(Field->Base);
                            const auto* Self = Base ? hir::dynCast<hir::HirSlotRefExpr>(Base->PtrExpr) : nullptr;
                            if (Self && Context.Body.LocalSlots[Self->Slot.Index].Kind == hir::LocalSlotKind::ReceiverSelf && Assign->Mode == hir::AssignmentMode::FirstOrRebuildInit)
                            {
                                auto& Members = Path.Slots[Self->Slot.Index].Fields;
                                if (Field->FieldIndex < Members.size())
                                {
                                    Members[Field->FieldIndex] = Value;
                                }
                            }
                        }
                    }
                    else if (const auto* If = hir::dynCast<hir::HirIfStmt>(Stmt))
                    {
                        const auto Cond = Eval(If->Cond);
                        INK_RETURN_IF(Cond.Bool, Visit(*Cond.Bool ? If->ThenBlock : If->ElseBlock));
                        Edge Other = Path;
                        Visit(If->ThenBlock);
                        statement(Context, Other, If->ElseBlock);
                        Path.merge(Other);
                    }
                    else if (const auto* Switch = hir::dynCast<hir::HirSwitchStmt>(Stmt))
                    {
                        for (const auto* Header : Switch->InitStmts)
                        {
                            Visit(Header);
                        }
                        const auto Scrutinee = Eval(Switch->Scrutinee);
                        Edge Joined;
                        bool Matched = false;
                        for (const auto& Arm : Switch->Arms)
                        {
                            if (Scrutinee.Bool && std::ranges::none_of(Arm.Patterns, [&](const hir::HirSwitchPattern& Pattern)
                                                                       {
                                                                           return readConstantBool(Session, Pattern.LowOrSingle) == Scrutinee.Bool;
                                                                       }))
                            {
                                continue;
                            }
                            Matched = true;
                            auto Branch = Path;
                            statement(Context, Branch, Arm.Body);
                            Joined.merge(Branch);
                        }
                        if (!Switch->CasesCoverFullDomain && !(Scrutinee.Bool && Matched))
                        {
                            Visit(Switch->DefaultBlock);
                            Joined.merge(Path);
                        }
                        Joined.merge(Context.Breaks[Switch->SwitchTargetId]);
                        Path = std::move(Joined);
                    }
                    else if (const auto* Loop = hir::dynCast<hir::HirWhileStmt>(Stmt))
                    {
                        loop(Context, Path, Loop->LoopTargetId, Loop->Cond, Loop->BodyBlock, nullptr, false);
                    }
                    else if (const auto* Do = hir::dynCast<hir::HirDoWhileStmt>(Stmt))
                    {
                        loop(Context, Path, Do->LoopTargetId, Do->Cond, Do->BodyBlock, nullptr, true);
                    }
                    else if (const auto* For = hir::dynCast<hir::HirForClassicStmt>(Stmt))
                    {
                        for (const auto* Header : For->InitStmts)
                        {
                            Visit(Header);
                        }
                        loop(Context, Path, For->LoopTargetId, For->Cond, For->BodyBlock, For->StepBlock, false);
                    }
                    else if (const auto* Jump = hir::dynCast<hir::HirJumpStmt>(Stmt))
                    {
                        cleanup(Context, Path, Jump->FromScope, Jump->TargetScope);
                        auto& Targets = Stmt->kind() == hir::HirStmtKind::Break ? Context.Breaks : Context.Continues;
                        Targets[Jump->TargetLoopOrSwitchId].merge(Path);
                        Path.Reached = false;
                    }
                    else if (const auto* Ret = hir::dynCast<hir::HirReturnStmt>(Stmt))
                    {
                        Path.Result = Eval(Ret->Value);
                        cleanup(Context, Path, Ret->FromScope, {});
                        Context.Returns.merge(Path);
                        Path.Reached = false;
                    }
                    else if (const auto* Reg = hir::dynCast<hir::HirDeferRegStmt>(Stmt))
                    {
                        Context.Deferred.push_back(Reg);
                    }
                    else if (const auto* Expr = hir::dynCast<hir::HirExprStmt>(Stmt))
                    {
                        Eval(Expr->Expr);
                    }
                    else if (Stmt->kind() == hir::HirStmtKind::Unreachable)
                    {
                        Path.Reached = false;
                    }
                }

                void loop(Frame& Context, Edge& Path, std::uint32_t Target, const hir::HirExpr* Cond, const hir::HirBlockStmt* Body, const hir::HirBlockStmt* Step, bool PostTest)
                {
                    Edge Exit;
                    const auto Condition = [&]()
                    {
                        const auto Test = Cond ? expression(Context, Path, Cond).Bool : std::optional(true);
                        if (!Test.value_or(false))
                        {
                            Exit.merge(Path);
                        }
                        Path.Reached &= Test.value_or(true);
                    };
                    if (!PostTest)
                    {
                        Condition();
                    }
                    // A later trip cannot prove an additional mandatory read:
                    // the zero-trip or first exit already constrains the join.
                    statement(Context, Path, Body);
                    Path.merge(Context.Continues[Target]);
                    statement(Context, Path, Step);
                    if (PostTest)
                    {
                        Condition();
                    }
                    Exit.merge(Context.Breaks[Target]);
                    Path = std::move(Exit);
                }

                SemaSession& Session;
                const FlowAnalyzer::BodyLookup& Lookup;
                std::unordered_set<const hir::HirFuncBody*> Active;
        };
    } // namespace

    bool FlowAnalyzer::analyzeBindingValue(hir::LocalSlotId Slot, const hir::HirExpr* Value, FlowState& State, bool EmitDiags)
    {
        const auto* Choice = hir::dynCast<hir::HirConditionalExpr>(Value);
        if (!Choice || !DestructorSlots.contains(Slot.Index))
        {
            analyzeExpr(Value, State, EmitDiags);
            return false;
        }
        // Each arm creates or transfers its own owner. Bind before joining:
        // a move on the opposite arm must not invalidate this arm's borrow.
        analyzeExpr(Choice->Cond, State, EmitDiags);
        INK_RETURN_IF(State.IsDiverged, true);
        std::set<BorrowAlternative> Receiving;
        const auto Visit = [&](const hir::HirExpr* Arm, FlowState& Path)
        {
            const bool Bound = analyzeBindingValue(Slot, Arm, Path, EmitDiags);
            INK_RETURN_IF(Path.IsDiverged);
            if (!Bound)
            {
                recordBorrow(Slot, Arm, Path);
            }
            // The destination is not yet marked initialized. Its new cleanup
            // is independent of the old owner's liveness at the join.
            if (auto It = Path.Borrows.find(Slot.Index); It != Path.Borrows.end())
            {
                Receiving.merge(It->second);
                Path.Borrows.erase(It);
            }
        };
        auto Other = State;
        Visit(Choice->ThenExpr, State);
        Visit(Choice->ElseExpr, Other);
        State = FlowState::join(State, Other);
        if (!Receiving.empty())
        {
            State.Borrows.insert_or_assign(Slot.Index, std::move(Receiving));
        }
        return true;
    }

    void FlowAnalyzer::collectDestructorReads(hir::LocalSlotId Slot, const hir::HirExpr* Value)
    {
        // A placement may use a pointer whose definition is available only
        // in the forward pass. Its cleanup depends on the constructed type.
        const auto* Placement = hir::dynCast<hir::HirPlacementNewExpr>(Value);
        const auto& Type = Session.typeTable().get(Placement ? Placement->Plan.ConstructedType : Body->slot(Slot).Type);
        INK_RETURN_IF(hir::hasTypeFlag(Type.Flags, hir::TypeFlags::HasTrivialDrop));
        CleanupAnalysis Analysis(Session, LookupBody);
        Accesses Reads;
        if (const auto* Init = hir::dynCast<hir::HirConstructExpr>(Value))
        {
            Reads = Analysis.inspect(*Init);
        }
        else if (Placement)
        {
            Reads = Analysis.inspect(*Placement);
        }
        else
        {
            if (hir::isa<hir::HirMoveSlotExpr>(Value))
            {
                DestructorSlots.insert(Slot.Index);
            }
            return;
        }
        INK_RETURN_IF(Reads.empty());
        if (Slot.valid())
        {
            DestructorSlots.insert(Slot.Index);
        }
        DestructorReads.try_emplace(Value, Reads.begin(), Reads.end());
    }
} // namespace ink::sema
