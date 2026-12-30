#include "ink/sema/check/type_checker.h"

#include "ink/core/name/name_pool.h"
#include "ink/core/support/macro_utils.h"
#include "ink/sema/diagnostics/sema_diag_emitter.h"
#include "ink/sema/resolve/operator_protocol.h"
#include "ink/sema/session/sem_decl.h"
#include "ink/sema/session/sema_session.h"
#include "ink/sema/session/type_display.h"

#include <optional>
#include <string>
#include <vector>

namespace ink::sema
{
    namespace
    {
        namespace ast = frontend::ast;

        const ast::Expr* ungroup(const ast::Expr* Expr)
        {
            while (const auto* Group = ast::dynCast<ast::ParenExpr>(Expr))
            {
                Expr = Group->Inner;
            }
            return Expr;
        }

        struct WriteLeaf
        {
                CheckedExprResult Target;
                const ast::SubscriptOrGenericExpr* Index = nullptr;
                CheckedExprResult Base;
                std::vector<ast::Argument> Raw;
                std::vector<CheckedExprResult> Values;
                std::optional<DirectCallPlan> Setter;
        };

        struct TupleHost
        {
                hir::LocalSlotId Slot;
                std::vector<hir::PartialMovePath> Exclusions;
        };
    } // namespace

    const hir::HirStmt* TypeChecker::checkTupleAssignment(const ast::AssignStmt& Stmt, const ast::TupleExpr& Target, ScopeId CurrentScope, hir::CleanupScopeId CurrentCleanup)
    {
        const auto Span = Stmt.getSourceRange();
        auto& Builder = *Active->Builder;
        auto& Table = Session.typeTable();
        const auto Invalid = [&](core::SourceRange Range, std::string_view Reason)
        {
            Session.diagEmitter().reportError<core::DiagnosticKind::SemaInvalidPlaceWriteOrMutBorrow>(Active->Source, Range, Reason);
            return false;
        };
        if (Stmt.Op != ast::AssignOpKind::Assign)
        {
            Invalid(Stmt.OpSpan, "tuple assignment only accepts '='");
            return nullptr;
        }

        // Selection may depend on the corresponding RHS type, but the runtime
        // order is always locations, snapshots, writes. Keep their storage
        // scopes nested so captured addresses outlive every snapshot.
        const auto TargetScope = Builder.pushCleanupScope(CurrentCleanup);
        const auto SourceScope = Builder.pushCleanupScope(TargetScope);
        std::vector<const hir::HirStmt*> Locations, Sources, Writes;
        std::vector<WriteLeaf> Leaves;
        const auto Prepare = [&, &Checker = *this](this auto&& Self, const ast::Expr* Syntax) -> bool
        {
            Syntax = ungroup(Syntax);
            const auto Range = Syntax->getSourceRange();
            if (const auto* Tuple = ast::dynCast<ast::TupleExpr>(Syntax))
            {
                for (const auto& Item : Tuple->Elements)
                {
                    INK_RETURN_IF(Item.IsPackExpansion, Invalid(Item.Span, "a tuple target cannot contain a spread"));
                    INK_RETURN_IF(!Self(Item.Value), false);
                }
                return true;
            }
            auto& Leaf = Leaves.emplace_back();
            INK_RETURN_IF(Syntax->getKind() == ast::ExprKind::Discard, true);
            if (const auto* Index = ast::dynCast<ast::SubscriptOrGenericExpr>(Syntax))
            {
                auto Base = Checker.checkExpr(Index->Target, CurrentScope);
                INK_RETURN_IF(Base.isError(), false);
                Base = Checker.landUntypedToDefault(std::move(Base), Index->Target->getSourceRange());
                INK_RETURN_IF(Base.isError() || !Base.expression(), false);
                const auto Kind = Table.get(Base.Type).Kind;
                if (Kind == hir::SemTypeKind::Nominal || Kind == hir::SemTypeKind::NominalInstance)
                {
                    Leaf.Index = Index;
                    Leaf.Base = std::move(Base);
                    Leaf.Raw.emplace_back();
                    Leaf.Values.emplace_back();
                    for (const auto& Arg : Index->Args)
                    {
                        INK_RETURN_IF(Arg.Label || Arg.IsPackExpansion, Invalid(Arg.Span, "expected an unlabeled index argument"));
                        Leaf.Raw.push_back(Arg);
                        INK_RETURN_IF(!Checker.probeArgument(Arg, CurrentScope, Leaf.Values.emplace_back()), false);
                    }
                    return true;
                }
                Leaf.Target = Checker.checkBuiltinIndex(*Index, CurrentScope, std::move(Base));
            }
            else
            {
                Leaf.Target = Checker.checkExpr(Syntax, CurrentScope);
            }
            const auto& Place = Leaf.Target;
            INK_RETURN_IF(Place.isError(), false);
            if (const auto* Field = hir::dynCast<hir::HirFieldAccessExpr>(Place.expression()))
            {
                const auto* Base = hir::dynCast<hir::HirDerefExpr>(Field->Base);
                const auto* Ref = Base ? hir::dynCast<hir::HirSlotRefExpr>(Base->PtrExpr) : nullptr;
                const auto* Owner = Checker.Session.findLoadedDeclHeader(Checker.Active->OwnerDef);
                if (Ref && Ref->Slot == Checker.Active->ReceiverSlot && Owner && Owner->Kind == SemDeclKind::Constructor)
                {
                    const auto& Member = Checker.Session.layoutTable().findNominalInfo(Field->Base->type())->Fields[Field->FieldIndex];
                    Checker.Session.diagEmitter().reportError<core::DiagnosticKind::SemaCtorSliceFieldPartialInit>(Checker.Active->Source, Range, core::NamePool::instance().text(Member.Name));
                    return false;
                }
            }
            INK_RETURN_IF(Place.expression() && hir::isa<hir::HirSlotRefExpr>(Place.expression()), true);
            INK_RETURN_IF(!Place.expression() || Place.Category != hir::PlaceCategory::MutablePlace, Invalid(Range, "tuple assignment requires a writable target"));
            return true;
        };
        INK_RETURN_IF(!Prepare(&Target), nullptr);

        // A destructured literal can use a target type only when the receiver and
        // keys identify one. Check key compatibility without committing a call.
        const auto MultipleWriteTypes = [&](const WriteLeaf& Leaf) -> std::optional<bool>
        {
            const auto Range = Leaf.Index->getSourceRange();
            const auto GetterName = protocolName(ProtocolMethod::GetItem);
            const auto SetterName = protocolName(ProtocolMethod::SetItem);
            const auto Before = Session.diagEmitter().hardErrorCount();
            const auto Interrupted = [&]()
            {
                return Session.diagEmitter().hardErrorCount() != Before || Session.options().Cancel.isCancelled();
            };
            const auto MatchKey = [&](std::size_t I, hir::TypeId Parameter)
            {
                return matchLiteral(Leaf.Raw[I + 1U], Leaf.Values[I + 1U], CurrentScope, Parameter);
            };
            const auto SkipValue = [&](std::size_t I, hir::TypeId Parameter) -> std::optional<ConversionPlan>
            {
                INK_RETURN_IF(I == 0U, ConversionPlan{ConversionRank::Exact, IdentityConversion{}});
                return MatchKey(I - 1U, Parameter);
            };
            hir::TypeId WriteType;
            if (const auto Reader = resolveInstanceMethodCall(GetterName, Leaf.Base, Leaf.Index->Args, std::span(Leaf.Values).subspan(1U), CurrentScope, Range, false, MatchKey))
            {
                const auto& Result = Table.get(Reader->ProbedReturnType);
                if (Result.Kind == hir::SemTypeKind::Reference && !Result.IsConstQual)
                {
                    WriteType = Result.ElementType;
                }
            }
            INK_RETURN_IF(Interrupted(), std::nullopt);
            CandidateHosts WriterHosts;
            const auto SetterSymbol = core::NamePool::instance().intern(SetterName);
            auto Writers = lookupInstanceMethods(Leaf.Base, SetterSymbol, Range, nullptr, nullptr, &WriterHosts);
            for (auto& ExtLayer : lookupExtendMethodLayers(Leaf.Base.Type, Leaf.Base.Category, SetterSymbol, Range, false, nullptr, &WriterHosts))
            {
                Writers.insert(Writers.end(), ExtLayer.begin(), ExtLayer.end());
            }
            INK_RETURN_IF(Interrupted(), std::nullopt);
            INK_RETURN_IF(!WriteType.valid() && Writers.size() == 1U, false);
            const GenericCallContext WriterGenCtx{.CallScope = CurrentScope, .DefaultHostInstance = Table.get(Leaf.Base.Type).InstanceKey, .HostInstances = &WriterHosts};
            for (const auto Writer : Writers)
            {
                const auto Plan = Overloads.resolveDirectCall(SetterName, {&Writer, 1U}, Leaf.Raw, Leaf.Values, Active->IsComptimeOnly, Active->Source, Range, false, Leaf.Base.expression(), SkipValue, {}, &WriterGenCtx);
                INK_RETURN_IF(Interrupted(), std::nullopt);
                if (Plan)
                {
                    const auto Type = argumentValueType(Plan->Arguments.front().ParameterType);
                    INK_RETURN_IF(WriteType.valid() && WriteType != Type, true);
                    WriteType = Type;
                }
            }
            return false;
        };

        const auto LocateIndex = [&](WriteLeaf& Leaf, CheckedExprResult& Value, ArgumentPlan& ValuePlan) -> bool
        {
            const auto Range = Leaf.Index->getSourceRange();
            Leaf.Values.front() = std::move(Value);
            std::optional<DirectCallPlan> Getter;
            ConversionPlan Update;
            INK_RETURN_IF(!selectIndexWrite(Range, CurrentScope, Leaf.Base, Leaf.Raw, Leaf.Values, Getter, Leaf.Setter, Update), false);
            for (std::size_t I = 1; I < Leaf.Values.size(); ++I)
            {
                const auto& Plan = Getter ? Getter->Arguments[I - 1U] : Leaf.Setter->Arguments[I];
                INK_RETURN_IF(!replayLiteral(Leaf.Raw[I], Leaf.Values[I], CurrentScope, Plan), false);
            }
            if (Getter)
            {
                Leaf.Target = buildProtocolCall(*Getter, Leaf.Base, Leaf.Index->Args, std::span(Leaf.Values).subspan(1U), Range, false);
                INK_RETURN_IF(Leaf.Target.isError(), false);
                ValuePlan = {Leaf.Target.Type, std::move(Update)};
            }
            else
            {
                // Bind all keys now. The value is captured later in the RHS scope.
                INK_RETURN_IF(!saveOperand(Leaf.Base, TargetScope, Locations, true).valid(), false);
                for (std::size_t I = 1; I < Leaf.Values.size(); ++I)
                {
                    INK_RETURN_IF(!saveProtocolArgument(Leaf.Values[I], Leaf.Setter->Arguments[I], Leaf.Raw[I].Span, TargetScope, Locations), false);
                }
                ValuePlan = Leaf.Setter->Arguments.front();
                Leaf.Setter->Arguments.front().Conversion.Action = IdentityConversion{};
            }
            Value = std::move(Leaf.Values.front());
            return Value.expression() || replayLiteral(Leaf.Raw.front(), Value, CurrentScope, ValuePlan);
        };

        std::size_t NextLeaf = 0;
        using Path = std::vector<hir::PartialMoveStep>;
        const auto Lower = [&, &Checker = *this](this auto&& Self, const ast::Expr* Left, const ast::Expr* Right, std::optional<CheckedExprResult> Part, TupleHost* Host, Path Steps, bool Reference) -> bool
        {
            Left = ungroup(Left);
            Right = ungroup(Right);
            const auto Range = Right->getSourceRange();
            const auto* Tuple = ast::dynCast<ast::TupleExpr>(Left);
            const auto* Literal = Part ? nullptr : ast::dynCast<ast::TupleExpr>(Right);
            const auto Mismatch = [&](std::string Actual)
            {
                Checker.Session.diagEmitter().reportError<core::DiagnosticKind::SemaTypeMismatch>(Checker.Active->Source, Range, "tuple of length " + std::to_string(Tuple->Elements.size()), Actual);
                return false;
            };
            if (Tuple && Literal)
            {
                INK_RETURN_IF(Tuple->Elements.size() != Literal->Elements.size(), Mismatch("tuple of length " + std::to_string(Literal->Elements.size())));
                for (std::size_t I = 0; I < Literal->Elements.size(); ++I)
                {
                    const auto& Item = Literal->Elements[I];
                    INK_RETURN_IF(Item.IsPackExpansion, Invalid(Item.Span, "a tuple assignment cannot contain a spread"));
                    INK_RETURN_IF(!Self(Tuple->Elements[I].Value, Item.Value, std::nullopt, nullptr, Path{}, false), false);
                }
                return true;
            }
            const bool Discard = Left->getKind() == ast::ExprKind::Discard;
            auto* IndexLeaf = !Tuple && Leaves[NextLeaf].Index ? &Leaves[NextLeaf] : nullptr;
            if (IndexLeaf)
            {
                IndexLeaf->Raw.front() = {.Value = Right, .Span = Range};
            }
            const auto Expected = !Tuple && !Discard && !IndexLeaf ? std::optional(Leaves[NextLeaf].Target.Type) : std::nullopt;
            CheckedExprResult Value;
            if (Part)
            {
                Value = std::move(*Part);
            }
            else if (IndexLeaf && isAggregateLiteral(Right))
            {
                const auto Multiple = MultipleWriteTypes(*IndexLeaf);
                INK_RETURN_IF(!Multiple, false);
                if (*Multiple)
                {
                    Value = Checker.checkExpr(Right, CurrentScope);
                    INK_RETURN_IF(Value.isError(), false);
                }
                else
                {
                    INK_RETURN_IF(!Checker.probeArgument(IndexLeaf->Raw.front(), CurrentScope, Value), false);
                }
            }
            else
            {
                Value = Checker.checkExpr(Right, CurrentScope, Expected);
                INK_RETURN_IF(Value.isError(), false);
            }
            if (Tuple)
            {
                INK_RETURN_IF(!Value.Type.valid(), Mismatch("non-tuple"));
                const auto& Type = Table.get(Value.Type);
                INK_RETURN_IF(Type.Kind != hir::SemTypeKind::Tuple || Type.TupleElements.size() != Tuple->Elements.size(), Mismatch(formatTypeName(Checker.Session, Value.Type)));
                TupleHost Owner;
                if (!Part)
                {
                    if (Value.Category == hir::PlaceCategory::Rvalue)
                    {
                        Owner.Slot = Builder.allocateSlot({.Kind = hir::LocalSlotKind::StmtTemporary, .Type = Value.Type, .Span = Range, .DeclarationScope = SourceScope});
                        Sources.push_back(Builder.buildSlotInit(Owner.Slot, Value.expression(), {}, Range));
                        Value.Payload = Builder.buildSlotRef(Owner.Slot, Value.Type, hir::PlaceCategory::ConstPlace, Range);
                        Value.Category = hir::PlaceCategory::ConstPlace;
                        Host = &Owner;
                    }
                    else
                    {
                        INK_RETURN_IF(!Checker.saveOperand(Value, SourceScope, Sources, true).valid(), false);
                    }
                }
                for (std::uint32_t I = 0; I < Type.TupleElements.size(); ++I)
                {
                    CheckedExprResult Item;
                    Item.Type = Type.TupleElements[I];
                    Item.Category = Value.Category;
                    Item.Payload = Builder.buildTupleElement(Value.expression(), I, Item.Type, Item.Category, hir::PackedAccess::Aligned, Range);
                    const auto& Element = Table.get(Item.Type);
                    const bool IsRef = Element.Kind == hir::SemTypeKind::Reference;
                    Path Subpath = Steps;
                    Subpath.push_back({.FieldOrTupleOrdinal = I});
                    if (IsRef)
                    {
                        Item.Type = Element.ElementType;
                        Item.Category = Element.IsConstQual ? hir::PlaceCategory::ConstPlace : hir::PlaceCategory::MutablePlace;
                        Item.Payload = Builder.buildDeref(Item.expression(), Item.Type, Item.Category, Range);
                    }
                    INK_RETURN_IF(!Self(Tuple->Elements[I].Value, Right, Item, IsRef ? nullptr : Host, std::move(Subpath), IsRef), false);
                }
                if (Owner.Slot.valid() && !hir::hasTypeFlag(Type.Flags, hir::TypeFlags::HasTrivialDrop))
                {
                    const auto Flag = Builder.allocateDropFlagForSlot(Owner.Slot);
                    Builder.registerCleanupAction(SourceScope, {.Kind = hir::CleanupActionKind::DropSlotWithPartialExclusion, .TargetSlot = Owner.Slot, .ConditionFlag = Flag, .PartialMoveExclusions = Owner.Exclusions, .Source = Checker.Active->Source, .Span = Range, .Origin = Builder.currentOrigin()});
                }
                return true;
            }

            auto& Leaf = Leaves[NextLeaf++];
            if (Discard)
            {
                INK_RETURN_IF(Part, true);
                Value = Checker.landUntypedToDefault(std::move(Value), Range);
                INK_RETURN_IF(Value.isError() || !Value.expression(), false);
                if (Value.Category == hir::PlaceCategory::Rvalue && !hir::hasTypeFlag(Table.get(Value.Type).Flags, hir::TypeFlags::HasTrivialDrop))
                {
                    return Checker.saveOperand(Value, SourceScope, Sources, false).valid();
                }
                Sources.push_back(Builder.buildExprStmt(Value.expression(), {}, Range));
                return true;
            }
            if (Host && !hir::hasTypeFlag(Table.get(Value.Type).Flags, hir::TypeFlags::IsNonMovable))
            {
                Value.Category = hir::PlaceCategory::Rvalue;
                Value.Payload = Builder.buildMoveSlot(Host->Slot, Value.Type, Range, Steps);
                Host->Exclusions.push_back({hir::cast<hir::HirMoveSlotExpr>(Value.expression())->PartialMovePath});
            }
            ArgumentPlan ValuePlan;
            INK_RETURN_IF(Leaf.Index && !LocateIndex(Leaf, Value, ValuePlan), false);
            const auto OriginalType = Value.Type;
            const auto OriginalCategory = Value.Category;
            if (Leaf.Index)
            {
                Value = Checker.applyConversion(std::move(Value), Checker.argumentValueType(ValuePlan.ParameterType), ValuePlan.Conversion.Action, Range);
            }
            else
            {
                Value = Checker.finalizeUntypedOrConvert(std::move(Value), Expected, Range);
            }
            INK_RETURN_IF(Value.isError() || !Value.expression(), false);
            if (!Leaf.Setter && !hir::isa<hir::HirSlotRefExpr>(Leaf.Target.expression()))
            {
                INK_RETURN_IF(!Checker.saveOperand(Leaf.Target, TargetScope, Locations, true).valid(), false);
            }

            // Value leaves own independent snapshots. Reference leaves retain
            // only their address so earlier writes are visible through them.
            const bool Borrowed = Reference && Value.Category != hir::PlaceCategory::Rvalue;
            INK_RETURN_IF(!Leaf.Setter && !Checker.checkSliceLifetime(Value.expression(), false), false);
            if (!Borrowed)
            {
                Value.Payload = Checker.initializeOwnedValue(Value, Range);
                INK_RETURN_IF(!Value.expression(), false);
            }
            const auto Slot = Checker.saveOperand(Value, SourceScope, Sources, Borrowed);
            INK_RETURN_IF(!Slot.valid(), false);
            const bool SetterTakesValue = Leaf.Setter && Table.get(Leaf.Setter->Arguments.front().ParameterType).Kind != hir::SemTypeKind::Reference;
            if (!Borrowed && (SetterTakesValue || (!Leaf.Setter && OriginalCategory == hir::PlaceCategory::Rvalue)))
            {
                const bool Fixed = hir::hasTypeFlag(Table.get(Value.Type).Flags, hir::TypeFlags::IsNonMovable);
                if (Fixed)
                {
                    Checker.Session.diagEmitter().reportError<core::DiagnosticKind::SemaMoveNonMovableType>(Checker.Active->Source, Range, formatTypeName(Checker.Session, Value.Type));
                    return false;
                }
                Value.Category = hir::PlaceCategory::Rvalue;
                Value.Payload = Builder.buildMoveSlot(Slot, Value.Type, Range);
            }
            if (Leaf.Setter)
            {
                Leaf.Values.front() = Value;
                const auto Call = Checker.buildProtocolCall(*Leaf.Setter, Leaf.Base, Leaf.Raw, Leaf.Values, Span, true);
                INK_RETURN_IF(Call.isError(), false);
                Writes.push_back(Builder.buildExprStmt(Call.expression(), {}, Span));
            }
            else
            {
                Writes.push_back(Builder.buildAssign(hir::AssignmentMode::Undetermined, Leaf.Target.expression(), Value.expression(), OriginalType.valid() ? OriginalType : Value.Type, {}, {}, Left->getSourceRange(), std::nullopt, OriginalCategory));
            }
            return true;
        };
        INK_RETURN_IF(!Lower(&Target, Stmt.Value, std::nullopt, nullptr, Path{}, false), nullptr);
        Sources.insert(Sources.end(), Writes.begin(), Writes.end());
        Locations.push_back(Builder.buildBlock(SourceScope, Sources, Span));
        const auto* Sequence = Builder.buildStmtExpr(Builder.buildBlock(TargetScope, Locations, Span), nullptr, Span);
        return Builder.buildExprStmt(Sequence, statementTemporaries(Sequence), Span);
    }
} // namespace ink::sema
