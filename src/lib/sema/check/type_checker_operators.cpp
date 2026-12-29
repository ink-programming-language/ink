#include "ink/sema/check/type_checker.h"

#include "ink/core/name/name_pool.h"
#include "ink/core/support/macro_utils.h"
#include "ink/sema/check/binary_op_map.h"
#include "ink/sema/diagnostics/sfinae_trap.h"
#include "ink/sema/resolve/operator_protocol.h"
#include "ink/sema/session/type_display.h"
#include "candidate_batch.h"
#include "type_checker_diagnostics.h"

#include <algorithm>

namespace ink::sema
{
    // Save an address for a place, or keep exactly one owner for a value.
    // Subsequent calls apply their own conversions to the original operand.
    hir::LocalSlotId TypeChecker::saveOperand(CheckedExprResult& Operand, hir::CleanupScopeId Scope, std::vector<const hir::HirStmt*>& Prefix, bool PreservePlace, bool Mutable, bool RetainDirectBorrow)
    {
        auto& Builder = *Active->Builder;
        const auto* Original = Operand.expression();
        INK_RETURN_IF(!Original, {});
        const auto Span = Original->span();
        const bool Reference = PreservePlace && Operand.Category != hir::PlaceCategory::Rvalue;
        const auto Qual = Operand.Category == hir::PlaceCategory::MutablePlace ? hir::Qualifier::Mut : hir::Qualifier::Const;
        const auto Storage = Reference ? Session.typeTable().internReference(Operand.Type, Qual) : Operand.Type;
        const auto* Init = Reference ? bindReference(Operand, Storage, ReferenceUse::Argument, Span) : Original;
        INK_RETURN_IF(!Init, {});
        const auto Slot = Builder.allocateSlot({.Kind = hir::LocalSlotKind::StmtTemporary, .Type = Storage, .Mutability = Mutable ? hir::Qualifier::Mut : hir::Qualifier::Const, .BindingKind = Reference ? hir::SlotBindingKind::Reference : hir::SlotBindingKind::Value, .Span = Span, .DeclarationScope = Scope});
        Prefix.push_back(Builder.buildSlotInit(Slot, Init, {}, Span, RetainDirectBorrow && Reference));
        if (!Reference)
        {
            registerSlotDrop(Slot, Storage, Scope, Span);
            Operand.Category = Mutable ? hir::PlaceCategory::MutablePlace : hir::PlaceCategory::ConstPlace;
        }
        const auto* Read = Builder.buildSlotRef(Slot, Storage, Reference ? hir::PlaceCategory::ConstPlace : Operand.Category, Span);
        Operand.Payload = Reference ? Builder.buildDeref(Read, Operand.Type, Operand.Category, Span) : Read;
        Operand.ConstValue.reset();
        Operand.PendingMaterialization.reset();
        return Slot;
    }

    bool TypeChecker::saveProtocolArgument(CheckedExprResult& Value, ArgumentPlan& Plan, core::SourceRange Span, hir::CleanupScopeId Scope, std::vector<const hir::HirStmt*>& Prefix)
    {
        const bool ByRef = Session.typeTable().get(Plan.ParameterType).Kind == hir::SemTypeKind::Reference;
        Value = applyConversion(std::move(Value), argumentValueType(Plan.ParameterType), Plan.Conversion.Action, Span);
        INK_RETURN_IF(Value.isError() || !Value.expression(), false);
        if (!ByRef)
        {
            const auto* Owned = initializeOwnedValue(Value, Span);
            INK_RETURN_IF(!Owned, false);
            Value.Payload = Owned;
            Value.Category = hir::PlaceCategory::Rvalue;
        }
        const auto Slot = saveOperand(Value, Scope, Prefix, ByRef);
        INK_RETURN_IF(!Slot.valid(), false);
        if (!ByRef)
        {
            Value.Category = hir::PlaceCategory::Rvalue;
            Value.Payload = Active->Builder->buildMoveSlot(Slot, Value.Type, Span);
        }
        Plan.Conversion.Action = IdentityConversion{};
        return true;
    }

    std::optional<DirectCallPlan> TypeChecker::resolveInstanceMethodCall(std::string_view Name, const CheckedExprResult& Receiver, std::span<const frontend::ast::Argument> RawArgs, std::span<const CheckedExprResult> ProbedArgs, ScopeId CallScope, core::SourceRange Span, bool Diagnose, const OverloadResolver::ArgumentProbe& Probe, bool* OutHasAnyCandidates, std::vector<hir::DefId>* OutAllCandidates, bool DiagnoseWhenEmpty)
    {
        CandidateHosts HostInstances;
        const auto MethodName = core::NamePool::instance().intern(Name);
        auto Methods = lookupInstanceMethods(Receiver, MethodName, Span, nullptr, nullptr, &HostInstances);
        auto ExtLayers = lookupExtendMethodLayers(Receiver.Type, Receiver.Category, MethodName, Span, false, nullptr, &HostInstances);
        std::vector<std::vector<hir::DefId>> Layers;
        if (!Methods.empty())
        {
            Layers.push_back(std::move(Methods));
        }
        for (auto& L : ExtLayers)
        {
            if (!L.empty())
            {
                Layers.push_back(std::move(L));
            }
        }
        if (OutAllCandidates != nullptr)
        {
            OutAllCandidates->clear();
            for (const auto& Layer : Layers)
            {
                OutAllCandidates->insert(OutAllCandidates->end(), Layer.begin(), Layer.end());
            }
        }
        const bool HasAny = !Layers.empty();
        if (OutHasAnyCandidates != nullptr)
        {
            *OutHasAnyCandidates = HasAny;
        }
        if (!HasAny)
        {
            if (Diagnose && DiagnoseWhenEmpty)
            {
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaNoMatchingOverload>(Active->Source, Span, Name, "no candidate methods found");
            }
            return std::nullopt;
        }
        const GenericCallContext GenCtx{.CallScope = CallScope, .DefaultHostInstance = Session.typeTable().get(Receiver.Type).InstanceKey, .HostInstances = &HostInstances};
        return Overloads.resolveLayeredCall(Name, Layers, RawArgs, ProbedArgs, Active->IsComptimeOnly, Active->Source, Span, Diagnose, Receiver.expression(), Probe, {}, &GenCtx);
    }

    CheckedExprResult TypeChecker::checkUnaryProtocol(frontend::ast::UnaryOpKind Op, const CheckedExprResult& Operand, ScopeId CurrentScope, core::SourceRange Span)
    {
        const auto Name = unaryProtocol(Op);
        bool HasCandidates = false;
        const bool DiagnoseEmpty = Op != frontend::ast::UnaryOpKind::Deref;
        const auto Method = resolveInstanceMethodCall(Name, Operand, {}, {}, CurrentScope, Span, true, {}, &HasCandidates, nullptr, DiagnoseEmpty);
        INK_RETURN_IF(!HasCandidates && Op == frontend::ast::UnaryOpKind::Deref, errorExpr<core::DiagnosticKind::SemaExprNotCallableIndexableOrDeref>(Span, formatTypeName(Session, Operand.Type), "dereferenced"));
        INK_RETURN_IF(!Method, CheckedExprResult::error(Session.typeTable().builtinError()));
        return buildProtocolCall(*Method, Operand, {}, {}, Span, false);
    }

    std::optional<DirectCallPlan> TypeChecker::resolveBinaryProtocol(std::string_view Name, const CheckedExprResult& Left, const CheckedExprResult& Right, const frontend::ast::Argument& Argument, ScopeId CurrentScope, core::SourceRange Span, bool Diagnose, const OverloadResolver::ArgumentProbe& Probe, bool Contains)
    {
        bool HasCandidates = false;
        auto Plan = resolveInstanceMethodCall(Name, Left, {&Argument, 1}, {&Right, 1}, CurrentScope, Span, Diagnose, Probe, &HasCandidates, nullptr, !Contains);
        if (Contains && !HasCandidates)
        {
            errorExpr<core::DiagnosticKind::SemaInvalidUnaryOrBinaryOp>(Span, "in", "the right operand has no containment protocol");
            return std::nullopt;
        }
        return Plan;
    }

    CheckedExprResult TypeChecker::checkBinaryProtocol(const frontend::ast::BinaryExpr& Expr, CheckedExprResult Left, CheckedExprResult Right, std::optional<ScopeId> ArgumentScope)
    {
        using enum frontend::ast::BinaryOpKind;
        const auto Span = Expr.getSourceRange();
        auto& Table = Session.typeTable();
        const auto Err = CheckedExprResult::error(Table.builtinError());
        const bool Contains = Expr.Op == In || Expr.Op == NotIn;
        if (Contains)
        {
            std::swap(Left, Right);
            INK_RETURN_IF(!Left.expression(), errorExpr<core::DiagnosticKind::SemaInvalidUnaryOrBinaryOp>(Expr.OpSpan, "in", "the right operand has no containment protocol"));
        }
        const auto* Protocol = binaryProtocol(Expr.Op);
        INK_CHECK(Protocol);
        const auto* Arg = Contains ? Expr.Left : Expr.Right;
        const frontend::ast::Argument Raw{.Value = Arg, .Span = Arg->getSourceRange()};
        // Synthesized element comparisons have typed projections, no literal to replay.
        const auto Match = [&](std::size_t, hir::TypeId Parameter)
        {
            return ArgumentScope ? matchLiteral(Raw, Right, *ArgumentScope, Parameter) : std::nullopt;
        };
        auto Method = resolveBinaryProtocol(protocolName(Protocol->Method), Left, Right, Raw, ArgumentScope.value_or(ScopeId{}), Span, true, Match, Contains);
        INK_RETURN_IF(!Method || (ArgumentScope && !replayLiteral(Raw, Right, *ArgumentScope, Method->Arguments.front())), Err);
        hir::CleanupScopeId Scope;
        std::vector<const hir::HirStmt*> Prefix;
        if (Contains)
        {
            // x in c evaluates x before c, whereas an ordinary call starts
            // with its receiver. Preserve borrowed places and move values.
            Scope = Active->Builder->pushCleanupScope(Active->CurrentCleanup);
            INK_RETURN_IF(!saveProtocolArgument(Right, Method->Arguments.front(), Raw.Span, Scope, Prefix), Err);
        }
        auto Result = buildProtocolCall(*Method, Left, {&Raw, 1}, {&Right, 1}, Span, false);
        INK_RETURN_IF(Result.isError(), Err);
        if (Contains)
        {
            const auto* Block = Active->Builder->buildBlock(Scope, Prefix, Span);
            Result.Payload = Active->Builder->buildStmtExpr(Block, Result.expression(), Span);
        }
        if (Expr.Op == NotEqual || Expr.Op == NotIn)
        {
            Result.Payload = Active->Builder->buildUnaryArith(hir::HirUnaryOpKind::LogicalNot, Result.expression(), Table.builtinBool(), Span);
        }
        return Result;
    }

    const hir::HirStmt* TypeChecker::checkCompoundOperator(const frontend::ast::AssignStmt& Stmt, ScopeId Scope, CheckedExprResult Target, hir::CleanupScopeId SavedScope, std::vector<const hir::HirStmt*>* SavedOperands)
    {
        const auto Span = Stmt.getSourceRange();
        const auto Op = compoundAssignToBinaryOp(Stmt.Op);
        INK_CHECK(Op);
        const auto* Protocol = binaryProtocol(*Op);
        INK_CHECK(Protocol && Protocol->InPlace != ProtocolMethod::Count);
        const frontend::ast::Argument Raw{.Value = Stmt.Value, .Span = Stmt.Value->getSourceRange()};
        CheckedExprResult Value;
        INK_RETURN_IF(!probeArgument(Raw, Scope, Value), nullptr);
        const auto Match = [&](std::size_t, hir::TypeId Parameter)
        {
            return matchLiteral(Raw, Value, Scope, Parameter);
        };
        const auto Resolve = [&](std::string_view Name)
        {
            return resolveInstanceMethodCall(Name, Target, {&Raw, 1U}, {&Value, 1U}, Scope, Span, true, Match);
        };
        auto& Builder = *Active->Builder;
        std::optional<DirectCallPlan> InPlace;
        for (;;)
        {
            CandidateBatch Batch{Session.queryEngine(), {}};
            auto& Effects = Batch.Pending.emplace_back();
            {
                CandidateEffectScope Trial(Session.diagEmitter(), Effects);
                SfinaeDiagTrap Trap(Session.diagEmitter());
                InPlace = Resolve(protocolName(Protocol->InPlace));
                INK_RETURN_IF(Trap.encounteredHardError(), nullptr);
                Effects.Failures = Trap.takeDiagnostics();
            }
            INK_RETURN_IF(Session.options().Cancel.isCancelled(), nullptr);
            if (Batch.needsRetry())
            {
                continue;
            }
            if (std::ranges::contains(Effects.Failures, core::DiagnosticKind::SemaAmbiguousOverload, &SuppressedCandidateFailure::Kind))
            {
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaAmbiguousOverload>(Active->Source, Span, protocolName(Protocol->InPlace));
                return nullptr;
            }
            if (Batch.finish(InPlace ? &Effects : nullptr))
            {
                break;
            }
        }
        const bool IsInPlace = InPlace.has_value();
        auto Selected = IsInPlace ? std::move(InPlace) : Resolve(protocolName(Protocol->Method));
        INK_RETURN_IF(!Selected || !replayLiteral(Raw, Value, Scope, Selected->Arguments.front()), nullptr);
        if (SavedOperands)
        {
            // Evaluate the RHS before the getter. Keep a reference for a
            // borrowed operand and transfer a by-value argument just once.
            INK_RETURN_IF(!saveProtocolArgument(Value, Selected->Arguments.front(), Raw.Span, SavedScope, *SavedOperands), nullptr);
        }
        if (IsInPlace)
        {
            const auto Call = buildProtocolCall(*Selected, Target, {&Raw, 1U}, {&Value, 1U}, Span, false);
            INK_RETURN_IF(Call.isError(), nullptr);
            return Builder.buildExprStmt(Call.expression(), statementTemporaries(Call.expression()), Span);
        }
        // The fallback writes through the same saved address that served as
        // receiver, including when locating it involves another method call.
        const auto TempScope = Builder.pushCleanupScope(Active->CurrentCleanup);
        std::vector<const hir::HirStmt*> Prefix;
        const auto* Original = Target.expression();
        INK_RETURN_IF(!saveOperand(Target, TempScope, Prefix, true).valid(), nullptr);
        auto Result = buildProtocolCall(*Selected, Target, {&Raw, 1U}, {&Value, 1U}, Span, false);
        INK_RETURN_IF(Result.isError(), nullptr);
        Result = finalizeUntypedOrConvert(std::move(Result), Target.Type, Span);
        INK_RETURN_IF(Result.isError() || !Result.expression(), nullptr);
        Prefix.push_back(Builder.buildAssign(hir::AssignmentMode::Undetermined, Target.expression(), Result.expression(), Result.Type, hir::AssignmentPlan{}, statementTemporaries(Original, Result.expression()), Span, std::nullopt, Result.Category));
        return Builder.buildBlock(TempScope, Prefix, Span);
    }
} // namespace ink::sema
