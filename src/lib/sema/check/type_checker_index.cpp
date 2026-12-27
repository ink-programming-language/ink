#include "ink/sema/check/type_checker.h"
#include "ink/sema/resolve/operator_protocol.h"

#include "ink/core/support/macro_utils.h"
#include "ink/core/name/name_pool.h"
#include "ink/sema/comptime/comptime_value.h"
#include "ink/sema/check/binary_op_map.h"
#include "ink/sema/diagnostics/lint_registry.h"
#include "ink/sema/diagnostics/sfinae_trap.h"
#include "ink/sema/generics/template_instantiator.h"
#include "ink/sema/session/type_display.h"
#include "ink/sema/types/type_resolver.h"
#include "candidate_batch.h"
#include "type_checker_diagnostics.h"

#include <array>
#include <algorithm>
#include <string>

namespace ink::sema
{
    CheckedExprResult TypeChecker::buildProtocolCall(const DirectCallPlan& Plan, const CheckedExprResult& Base, std::span<const frontend::ast::Argument> Raw, std::span<const CheckedExprResult> Values, core::SourceRange Span, bool Setter)
    {
        const auto Err = CheckedExprResult::error(Session.typeTable().builtinError());
        const auto& Sig = Plan.Detail->Signature;
        const hir::HirExpr* Receiver = nullptr;
        if (Sig.HasReceiver)
        {
            INK_RETURN_IF(!Base.expression(), Err);
            Receiver = bindReference(Base, Sig.CanonicalSig.ReceiverType, ReferenceUse::Argument, Base.expression()->span());
            INK_RETURN_IF(!Receiver, Err);
        }
        auto Map = Plan.ParamToEvalOrderMap;
        std::vector<const hir::HirExpr*> Ordered;
        // Bind value-first for the setter, then rotate just the evaluation list
        // so the user-written index expressions precede the right hand side.
        for (std::size_t I = 0; I < Values.size(); ++I)
        {
            const auto J = Setter ? (I + 1U) % Values.size() : I;
            const auto* Value = materializeArgument(Values[J], Plan.Arguments[J], Raw[J].Span, Sig.CanonicalSig.Abi);
            INK_RETURN_IF(!Value, Err);
            Ordered.push_back(Value);
        }
        for (std::size_t P = 0; P < Map.size(); ++P)
        {
            if (Map[P] == DirectCallPlan::UseDefault)
            {
                INK_RETURN_IF(!ensureDefaultChecked(*Plan.Header, *Plan.Detail, P), Err);
                const LintSnapshotGuard Replay(Session.lintScopes(), Session.context().lintRegistry().allActiveBitsMask());
                const auto* Value = evaluateDefaultArgument(*Plan.Header, Sig.Params[P]);
                INK_RETURN_IF(!Value, Err);
                Map[P] = static_cast<std::uint32_t>(Ordered.size());
                Ordered.push_back(Value);
            }
            else if (Setter)
            {
                Map[P] = Map[P] ? Map[P] - 1U : static_cast<std::uint32_t>(Values.size() - 1U);
            }
        }
        hir::HirCallDesc Desc;
        Desc.Span = Span;
        Desc.Target = hir::HirDirectCallTarget{Plan.Header->Def, Plan.InstanceKey, Receiver};
        Desc.ResultType = Sig.CanonicalSig.ReturnType;
        Desc.IsNoReturn = Plan.Detail->IsNoReturn;
        Desc.OrderedEvalArgs = Ordered;
        Desc.ParamToEvalOrderMap = Map;
        enqueueIfInstantiated(Plan.Header->Def, Plan.InstanceKey, Span);
        return callResult(Desc);
    }

    std::optional<DirectCallPlan> TypeChecker::resolveIndexGetter(const frontend::ast::SubscriptOrGenericExpr& Index, ScopeId Scope, const CheckedExprResult& Base, std::span<CheckedExprResult> Keys, std::span<const hir::DefId> Methods, core::SourceRange Span)
    {
        const auto Probe = [&](std::size_t I, hir::TypeId Parameter)
        {
            return matchLiteral(Index.Args[I], Keys[I], Scope, Parameter);
        };
        const GenericCallContext GenCtx{.CallScope = Scope, .DefaultHostInstance = Session.typeTable().get(Base.Type).InstanceKey};
        auto Plan = Overloads.resolveDirectCall(protocolName(ProtocolMethod::GetItem), Methods, Index.Args, Keys, Active->IsComptimeOnly, Active->Source, Span, true, Base.expression(), Probe, {}, &GenCtx);
        INK_RETURN_IF(!Plan, std::nullopt);
        for (std::size_t I = 0; I < Keys.size(); ++I)
        {
            INK_RETURN_IF(!replayLiteral(Index.Args[I], Keys[I], Scope, Plan->Arguments[I]), std::nullopt);
        }
        return Plan;
    }

    const hir::HirStmt* TypeChecker::checkIndexCompound(const frontend::ast::AssignStmt& Stmt, const frontend::ast::SubscriptOrGenericExpr& Index, ScopeId Scope, CheckedExprResult Base, std::span<frontend::ast::Argument> Raw, std::span<CheckedExprResult> Values)
    {
        auto& Table = Session.typeTable();
        auto& Builder = *Active->Builder;
        const auto Span = Stmt.getSourceRange();
        const auto Keys = Values.subspan(1);
        const auto Methods = lookupInstanceMethods(Base, core::NamePool::instance().intern(protocolName(ProtocolMethod::GetItem)), Span);
        auto Getter = resolveIndexGetter(Index, Scope, Base, Keys, Methods, Span);
        INK_RETURN_IF(!Getter, nullptr);
        const auto ReturnType = Getter->Detail->Signature.CanonicalSig.ReturnType;
        const auto& Return = Table.get(ReturnType);
        const bool Ref = Return.Kind == hir::SemTypeKind::Reference;
        const auto T = Ref ? Return.ElementType : ReturnType;
        const auto Binary = mapBinaryOp(*compoundAssignToBinaryOp(Stmt.Op));
        if (Ref && !Return.IsConstQual)
        {
            const auto Target = buildProtocolCall(*Getter, Base, Index.Args, Keys, Index.getSourceRange(), false);
            INK_RETURN_IF(Target.isError(), nullptr);
            INK_RETURN_IF(Session.layoutTable().findNominalInfo(T), checkCompoundOperator(Stmt, Scope, Target));
            const auto Value = checkAssignmentValue(Stmt, Scope, T);
            INK_RETURN_IF(Value.isError() || !Value.expression(), nullptr);
            return Builder.buildAssign(hir::AssignmentMode::Undetermined, Target.expression(), Value.expression(), Value.Type, hir::AssignmentPlan{}, statementTemporaries(Target.expression(), Value.expression()), Span, Binary, Value.Category);
        }

        // For a value getter, save receiver, key sources and RHS in that order.
        // The two calls share key addresses or owners, never getter conversions.
        const auto TempScope = Builder.pushCleanupScope(Active->CurrentCleanup);
        std::vector<const hir::HirStmt*> Prefix;
        INK_RETURN_IF(!saveOperand(Base, TempScope, Prefix, true).valid(), nullptr);
        std::vector<hir::LocalSlotId> OwnedKeys(Keys.size());
        for (std::size_t I = 0U; I < Keys.size(); ++I)
        {
            const auto KeySpan = Index.Args[I].Span;
            auto& Key = Keys[I];
            auto& Plan = Getter->Arguments[I];
            const auto& Param = Table.get(Plan.ParameterType);
            const bool ByValue = Param.Kind != hir::SemTypeKind::Reference;
            const auto Expected = ByValue ? Plan.ParameterType : Param.ElementType;
            if (!Key.expression() || Key.PendingMaterialization)
            {
                Key = applyConversion(std::move(Key), Expected, Plan.Conversion.Action, KeySpan);
                INK_RETURN_IF(Key.isError() || !Key.expression(), nullptr);
                Plan.Conversion.Action = IdentityConversion{};
            }
            const bool Owned = Key.Category == hir::PlaceCategory::Rvalue;
            const auto Slot = saveOperand(Key, TempScope, Prefix, true);
            INK_RETURN_IF(!Slot.valid(), nullptr);
            if (Owned)
            {
                OwnedKeys[I] = Slot;
            }
            if (ByValue && Key.Type == Expected && !isCopyConstructible(Key.Type, KeySpan))
            {
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaNotCopyConstructible>(Active->Source, KeySpan, formatTypeName(Session, Key.Type));
                return nullptr;
            }
        }
        const bool UserOperator = Session.layoutTable().findNominalInfo(T) != nullptr;
        CheckedExprResult Rhs;
        if (!UserOperator)
        {
            Rhs = checkAssignmentValue(Stmt, Scope, T);
            INK_RETURN_IF(Rhs.isError() || !saveOperand(Rhs, TempScope, Prefix, false).valid(), nullptr);
        }
        auto Value = buildProtocolCall(*Getter, Base, Index.Args, Keys, Index.getSourceRange(), false);
        INK_RETURN_IF(Value.isError(), nullptr);
        if (Ref)
        {
            const auto* Owned = initializeOwnedValue(Value, Span);
            INK_RETURN_IF(!Owned, nullptr);
            Value.Payload = Owned;
            Value.Category = hir::PlaceCategory::Rvalue;
        }
        std::vector<const hir::HirStmt*> Read;
        const auto Object = saveOperand(Value, TempScope, Read, false, true);
        INK_RETURN_IF(!Object.valid(), nullptr);
        const auto* Operation = UserOperator ? checkCompoundOperator(Stmt, Scope, Value, TempScope, &Prefix) : Builder.buildAssign(hir::AssignmentMode::Undetermined, Value.expression(), Rhs.expression(), Rhs.Type, hir::AssignmentPlan{}, {}, Span, Binary, Rhs.Category);
        INK_RETURN_IF(!Operation, nullptr);
        Prefix.insert(Prefix.end(), Read.begin(), Read.end());
        Prefix.push_back(Operation);
        Values.front().Type = T;
        Values.front().Payload = Builder.buildMoveSlot(Object, T, Span);
        for (std::size_t I = 0; I < Keys.size(); ++I)
        {
            if (OwnedKeys[I].valid())
            {
                Keys[I].Category = hir::PlaceCategory::Rvalue;
                Keys[I].Payload = Builder.buildMoveSlot(OwnedKeys[I], Keys[I].Type, Index.Args[I].Span);
            }
        }
        const auto Writers = lookupInstanceMethods(Base, core::NamePool::instance().intern(protocolName(ProtocolMethod::SetItem)), Span);
        const auto Setter = Overloads.resolveDirectCall(protocolName(ProtocolMethod::SetItem), Writers, Raw, Values, Active->IsComptimeOnly, Active->Source, Span, true, Base.expression());
        INK_RETURN_IF(!Setter, nullptr);
        // A borrowed key stays in its first slot until the setter returns.
        for (std::size_t I = 0; I < Keys.size(); ++I)
        {
            if (OwnedKeys[I].valid() && Table.get(Setter->Arguments[I + 1U].ParameterType).Kind == hir::SemTypeKind::Reference)
            {
                Keys[I].Category = hir::PlaceCategory::ConstPlace;
                Keys[I].Payload = Builder.buildSlotRef(OwnedKeys[I], Keys[I].Type, Keys[I].Category, Index.Args[I].Span);
            }
        }
        const auto Writer = buildProtocolCall(*Setter, Base, Raw, Values, Span, true);
        INK_RETURN_IF(Writer.isError(), nullptr);
        const auto* Block = Builder.buildBlock(TempScope, Prefix, Span);
        const auto* Update = Builder.buildStmtExpr(Block, Writer.expression(), Span);
        return Builder.buildExprStmt(Update, statementTemporaries(Update), Span);
    }

    const hir::HirStmt* TypeChecker::checkIndexWrite(const frontend::ast::AssignStmt& Stmt, const frontend::ast::SubscriptOrGenericExpr& Index, ScopeId Scope, CheckedExprResult Base)
    {
        const auto Span = Stmt.getSourceRange();
        const auto ValueSpan = Stmt.Value->getSourceRange();
        const auto BinaryOp = compoundAssignToBinaryOp(Stmt.Op);
        std::vector<frontend::ast::Argument> Raw{{.Value = Stmt.Value, .Span = ValueSpan}};
        std::vector<CheckedExprResult> Values(1);
        for (const auto& Arg : Index.Args)
        {
            if (Arg.Label)
            {
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaNoMatchingOverload>(Active->Source, Arg.Span, "[]", "index arguments cannot be named");
                return nullptr;
            }
            Raw.push_back(Arg);
            INK_RETURN_IF(!probeArgument(Arg, Scope, Values.emplace_back()), nullptr);
        }
        const auto Keys = std::span(Values).subspan(1);
        INK_RETURN_IF(BinaryOp, checkIndexCompound(Stmt, Index, Scope, std::move(Base), Raw, Values));
        INK_RETURN_IF(!probeArgument(Raw.front(), Scope, Values.front()), nullptr);
        std::optional<DirectCallPlan> Getter;
        std::optional<DirectCallPlan> Setter;
        ConversionPlan Update;
        INK_RETURN_IF(!selectIndexWrite(Span, Scope, Base, Raw, Values, Getter, Setter, Update), nullptr);
        for (std::size_t I = 0; I < Keys.size(); ++I)
        {
            const auto& Plan = Setter ? Setter->Arguments[I + 1U] : Getter->Arguments[I];
            INK_RETURN_IF(!replayLiteral(Index.Args[I], Keys[I], Scope, Plan), nullptr);
        }
        if (Setter)
        {
            INK_RETURN_IF(!replayLiteral(Raw.front(), Values.front(), Scope, Setter->Arguments.front()), nullptr);
            const auto Call = buildProtocolCall(*Setter, Base, Raw, Values, Span, true);
            INK_RETURN_IF(Call.isError(), nullptr);
            return Active->Builder->buildExprStmt(Call.expression(), statementTemporaries(Call.expression()), Span);
        }
        const auto Target = buildProtocolCall(*Getter, Base, Index.Args, Keys, Index.getSourceRange(), false);
        INK_RETURN_IF(Target.isError(), nullptr);
        INK_RETURN_IF(!replayLiteral(Raw.front(), Values.front(), Scope, {Target.Type, Update}), nullptr);
        const auto Value = applyConversion(std::move(Values.front()), Target.Type, Update.Action, ValueSpan);
        INK_RETURN_IF(Value.isError() || !Value.expression() || !checkSliceLifetime(Value.expression(), false), nullptr);
        return Active->Builder->buildAssign(hir::AssignmentMode::Undetermined, Target.expression(), Value.expression(), Value.Type, hir::AssignmentPlan{}, statementTemporaries(Target.expression(), Value.expression()), Span, std::nullopt, Value.Category);
    }

    bool TypeChecker::selectIndexWrite(core::SourceRange Span, ScopeId Scope, const CheckedExprResult& Base, std::span<const frontend::ast::Argument> Raw, std::span<const CheckedExprResult> Values, std::optional<DirectCallPlan>& Getter, std::optional<DirectCallPlan>& Setter, ConversionPlan& Update)
    {
        const auto ValueSpan = Raw.front().Span;
        auto& Diags = Session.diagEmitter();
        for (;;)
        {
            Getter.reset();
            Setter.reset();
            Update = {};
            CandidateBatch Batch{Session.queryEngine(), {}};
            auto& GetterEffects = Batch.Pending.emplace_back();
            auto& SetterEffects = Batch.Pending.emplace_back();
            bool Ambiguous = false;
            std::vector<core::DiagnosticRelatedInformation> Notes;
            const auto Probe = [&](CandidateDiagnostics& Effects, std::string_view Name, bool IsSetter)
            {
                CandidateEffectScope Trial(Diags, Effects);
                SfinaeDiagTrap Trap(Diags);
                std::unordered_map<hir::DefId, const hir::MonomorphKey*, hir::DefIdHash> HostInstances;
                const auto Methods = lookupInstanceMethods(Base, core::NamePool::instance().intern(Name), Span, nullptr, nullptr, &HostInstances);
                INK_RETURN_IF(Trap.encounteredHardError(), false);
                auto& Plan = IsSetter ? Setter : Getter;
                if (!Methods.empty())
                {
                    const auto Offset = IsSetter ? 0U : 1U;
                    const auto Match = [&](std::size_t I, hir::TypeId Parameter)
                    {
                        return matchLiteral(Raw[I + Offset], Values[I + Offset], Scope, Parameter);
                    };
                    const GenericCallContext GenCtx{.CallScope = Scope, .DefaultHostInstance = Session.typeTable().get(Base.Type).InstanceKey, .HostInstances = &HostInstances};
                    Plan = Overloads.resolveDirectCall(Name, Methods, Raw.subspan(Offset), Values.subspan(Offset), Active->IsComptimeOnly, Active->Source, Span, true, Base.expression(), Match, {}, &GenCtx);
                    INK_RETURN_IF(Trap.encounteredHardError(), false);
                }
                if (Plan && !IsSetter)
                {
                    const auto& Return = Session.typeTable().get(Plan->Detail->Signature.CanonicalSig.ReturnType);
                    if (Return.Kind == hir::SemTypeKind::Reference && !Return.IsConstQual)
                    {
                        const auto Literal = matchLiteral(Raw.front(), Values.front(), Scope, Return.ElementType);
                        INK_RETURN_IF(Trap.encounteredHardError(), false);
                        Update = Literal ? *Literal : Conv.checkImplicitConversion(Values.front(), Return.ElementType, Active->Source, ValueSpan, true);
                        const auto Op = Values.front().Category == hir::PlaceCategory::Rvalue ? ProtocolOpKind::MoveAssignable : ProtocolOpKind::CopyAssignable;
                        if (Update.Rank == ConversionRank::Inviable || !queryProtocol(Op, Return.ElementType, Active->OwnerModule, {}, Active->Source, Span).value_or(false))
                        {
                            Plan.reset();
                        }
                    }
                    else
                    {
                        Plan.reset();
                    }
                }
                INK_RETURN_IF(Trap.encounteredHardError(), false);
                if (Trap.trappedSfinaeFailure())
                {
                    Plan.reset();
                    Effects.Failures = Trap.takeDiagnostics();
                    Ambiguous |= std::ranges::any_of(Effects.Failures, [](const SuppressedCandidateFailure& Failure)
                                                     {
                                                         return Failure.Kind == core::DiagnosticKind::SemaAmbiguousOverload;
                                                     });
                }
                for (const auto Def : Methods)
                {
                    const auto* Header = Session.findLoadedDeclHeader(Def);
                    if (Header && (!Plan || Plan->Header->Def == Def))
                    {
                        const auto Reason = Effects.Failures.empty() ? IsSetter ? "setter" : "assignment through reference" : Effects.Failures.front().Summary;
                        Notes.push_back({core::DiagnosticRelatedKind::ConflictCandidate, Header->Origin.Source, Header->Origin.Span, {{core::DiagnosticArgumentName::FunctionName, std::string(Name)}, {core::DiagnosticArgumentName::Description, Reason}}});
                    }
                }
                return !Session.options().Cancel.isCancelled();
            };
            INK_RETURN_IF(!Probe(GetterEffects, protocolName(ProtocolMethod::GetItem), false), false);
            INK_RETURN_IF(!Probe(SetterEffects, protocolName(ProtocolMethod::SetItem), true), false);
            if (Batch.needsRetry())
            {
                continue;
            }
            if (Ambiguous || (Getter && Setter))
            {
                Diags.emitError<core::DiagnosticKind::SemaAmbiguousOverload>(Active->Source, Span, Notes, "[]=");
                return false;
            }
            if (!Getter && !Setter)
            {
                Diags.emitError<core::DiagnosticKind::SemaNoMatchingOverload>(Active->Source, Span, Notes, "[]=", "neither a writable reference nor a setter is available");
                return false;
            }
            if (Batch.finish(Getter ? &GetterEffects : &SetterEffects))
            {
                return true;
            }
        }
    }

    CheckedExprResult TypeChecker::checkIndexedExpr(const frontend::ast::SubscriptOrGenericExpr& Expr, ScopeId CurrentScope, std::optional<CheckedExprResult> BoundBase, ExprUse Use)
    {
        auto& Table = Session.typeTable();
        const auto Err = CheckedExprResult::error(Table.builtinError());
        const auto Span = Expr.getSourceRange();
        auto Base = BoundBase ? std::move(*BoundBase) : checkExpr(Expr.Target, CurrentScope, std::nullopt, ExprUse::Callee);
        INK_RETURN_IF(Base.isError(), Err);
        // 1. Explicit generic type instantiation in expression position (e.g. Box[i32], Probe[T], SamePair[i32], slice[u8])!
        if (Base.GenericTypeDef.has_value() && Instantiator != nullptr)
        {
            if (const auto WK = Session.wellKnownItems().identify(*Base.GenericTypeDef); WK == WellKnownItemKind::SliceType || WK == WellKnownItemKind::MutSliceType)
            {
                if (Expr.Args.size() == 1U && !Expr.Args[0].Label && !Expr.Args[0].IsPackExpansion && Expr.Args[0].Value != nullptr)
                {
                    const hir::TypeId ElemTy = Types.resolveTypeExpr(Expr.Args[0].Value, CurrentScope, {}, TypePositionKind::ArrayOrSliceElement, Active->InstanceKey, true);
                    INK_RETURN_IF(!ElemTy.valid() || ElemTy == Err.Type, Err);
                    const hir::TypeId SliceTy = Table.internSlice(ElemTy, *WK == WellKnownItemKind::MutSliceType ? hir::Qualifier::Mut : hir::Qualifier::Const);
                    return buildConstantRvalue(Session.constValPool().intern(ComptimeValue::makeMetaType(Table.builtinMetaType(), SliceTy)), Span);
                }
            }
            const SemDeclHeader* Hdr = Session.findLoadedDeclHeader(*Base.GenericTypeDef);
            const auto LoadedSkel = Session.unwrapModuleLoad(Session.getTemplateSkeleton(*Base.GenericTypeDef));
            INK_RETURN_IF(!Hdr || !LoadedSkel || !*LoadedSkel, Err);
            auto Deduced = Instantiator->deducer().deduceExplicitOnly(**LoadedSkel, Expr.Args, CurrentScope, Session.diagEmitter().inSfinaeTrap(), Active->Source, Span);
            INK_RETURN_IF(!Deduced.succeeded(), Err);
            const auto* Key = Instantiator->internMonomorphKey(nullptr, *Base.GenericTypeDef, Deduced.CanonicalArgs);
            const auto Inst = Hdr->Kind == SemDeclKind::TypeAlias ? Instantiator->instantiateTypeAlias(*Base.GenericTypeDef, *Key, Active->OwnerModule, Active->Source, Span, Session.diagEmitter().inSfinaeTrap()) : Instantiator->instantiateNominalType(*Base.GenericTypeDef, *Key, Active->OwnerModule, Active->Source, Span, Session.diagEmitter().inSfinaeTrap());
            INK_RETURN_IF(!Inst.has_value(), Err);
            return buildConstantRvalue(Session.constValPool().intern(ComptimeValue::makeMetaType(Table.builtinMetaType(), *Inst)), Span);
        }
        // 2. Explicit generic function/method specialization (e.g. foo[i32], inspect[i32], f[])!
        if (!Base.overloads().empty())
        {
            Base.HasExplicitGenericArgs = true;
            Base.ExplicitGenericArgs = Expr.Args;
            if (Use == ExprUse::Callee)
            {
                return Base;
            }
            return instantiateExplicitFuncValue(Base.overloads(), Expr.Args, CurrentScope, Base.HostInstanceKey, &Base.CandidateHostInstances, Span);
        }
        Base = landUntypedToDefault(std::move(Base), Expr.Target->getSourceRange());
        INK_RETURN_IF(Base.isError() || !Base.expression(), Err);
        const auto Kind = Table.get(Base.Type).Kind;
        INK_RETURN_IF(Kind != hir::SemTypeKind::Nominal && Kind != hir::SemTypeKind::NominalInstance, checkBuiltinIndex(Expr, CurrentScope, std::move(Base)));
        const auto Methods = lookupInstanceMethods(Base, core::NamePool::instance().intern(protocolName(ProtocolMethod::GetItem)), Span);
        INK_RETURN_IF(Methods.empty(), errorExpr<core::DiagnosticKind::SemaExprNotCallableIndexableOrDeref>(Span, formatTypeName(Session, Base.Type), "indexed"));
        std::vector<CheckedExprResult> Keys;
        for (const auto& Arg : Expr.Args)
        {
            INK_RETURN_IF(Arg.Label, errorExpr<core::DiagnosticKind::SemaNoMatchingOverload>(Arg.Span, protocolName(ProtocolMethod::GetItem), "index arguments cannot be named"));
            INK_RETURN_IF(!probeArgument(Arg, CurrentScope, Keys.emplace_back()), Err);
        }
        const auto Plan = resolveIndexGetter(Expr, CurrentScope, Base, Keys, Methods, Span);
        INK_RETURN_IF(!Plan, Err);
        return buildProtocolCall(*Plan, Base, Expr.Args, Keys, Span, false);
    }

    CheckedExprResult TypeChecker::checkBuiltinIndex(const frontend::ast::SubscriptOrGenericExpr& Expr, ScopeId CurrentScope, CheckedExprResult Base)
    {
        auto& Table = Session.typeTable();
        const auto Err = CheckedExprResult::error(Table.builtinError());
        const auto Span = Expr.getSourceRange();
        const auto& Type = Table.get(Base.Type);
        const bool Tuple = Type.Kind == hir::SemTypeKind::Tuple;
        const bool Slice = Type.Kind == hir::SemTypeKind::Slice;
        if (Expr.IsOptional || Expr.Args.size() != 1U || Expr.Args.front().Label || Expr.Args.front().IsPackExpansion || (!Tuple && !Slice && Type.Kind != hir::SemTypeKind::Array))
        {
            return errorExpr<core::DiagnosticKind::SemaExprNotCallableIndexableOrDeref>(Span, formatTypeName(Session, Base.Type), "indexed with these arguments");
        }
        const auto& Argument = Expr.Args.front();
        const auto SizeType = Table.builtinSizeInt(hir::Signedness::Unsigned);

        // Builtin range slicing: ONLY syntactic RangeExpr directly inside `arr[...]` or `sl[...]` (op-indexing-slicing).
        // A variable holding `Range[usize]` (e.g. `const r = 1..3; arr[r]`) is NOT a syntactic RangeExpr and falls through to usize index error!
        if (!Tuple && Argument.Value != nullptr && Argument.Value->getKind() == frontend::ast::ExprKind::Range)
        {
            const auto* Range = frontend::ast::cast<frontend::ast::RangeExpr>(Argument.Value);
            const hir::HirExpr* StartHir = nullptr;
            const hir::HirExpr* EndHir = nullptr;
            std::optional<std::uint64_t> ConstStart;
            std::optional<std::uint64_t> ConstEnd;
            if (Range->Start != nullptr)
            {
                auto StartRes = checkExpr(Range->Start, CurrentScope, SizeType);
                StartRes = finalizeUntypedOrConvert(std::move(StartRes), SizeType, Range->Start->getSourceRange());
                INK_RETURN_IF(StartRes.isError() || !StartRes.expression(), Err);
                StartHir = StartRes.expression();
                if (StartRes.ConstValue)
                {
                    ConstStart = Session.constValPool().get(*StartRes.ConstValue).intValue().tryGetUInt64();
                }
            }
            if (Range->End != nullptr)
            {
                auto EndRes = checkExpr(Range->End, CurrentScope, SizeType);
                EndRes = finalizeUntypedOrConvert(std::move(EndRes), SizeType, Range->End->getSourceRange());
                INK_RETURN_IF(EndRes.isError() || !EndRes.expression(), Err);
                EndHir = EndRes.expression();
                if (EndRes.ConstValue)
                {
                    ConstEnd = Session.constValPool().get(*EndRes.ConstValue).intValue().tryGetUInt64();
                }
            }
            std::optional<std::uint64_t> Bound;
            if (!Slice)
            {
                Bound = Type.ArrayCount;
            }
            else if (Base.ConstValue && Session.constValPool().get(*Base.ConstValue).Kind == ComptimeValueKind::StaticGlobalSlice)
            {
                Bound = Session.constValPool().get(*Base.ConstValue).globalSliceValue().Length;
            }
            if (Bound.has_value())
            {
                const std::uint64_t EffStart = ConstStart.value_or(0U);
                std::optional<std::uint64_t> EffEnd;
                if (Range->End == nullptr)
                {
                    EffEnd = *Bound;
                }
                else if (ConstEnd.has_value())
                {
                    if (Range->Inclusive)
                    {
                        if (*ConstEnd == UINT64_MAX)
                        {
                            EffEnd = UINT64_MAX;
                        }
                        else
                        {
                            EffEnd = *ConstEnd + 1U;
                        }
                    }
                    else
                    {
                        EffEnd = *ConstEnd;
                    }
                }
                const bool BadStart = ConstStart.has_value() && *ConstStart > *Bound;
                const bool BadEnd = EffEnd.has_value() && (*EffEnd > *Bound || (ConstStart.has_value() && EffStart > *EffEnd));
                if (BadStart || BadEnd)
                {
                    const bool Evaluated = !(Active->Progress && Active->Progress->TypeOnly);
                    if (Evaluated && Active->IsComptimeOnly)
                    {
                        return errorExpr<core::DiagnosticKind::SemaComptimeInvalidSliceRange>(Argument.Span, *Bound);
                    }
                    if (!Active->IsComptimeOnly && !Slice)
                    {
                        Session.diagEmitter().reportWarning<core::DiagnosticKind::SemaWarnConstantOobIndex>(Active->Source, Argument.Span, "range", *Bound);
                    }
                }
            }
            const bool ResultMutable = Slice ? !Type.IsConstQual : Base.Category == hir::PlaceCategory::MutablePlace;
            const hir::TypeId ResultSliceTy = Table.internSlice(Type.ElementType, ResultMutable ? hir::Qualifier::Mut : hir::Qualifier::Const);
            if (Table.requiresTargetLayout(ResultSliceTy))
            {
                INK_RETURN_IF(!Layouts.computeLayout(ResultSliceTy, Active->Source, Span), Err);
            }
            CheckedExprResult Out;
            Out.Type = ResultSliceTy;
            Out.Category = hir::PlaceCategory::Rvalue;
            Out.Payload = Active->Builder->buildSliceRange(Base.expression(), StartHir, EndHir, Range->Inclusive, ResultSliceTy, Span);
            return Out;
        }

        auto Index = checkExpr(Argument.Value, CurrentScope, SizeType);
        Index = finalizeUntypedOrConvert(std::move(Index), SizeType, Argument.Span);
        INK_RETURN_IF(Index.isError() || !Index.expression(), Err);
        std::optional<std::uint64_t> Position;
        if (Index.ConstValue)
        {
            Position = Session.constValPool().get(*Index.ConstValue).intValue().tryGetUInt64();
        }
        const auto Access = [&](hir::TypeId Element)
        {
            // A slice dereferences its pointer. Only inline projections
            // inherit the base's alignment guarantee.
            const auto* Storage = Session.findComputedLayout(Element);
            return !Slice && Base.expression()->isUnalignedPacked() && (!Storage || Storage->ByteAlign > 1U) ? hir::PackedAccess::UnalignedPacked : hir::PackedAccess::Aligned;
        };
        CheckedExprResult Result;
        Result.Trap = Base.Trap ? Base.Trap : Index.Trap;
        Result.Category = Base.Category;
        if (Tuple)
        {
            INK_RETURN_IF(!Position && !requireConstant(Index, Argument.Span, "tuple index"), Err);
            INK_RETURN_IF(!Position || *Position >= Type.TupleElements.size(), errorExpr<core::DiagnosticKind::SemaComptimeIndexOutOfBounds>(Argument.Span, std::to_string(Position.value_or(UINT64_MAX)), Type.TupleElements.size()));
            Result.Type = Type.TupleElements[*Position];
            Result.Payload = Active->Builder->buildTupleElement(Base.expression(), static_cast<std::uint32_t>(*Position), Result.Type, Result.Category, Access(Result.Type), Span);
            const auto& Component = Table.get(Result.Type);
            if (Component.Kind == hir::SemTypeKind::Reference)
            {
                Result.Type = Component.ElementType;
                Result.Category = Component.IsConstQual ? hir::PlaceCategory::ConstPlace : hir::PlaceCategory::MutablePlace;
                Result.Payload = Active->Builder->buildDeref(Result.expression(), Result.Type, Result.Category, Span);
            }
        }
        else
        {
            Result.Type = Type.ElementType;
            std::optional<std::uint64_t> Bound;
            if (Slice)
            {
                Result.Category = Type.IsConstQual ? hir::PlaceCategory::ConstPlace : hir::PlaceCategory::MutablePlace;
                if (Base.ConstValue && Session.constValPool().get(*Base.ConstValue).Kind == ComptimeValueKind::StaticGlobalSlice)
                {
                    Bound = Session.constValPool().get(*Base.ConstValue).globalSliceValue().Length;
                }
            }
            else
            {
                Bound = Type.ArrayCount;
            }
            if (Position && Bound && *Position >= *Bound)
            {
                const bool Evaluated = !(Active->Progress && Active->Progress->TypeOnly);
                INK_RETURN_IF(Evaluated && Active->IsComptimeOnly, errorExpr<core::DiagnosticKind::SemaComptimeIndexOutOfBounds>(Argument.Span, std::to_string(*Position), *Bound));
                if (!Active->IsComptimeOnly && !Slice)
                {
                    Session.diagEmitter().reportWarning<core::DiagnosticKind::SemaWarnConstantOobIndex>(Active->Source, Argument.Span, std::to_string(*Position), *Bound);
                }
            }
            Result.Payload = Active->Builder->buildArrayOrSliceIndex(Base.expression(), Index.expression(), Result.Type, Result.Category, hir::BoundsCheckMode::Checked, Access(Result.Type), Span);
        }
        if (Position && Base.ConstValue && !Slice && (Tuple || *Position < Type.ArrayCount))
        {
            const auto& Value = Session.constValPool().get(*Base.ConstValue);
            if (const auto* Child = Value.projectedElement(*Position))
            {
                Result.ConstValue = Session.constValPool().intern(*Child);
            }
        }
        return Result;
    }

    bool TypeChecker::checkSliceLifetime(const hir::HirExpr* Expr, bool Returning)
    {
        INK_RETURN_IF(!Expr || Session.typeTable().get(Expr->type()).Kind != hir::SemTypeKind::Slice, true);
        // Only follow the direct conversions and inline projections of each arm.
        // A saved slice or a borrowed result of a call has its own lifetime contract.
        if (const auto* Branch = hir::dynCast<hir::HirConditionalExpr>(Expr))
        {
            return checkSliceLifetime(Branch->ThenExpr, Returning) && checkSliceLifetime(Branch->ElseExpr, Returning);
        }
        if (const auto* SliceRange = hir::dynCast<hir::HirSliceRangeExpr>(Expr))
        {
            const auto* BaseExpr = SliceRange->Base;
            INK_RETURN_IF(!BaseExpr || Session.typeTable().get(BaseExpr->type()).Kind != hir::SemTypeKind::Array, true);
            INK_RETURN_IF(Session.typeTable().get(BaseExpr->type()).ArrayCount == 0U, true);
            const bool Temporary = BaseExpr->category() == hir::PlaceCategory::Rvalue || Active->ExpressionTemporaries.contains(BaseExpr);
            const auto Origin = Temporary ? std::optional{BaseExpr->span()} : Returning ? localBorrowOrigin(BaseExpr)
                                                                                        : std::nullopt;
            INK_RETURN_IF(!Origin, true);
            const std::array<core::DiagnosticRelatedInformation, 1> Notes = {core::DiagnosticRelatedInformation{core::DiagnosticRelatedKind::BorrowedHere, Active->Source, *Origin, {}}};
            Session.diagEmitter().emitError<core::DiagnosticKind::SemaDanglingDirectBorrow>(Active->Source, Expr->span(), Notes, Returning ? "returned slice" : "stored slice", Temporary ? "end of statement" : "function exit");
            return false;
        }
        const auto* Conversion = hir::dynCast<hir::HirCastExpr>(Expr);
        INK_RETURN_IF(!Conversion, true);
        INK_RETURN_IF(Conversion->CastKind == hir::HirCastKind::ImplicitAddConst, checkSliceLifetime(Conversion->Operand, Returning));
        INK_RETURN_IF(Conversion->CastKind != hir::HirCastKind::ArrayToSliceView, true);
        const auto* Array = Conversion->Operand;
        INK_RETURN_IF(Session.typeTable().get(Array->type()).ArrayCount == 0U, true);
        const bool Temporary = Array->category() == hir::PlaceCategory::Rvalue || Active->ExpressionTemporaries.contains(Array);
        const auto Origin = Temporary ? std::optional{Array->span()} : Returning ? localBorrowOrigin(Array)
                                                                                 : std::nullopt;
        INK_RETURN_IF(!Origin, true);
        const std::array<core::DiagnosticRelatedInformation, 1> Notes = {core::DiagnosticRelatedInformation{core::DiagnosticRelatedKind::BorrowedHere, Active->Source, *Origin, {}}};
        Session.diagEmitter().emitError<core::DiagnosticKind::SemaDanglingDirectBorrow>(Active->Source, Expr->span(), Notes, Returning ? "returned slice" : "stored slice", Temporary ? "end of statement" : "function exit");
        return false;
    }
} // namespace ink::sema
