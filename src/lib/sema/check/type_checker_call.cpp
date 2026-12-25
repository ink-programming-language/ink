#include "ink/sema/check/type_checker.h"

#include "ink/core/diagnostic/diagnostic.h"
#include "ink/core/name/name_pool.h"
#include "ink/core/numeric/integer_bits.h"
#include "ink/hir/hir_builder.h"
#include "ink/sema/check/conversion_checker.h"
#include "ink/sema/check/overload_resolver.h"
#include "ink/sema/comptime/comptime_value.h"
#include "ink/sema/diagnostics/lint_registry.h"
#include "ink/sema/diagnostics/sema_diag_emitter.h"
#include "ink/sema/resolve/name_resolver.h"
#include "ink/sema/session/module_interface.h"
#include "ink/sema/session/sem_decl.h"
#include "ink/sema/session/sema_session.h"
#include "ink/sema/session/type_display.h"
#include "ink/sema/types/type_resolver.h"

#include <algorithm>
#include <iterator>
#include <string>
#include <utility>

namespace ink::sema
{
    CheckedExprResult TypeChecker::checkSpecialFormCall(const SpecialFormDescriptor& Form, std::span<const frontend::ast::GenericArg> TypeArgs, std::span<const frontend::ast::Argument> CallArgs, ScopeId CurrentScope, core::SourceRange Span)
    {
        const auto Err = CheckedExprResult::error(Session.typeTable().builtinError());

        const auto Name = Form.Name;
        if (TypeArgs.size() != Form.TypeArity || CallArgs.size() != Form.Arity || (!Form.AllowLabels && ((!TypeArgs.empty() && TypeArgs.front().Label) || CallArgs.front().Label)))
        {
            static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaInvalidCastForm>(Active->Source, Span, {}, std::string(Name), "<arguments>"));
            return Err;
        }
        if (Form.Kind == WellKnownItemKind::AddrOfSpecialForm)
        {
            CheckedExprResult Place = checkExpr(CallArgs[0].Value, CurrentScope, std::nullopt);
            if (Place.isError())
            {
                return Err;
            }
            if (Place.Category == hir::PlaceCategory::Rvalue || Place.expression() == nullptr)
            {
                static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaInvalidPlaceWriteOrMutBorrow>(Active->Source, Span, {}, "addrOf requires a place"));
                return Err;
            }
            const hir::TypeId PtrTy = Session.typeTable().internPointer(Place.Type, Place.Category == hir::PlaceCategory::ConstPlace ? hir::Qualifier::Const : hir::Qualifier::Mut);
            CheckedExprResult Out;
            Out.Type = PtrTy;
            Out.Payload = Active->Builder->buildAddressOf(Place.expression(), PtrTy, Span);
            return Out;
        }

        if (Form.Kind == WellKnownItemKind::PtrAddrSpecialForm)
        {
            CheckedExprResult Ptr = checkExpr(CallArgs[0].Value, CurrentScope, std::nullopt);
            if (Ptr.isError())
            {
                return Err;
            }
            if (Ptr.untyped() != nullptr)
            {
                Ptr = landUntypedToDefault(std::move(Ptr), CallArgs[0].Span);
                if (Ptr.isError())
                {
                    return Err;
                }
            }
            if (Ptr.expression() == nullptr || Session.typeTable().get(Ptr.Type).Kind != hir::SemTypeKind::Pointer)
            {
                static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaIllegalCastConversion>(Active->Source, Span, {}, sema::formatTypeName(Session, Ptr.Type), "usize", "ptrAddr"));
                return Err;
            }
            CheckedExprResult Out;
            Out.Type = Session.typeTable().builtinSizeInt(hir::Signedness::Unsigned);
            Out.Payload = Active->Builder->buildCast(hir::HirCastKind::PtrToAddr, Ptr.expression(), Out.Type, Span);
            return Out;
        }

        if (Form.Kind == WellKnownItemKind::MoveSpecialForm)
        {
            CheckedExprResult Operand = checkExpr(CallArgs[0].Value, CurrentScope, std::nullopt);
            if (Operand.isError())
            {
                return Err;
            }
            if (Operand.Category != hir::PlaceCategory::Rvalue && Operand.expression() != nullptr && Operand.expression()->kind() == hir::HirExprKind::SlotRef)
            {
                const auto* Ref = hir::cast<hir::HirSlotRefExpr>(Operand.expression());
                CheckedExprResult Out;
                Out.Type = Operand.Type;
                Out.Payload = Active->Builder->buildMoveSlot(Ref->Slot, Operand.Type, Span);
                return Out;
            }
            static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaMoveNonMovablePlace>(Active->Source, Span, {}, "non-slot expression"));
            return Err;
        }

        const hir::TypeId TargetType = Types.resolveTypeExpr(TypeArgs[0].Value, CurrentScope, {}, TypePositionKind::CastTarget, nullptr, Active->IsComptimeOnly);
        if (TargetType == Session.typeTable().builtinError())
        {
            return Err;
        }

        CheckedExprResult Operand = checkExpr(CallArgs[0].Value, CurrentScope, std::nullopt);
        if (Operand.isError())
        {
            return Err;
        }

        // Cross-class untyped scalar conversion: cast[f64](1) or cast[i32](3.7) lands untyped operand to default first.
        const hir::SemType& TargetInfo = Session.typeTable().get(TargetType);
        if (Form.Kind == WellKnownItemKind::CastSpecialForm)
        {
            if (Operand.isUntypedInt() && hir::isFloatType(TargetInfo))
            {
                Operand = landUntypedToDefault(std::move(Operand), CallArgs[0].Span);
            }
            else if (Operand.isUntypedFloat() && hir::isIntegerType(TargetInfo))
            {
                Operand = landUntypedToDefault(std::move(Operand), CallArgs[0].Span);
            }
            if (Operand.isError())
            {
                return Err;
            }
        }

        ConversionChecker Conv(Session);
        if (Form.Kind == WellKnownItemKind::CheckCastSpecialForm)
        {
            const auto Action = Conv.checkCheckedCast(TargetType, Operand, Active->Source, Span);
            if (!Action.has_value())
            {
                return Err;
            }
            if (*Action == CheckedCastAction::Identity)
            {
                Operand.Category = hir::PlaceCategory::Rvalue;
                return Operand;
            }
            CheckedExprResult Checked;
            Checked.Type = TargetType;
            Checked.Payload = Active->Builder->buildCheckCast(Operand.expression(), TargetType, Span);
            return Checked;
        }
        const auto Action = Conv.checkExplicitCast(Form, TargetType, Operand, Active->Source, Span);
        if (!Action)
        {
            return Err;
        }
        Operand.Category = hir::PlaceCategory::Rvalue;
        return applyConversion(std::move(Operand), TargetType, *Action, Span);
    }

    CheckedExprResult TypeChecker::callResult(const hir::HirCallDesc& Desc, bool IsDivergent)
    {
        CheckedExprResult Out;
        Out.Type = Desc.ResultType;
        Out.IsDivergent = IsDivergent;
        Out.Payload = Active->Builder->buildCall(Desc);
        const auto& Result = Session.typeTable().get(Desc.ResultType);
        if (Result.Kind == hir::SemTypeKind::Reference)
        {
            Out.Type = Result.ElementType;
            Out.Category = Result.IsConstQual ? hir::PlaceCategory::ConstPlace : hir::PlaceCategory::MutablePlace;
            Out.Payload = Active->Builder->buildDeref(Out.expression(), Out.Type, Out.Category, Desc.Span);
        }
        return Out;
    }

    const hir::HirExpr* TypeChecker::materializeArgument(CheckedExprResult Value, const ArgumentPlan& Plan, core::SourceRange Span)
    {
        if (Value.isError() || Plan.Conversion.Rank == ConversionRank::Inviable)
        {
            return nullptr;
        }
        if (Value.IsDivergent)
        {
            return Value.expression();
        }
        if (Plan.Conversion.Rank == ConversionRank::CVariadic)
        {
            if (Value.conditional())
            {
                const auto Type = Value.Type;
                Value = finalizeUntypedOrConvert(std::move(Value), Type, Span);
                if (Value.isError())
                {
                    return nullptr;
                }
            }
            const hir::HirExpr* Promoted = nullptr;
            return OverloadResolver(Session, Ffi).validateAndPromoteVariadicArg(Value, Promoted, *Active->Builder, Active->Source, Span) ? Promoted : nullptr;
        }

        const auto& Type = Session.typeTable().get(Plan.ParameterType);
        const bool IsRef = Type.Kind == hir::SemTypeKind::Reference;
        Value = applyConversion(std::move(Value), IsRef ? Type.ElementType : Plan.ParameterType, Plan.Conversion.Action, Span);
        return IsRef ? bindReference(std::move(Value), Plan.ParameterType, ReferenceUse::Argument, Span) : Value.expression();
    }

    const hir::HirExpr* TypeChecker::evaluateDefaultArgument(const SemDeclHeader& Header, const SemParamDetail& Param)
    {
        auto& Evaluating = Active->EvaluatingDefaults;
        const auto Span = Param.DefaultAst->getSourceRange();
        if (std::find(Evaluating.begin(), Evaluating.end(), Param.DefaultAst) != Evaluating.end())
        {
            const auto Name = core::NamePool::instance().text(Header.Name);
            static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaDependencyCycle>(Header.Origin.Source, Span, {}, "default argument of " + std::string(Name)));
            return nullptr;
        }

        Evaluating.push_back(Param.DefaultAst);
        const LintSnapshotGuard LintGuard(Session.lintScopes(), Header.InheritedAllowLintMask);
        const ScopedSourceAndModule SourceGuard(*Active, Header.Origin.Source, ModuleId{Header.Def.ModuleIndex}, registerDeclOrigin(Header));

        const hir::SemType& ParamTypeInfo = Session.typeTable().get(Param.Type);
        const hir::TypeId ExpectedType = ParamTypeInfo.Kind == hir::SemTypeKind::Reference ? ParamTypeInfo.ElementType : Param.Type;
        auto Value = checkExpr(Param.DefaultAst, Param.DefinitionScope, ExpectedType, ExprUse::Argument);
        const hir::HirExpr* Result = nullptr;
        if (!Value.isError())
        {
            const auto Plan = OverloadResolver(Session, Ffi).matchArgument(Value, Param.Type, Active->Source, Span, true);
            Result = materializeArgument(std::move(Value), {Param.Type, Plan}, Span);
        }

        Evaluating.pop_back();
        return Result;
    }

    std::optional<CheckedExprResult> TypeChecker::tryCheckSpecialForm(const frontend::ast::CallExpr& Expr, ScopeId CurrentScope)
    {
        const auto* Sub = Expr.Callee && Expr.Callee->getKind() == frontend::ast::ExprKind::SubscriptOrGeneric ? frontend::ast::cast<frontend::ast::SubscriptOrGenericExpr>(Expr.Callee) : nullptr;
        const auto* Target = Sub ? Sub->Target : Expr.Callee;
        if (!Target || Target->getKind() != frontend::ast::ExprKind::Identifier)
        {
            return std::nullopt;
        }

        const auto Name = frontend::ast::cast<frontend::ast::IdentifierExpr>(Target)->Name;
        const auto Spelling = core::NamePool::instance().text(Name);
        const auto* Form = std::ranges::find(SpecialForms, Spelling, &SpecialFormDescriptor::Name);
        if (Form == std::end(SpecialForms))
        {
            return std::nullopt;
        }

        // A soft predeclaration is considered only after ordinary lexical lookup misses.
        const auto Order = Session.nameResolver().scope(CurrentScope).CurrentOrder;
        const auto Lookup = Session.nameResolver().lookupUnqualified(CurrentScope, Name, {}, Order);
        if (!Lookup)
        {
            Session.recordModuleLoadFailure(Lookup.error());
            return CheckedExprResult::error(Session.typeTable().builtinError());
        }
        if (Lookup->Kind == LookupOutcomeKind::NotFound)
        {
            if (!Session.wellKnownItems().isBound(Form->Kind))
            {
                static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaUndefinedSymbol>(Active->Source, Target->getSourceRange(), {}, std::string(Spelling)));
                return CheckedExprResult::error(Session.typeTable().builtinError());
            }
        }
        else if (Lookup->Kind != LookupOutcomeKind::Decls || Lookup->Decls.size() != 1U || Session.wellKnownItems().identify(Lookup->Decls.front()) != Form->Kind)
        {
            return std::nullopt;
        }
        return checkSpecialFormCall(*Form, Sub ? Sub->Args : std::span<const frontend::ast::GenericArg>{}, Expr.Args, CurrentScope, Expr.getSourceRange());
    }

    CheckedExprResult TypeChecker::checkCallExpr(const frontend::ast::CallExpr& Expr, ScopeId CurrentScope)
    {
        if (auto Special = tryCheckSpecialForm(Expr, CurrentScope))
        {
            return std::move(*Special);
        }
        const auto Err = CheckedExprResult::error(Session.typeTable().builtinError());
        CheckedExprResult Callee = checkExpr(Expr.Callee, CurrentScope, std::nullopt, ExprUse::Callee);
        if (Callee.isError())
        {
            return Err;
        }

        const auto Span = Expr.getSourceRange();
        const hir::SemFuncSig* Indirect = nullptr;
        if (Callee.overloads().empty())
        {
            const auto& Info = Session.typeTable().get(Callee.Type);
            if (Info.Kind != hir::SemTypeKind::Function || !Info.FuncSig)
            {
                static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaExprNotCallableIndexableOrDeref>(Active->Source, Expr.Callee->getSourceRange(), {}, sema::formatTypeName(Session, Callee.Type), "called"));
                return Err;
            }
            Indirect = Info.FuncSig;
            if (Expr.Args.size() < Indirect->Params.size() || (!Indirect->IsCVariadic && Expr.Args.size() > Indirect->Params.size()))
            {
                static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaNoMatchingOverload>(Active->Source, Span, {}, sema::formatTypeName(Session, Callee.Type), "argument count mismatch"));
                return Err;
            }
        }

        std::vector<CheckedExprResult> Probed;
        Probed.reserve(Expr.Args.size());
        bool Failed = false;
        for (const auto& Arg : Expr.Args)
        {
            if (Indirect && Arg.Label)
            {
                static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaNoMatchingOverload>(Active->Source, Arg.Span, {}, sema::formatTypeName(Session, Callee.Type), "indirect calls do not accept named arguments"));
                return Err;
            }
            Probed.push_back(checkExpr(Arg.Value, CurrentScope, std::nullopt, ExprUse::Argument));
            Failed |= Probed.back().isError();
        }
        if (Failed)
        {
            return Err;
        }

        OverloadResolver Resolver(Session, Ffi);
        hir::HirCallDesc Desc;
        Desc.Span = Span;
        std::vector<ArgumentPlan> Plans;
        std::vector<std::uint32_t> ParamMap;
        std::vector<std::uint32_t> Variadic;
        std::optional<DirectCallPlan> Direct;
        if (Indirect)
        {
            Desc.Target = hir::HirIndirectCallTarget{Callee.expression(), hir::isSingleSlotFunction(*Indirect) ? hir::IndirectCallKind::SingleSlotFuncPtr : hir::IndirectCallKind::TwoSlotFunc};
            Desc.ResultType = Indirect->ReturnType;
            for (std::size_t I = 0; I < Probed.size(); ++I)
            {
                if (I < Indirect->Params.size())
                {
                    const auto Type = Indirect->Params[I].Type;
                    Plans.push_back({Type, Resolver.matchArgument(Probed[I], Type, Active->Source, Expr.Args[I].Span, true)});
                    ParamMap.push_back(static_cast<std::uint32_t>(I));
                }
                else
                {
                    Plans.push_back({{}, {ConversionRank::CVariadic, IdentityConversion{}}});
                    Variadic.push_back(static_cast<std::uint32_t>(I));
                }
            }
        }
        else
        {
            const auto* First = Session.findLoadedDeclHeader(Callee.overloads().front());
            const auto Name = First && First->Name != core::NAME_None ? core::NamePool::instance().text(First->Name) : std::string_view("<func>");
            Direct = Resolver.resolveDirectCall(Name, Callee.overloads(), Expr.Args, Probed, Active->IsComptimeOnly, Active->Source, Span);
            if (!Direct)
            {
                return Err;
            }
            Desc.Target = hir::HirDirectCallTarget{Direct->Header->Def};
            Desc.ResultType = Direct->Detail->Signature.CanonicalSig.ReturnType;
            Desc.IsNoReturn = Direct->Detail->IsNoReturn;
            Plans = std::move(Direct->Arguments);
            ParamMap = std::move(Direct->ParamToEvalOrderMap);
            Variadic = std::move(Direct->VariadicEvalIndices);
        }

        // The selected signature fixes conversions. Evaluate supplied arguments
        // in source order, followed by omitted defaults in parameter order.
        std::vector<const hir::HirExpr*> OrderedArgs;
        OrderedArgs.reserve(std::max(Plans.size(), ParamMap.size()));
        for (std::size_t I = 0; I < Plans.size(); ++I)
        {
            const auto* Value = materializeArgument(std::move(Probed[I]), Plans[I], Expr.Args[I].Span);
            if (!Value)
            {
                return Err;
            }
            OrderedArgs.push_back(Value);
        }
        if (Direct)
        {
            for (std::size_t P = 0; P < ParamMap.size(); ++P)
            {
                if (ParamMap[P] == DirectCallPlan::UseDefault)
                {
                    const auto* Value = evaluateDefaultArgument(*Direct->Header, Direct->Detail->Signature.Params[P]);
                    if (!Value)
                    {
                        return Err;
                    }
                    ParamMap[P] = static_cast<std::uint32_t>(OrderedArgs.size());
                    OrderedArgs.push_back(Value);
                }
            }
        }
        Desc.OrderedEvalArgs = OrderedArgs;
        Desc.ParamToEvalOrderMap = ParamMap;
        Desc.VariadicEvalIndices = Variadic;
        return callResult(Desc, Direct && Direct->Detail->IsNoReturn);
    }
} // namespace ink::sema
