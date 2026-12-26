#include "ink/sema/check/type_checker.h"

#include "ink/core/diagnostic/diagnostic.h"
#include "ink/core/name/name_pool.h"
#include "ink/core/numeric/integer_bits.h"
#include "ink/core/support/macro_utils.h"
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
#include "type_checker_diagnostics.h"

#include <algorithm>
#include <iterator>
#include <string>
#include <utility>

namespace ink::sema
{
    CheckedExprResult TypeChecker::checkSpecialFormCall(const SpecialFormDescriptor& Form, std::span<const frontend::ast::GenericArg> TypeArgs, std::span<const frontend::ast::Argument> CallArgs, ScopeId CurrentScope, core::SourceRange Span)
    {
        const auto Err = CheckedExprResult::error(Session.typeTable().builtinError());

        static_assert(std::ranges::all_of(SpecialForms, [](const SpecialFormDescriptor& Item)
                                          {
                                              return Item.Arity == 1U && Item.TypeArity <= 1U;
                                          }),
                      "Special form handlers require one value and at most one type");
        const auto Name = Form.Name;
        for (const auto& Arg : TypeArgs)
        {
            if (Arg.IsPackExpansion)
            {
                unsupportedSyntax(Arg.Span, "argument pack expansion");
                return Err;
            }
        }
        for (const auto& Arg : CallArgs)
        {
            if (Arg.IsPackExpansion)
            {
                unsupportedSyntax(Arg.Span, "argument pack expansion");
                return Err;
            }
        }
        INK_RETURN_IF(TypeArgs.size() != Form.TypeArity || CallArgs.size() != Form.Arity || (!Form.AllowLabels && ((!TypeArgs.empty() && TypeArgs.front().Label) || CallArgs.front().Label)), errorExpr<core::DiagnosticKind::SemaInvalidCastForm>(Span, std::string(Name), "<arguments>"));
        INK_RETURN_IF(Form.Kind == WellKnownItemKind::AddrOfSpecialForm, buildAddressOfResult(checkExpr(CallArgs[0].Value, CurrentScope, std::nullopt, ExprUse::AddressOf), Span, "addrOf requires a place"));

        if (Form.Kind == WellKnownItemKind::PtrAddrSpecialForm)
        {
            CheckedExprResult Ptr = checkExpr(CallArgs[0].Value, CurrentScope, std::nullopt);
            INK_RETURN_IF(Ptr.isError(), Err);
            if (Ptr.untyped() != nullptr)
            {
                Ptr = landUntypedToDefault(std::move(Ptr), CallArgs[0].Span);
                INK_RETURN_IF(Ptr.isError(), Err);
            }
            INK_RETURN_IF(Ptr.expression() == nullptr || Session.typeTable().get(Ptr.Type).Kind != hir::SemTypeKind::Pointer, errorExpr<core::DiagnosticKind::SemaIllegalCastConversion>(Span, sema::formatTypeName(Session, Ptr.Type), hir::describeBuiltin(hir::BuiltinType::USize).Name, Name));
            CheckedExprResult Out;
            Out.Type = Session.typeTable().builtinSizeInt(hir::Signedness::Unsigned);
            Out.Payload = Active->Builder->buildCast(hir::HirCastKind::PtrToAddr, Ptr.expression(), Out.Type, Span);
            return Out;
        }

        if (Form.Kind == WellKnownItemKind::MoveSpecialForm)
        {
            CheckedExprResult Operand = checkExpr(CallArgs[0].Value, CurrentScope, std::nullopt);
            INK_RETURN_IF(Operand.isError(), Err);
            INK_RETURN_IF(!Operand.expression(), errorExpr<core::DiagnosticKind::SemaMoveNonMovablePlace>(Span, "untyped expression"));
            const auto& Type = Session.typeTable().get(Operand.Type);
            INK_RETURN_IF(hir::hasTypeFlag(Type.Flags, hir::TypeFlags::IsNonMovable) || Type.Kind == hir::SemTypeKind::Void || Type.Kind == hir::SemTypeKind::Reference, errorExpr<core::DiagnosticKind::SemaMoveNonMovableType>(Span, sema::formatTypeName(Session, Operand.Type)));
            // An identity cast can be a pure value backed by a SlotRef.
            INK_RETURN_IF(Operand.Category == hir::PlaceCategory::Rvalue, Operand);
            if (Operand.expression()->kind() == hir::HirExprKind::SlotRef)
            {
                const auto* Ref = hir::cast<hir::HirSlotRefExpr>(Operand.expression());
                CheckedExprResult Out;
                Out.Type = Operand.Type;
                Out.Payload = Active->Builder->buildMoveSlot(Ref->Slot, Operand.Type, Span);
                return Out;
            }
            return errorExpr<core::DiagnosticKind::SemaMoveNonMovablePlace>(Span, "non-slot expression");
        }

        const auto ResolveTarget = [&]()
        {
            return Types.resolveTypeExpr(TypeArgs[0].Value, CurrentScope, {}, TypePositionKind::CastTarget, nullptr, Active->IsComptimeOnly);
        };
        hir::TypeId TargetType;
        if (Active->Progress)
        {
            // The operand may suspend after the cast target was resolved.
            auto [It, First] = Active->Progress->CastTargets.try_emplace(TypeArgs[0].Value);
            if (First)
            {
                It->second = ResolveTarget();
            }
            TargetType = It->second;
        }
        else
        {
            TargetType = ResolveTarget();
        }
        INK_RETURN_IF(TargetType == Session.typeTable().builtinError(), Err);

        const hir::SemType& TargetInfo = Session.typeTable().get(TargetType);
        const bool IsFunctionCast = Form.Kind == WellKnownItemKind::CastSpecialForm && TargetInfo.Kind == hir::SemTypeKind::Function;
        CheckedExprResult Operand = checkExpr(CallArgs[0].Value, CurrentScope, IsFunctionCast ? std::optional{TargetType} : std::nullopt);
        INK_RETURN_IF(Operand.isError(), Err);

        // Cross-class untyped scalar conversion: cast[f64](1) or cast[i32](3.7) lands untyped operand to default first.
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
            INK_RETURN_IF(Operand.isError(), Err);
        }

        if (Form.Kind == WellKnownItemKind::CheckCastSpecialForm)
        {
            const auto Action = Conv.checkCheckedCast(TargetType, Operand, Active->Source, Span);
            INK_RETURN_IF(!Action.has_value(), Err);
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
        INK_RETURN_IF(!Action, Err);
        Operand.Category = hir::PlaceCategory::Rvalue;
        return applyConversion(std::move(Operand), TargetType, *Action, Span);
    }

    CheckedExprResult TypeChecker::callResult(const hir::HirCallDesc& Desc)
    {
        CheckedExprResult Out;
        Out.Type = Desc.ResultType;
        Out.IsDivergent = Desc.IsNoReturn;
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

    const hir::HirExpr* TypeChecker::materializeArgument(CheckedExprResult Value, const ArgumentPlan& Plan, core::SourceRange Span, hir::AbiKind CallAbi)
    {
        INK_RETURN_IF(Value.isError() || Plan.Conversion.Rank == ConversionRank::Inviable, nullptr);
        INK_RETURN_IF(Value.IsDivergent, Value.expression());
        if (Plan.Conversion.Rank == ConversionRank::CVariadic)
        {
            if (Value.conditional() || Value.shift() || Value.PendingMaterialization)
            {
                Value = applyConversion(std::move(Value), Value.Type, Plan.Conversion.Action, Span);
                INK_RETURN_IF(Value.isError(), nullptr);
            }
            const hir::HirExpr* Promoted = nullptr;
            return Overloads.promoteVariadicArg(Value, CallAbi, Promoted, *Active->Builder, Active->Source, Span) ? Promoted : nullptr;
        }

        const auto& Type = Session.typeTable().get(Plan.ParameterType);
        const bool IsRef = Type.Kind == hir::SemTypeKind::Reference;
        Value = applyConversion(std::move(Value), IsRef ? Type.ElementType : Plan.ParameterType, Plan.Conversion.Action, Span);
        INK_RETURN_IF(Value.isError(), nullptr);
        return IsRef ? bindReference(std::move(Value), Plan.ParameterType, ReferenceUse::Argument, Span) : Value.expression();
    }

    const hir::HirExpr* TypeChecker::evaluateDefaultArgument(const SemDeclHeader& Header, const SemParamDetail& Param)
    {
        const auto Span = Param.DefaultAst->getSourceRange();
        const ScopedSourceAndModule SourceGuard(*Active, Header.Origin.Source, ModuleId{Header.Def.ModuleIndex}, registerDeclOrigin(Header));

        const hir::SemType& ParamTypeInfo = Session.typeTable().get(Param.Type);
        const hir::TypeId ExpectedType = ParamTypeInfo.Kind == hir::SemTypeKind::Reference ? ParamTypeInfo.ElementType : Param.Type;
        auto Value = checkExpr(Param.DefaultAst, Param.DefinitionScope, ExpectedType, ExprUse::Argument);
        const hir::HirExpr* Result = nullptr;
        if (!Value.isError())
        {
            const auto Plan = Overloads.matchArgument(Value, Param.Type, Active->Source, Span, true);
            Result = materializeArgument(std::move(Value), {Param.Type, Plan}, Span);
        }

        return Result;
    }

    bool TypeChecker::checkDefaultArguments(hir::DefId FuncDef)
    {
        const SemDeclHeader* Header = Session.findLoadedDeclHeader(FuncDef);
        const SemFunctionDetail* Detail = Session.findFunctionDetail(FuncDef);
        INK_RETURN_IF(Header == nullptr || Detail == nullptr || Header->IsTemplate, true);
        const auto& Params = Detail->Signature.Params;
        bool AllOk = true;
        for (std::size_t P = 0U; P < Params.size(); ++P)
        {
            if (Params[P].DefaultAst != nullptr)
            {
                AllOk &= ensureDefaultChecked(*Header, *Detail, P);
            }
        }
        return AllOk;
    }

    bool TypeChecker::ensureDefaultChecked(const SemDeclHeader& Header, const SemFunctionDetail& Detail, std::size_t Index)
    {
        INK_RETURN_IF(Session.options().Cancel.isCancelled(), false);
        if (const auto Previous = Session.checkedDefaultArg(Header.Def, Index); Previous.wasChecked())
        {
            return !Previous.failed();
        }
        const SemParamDetail& Param = Detail.Signature.Params[Index];
        if (!Param.DefaultAst || !Param.DefinitionScope.valid() || !Param.Type.valid() || Param.Type == Session.typeTable().builtinError())
        {
            Session.recordCheckedDefaultArg(Header.Def, Index, nullptr);
            return false;
        }

        // Checking a nested default switches builders. Keep cycle detection
        // outside the temporary function state, keyed by its declaration.
        const auto Key = std::pair{Header.Def, Index};
        if (std::ranges::contains(CheckingDefaults, Key))
        {
            const auto Name = core::NamePool::instance().text(Header.Name);
            Session.diagEmitter().reportError<core::DiagnosticKind::SemaDependencyCycle>(Header.Origin.Source, Param.DefaultAst->getSourceRange(), "default argument of " + std::string(Name));
            return false;
        }
        CheckingDefaults.push_back(Key);
        hir::HirBuilder Builder(Session.hirArena(), Session.typeTable());
        auto State = ActiveFuncState::beginFunction(Builder, hir::HirFunctionHeader{.OwnerDef = Header.Def, .Signature = Detail.Signature.CanonicalSig, .IsComptimeOnly = Detail.IsComptimeOnly, .IsNoReturn = Detail.IsNoReturn, .InheritedAllowLintMask = Header.InheritedAllowLintMask, .Source = Header.Origin.Source, .Span = Header.Origin.Span});
        const auto ErrorsBefore = Session.diagEmitter().hardErrorCount();
        const hir::HirExpr* Checked = nullptr;
        {
            const ScopedValue ActiveGuard(Active, &State);
            const LintSnapshotGuard LintGuard(Session.lintScopes(), Header.InheritedAllowLintMask);
            Checked = evaluateDefaultArgument(Header, Param);
        }
        Builder.abandonDraft();
        CheckingDefaults.pop_back();
        INK_RETURN_IF(Session.options().Cancel.isCancelled(), false);
        const bool Ok = Checked != nullptr && Session.diagEmitter().hardErrorCount() == ErrorsBefore;
        Session.recordCheckedDefaultArg(Header.Def, Index, Ok ? Checked : nullptr);
        return Ok;
    }

    CheckedExprResult TypeChecker::checkCallExpr(const frontend::ast::CallExpr& Expr, ScopeId CurrentScope)
    {
        const auto Err = CheckedExprResult::error(Session.typeTable().builtinError());
        const auto* Sub = frontend::ast::dynCast<frontend::ast::SubscriptOrGenericExpr>(Expr.Callee);
        const auto* Target = Sub ? Sub->Target : Expr.Callee;
        CheckedExprResult Callee = checkExpr(Target, CurrentScope, std::nullopt, ExprUse::Callee);
        INK_RETURN_IF(Callee.isError(), Err);

        const auto Span = Expr.getSourceRange();
        if (Callee.overloads().size() == 1U)
        {
            if (const auto Kind = Session.wellKnownItems().identify(Callee.overloads().front()))
            {
                const auto* Form = std::ranges::find(SpecialForms, *Kind, &SpecialFormDescriptor::Kind);
                INK_RETURN_IF(Form != std::end(SpecialForms), checkSpecialFormCall(*Form, Sub ? Sub->Args : std::span<const frontend::ast::GenericArg>{}, Expr.Args, CurrentScope, Span));
            }
        }
        if (Sub)
        {
            unsupportedSyntax(Sub->getSourceRange(), frontend::ast::exprKindName(Sub->getKind()));
            return Err;
        }
        const hir::SemFuncSig* Indirect = nullptr;
        if (Callee.overloads().empty())
        {
            const auto& Info = Session.typeTable().get(Callee.Type);
            INK_RETURN_IF(Info.Kind != hir::SemTypeKind::Function || !Info.FuncSig, errorExpr<core::DiagnosticKind::SemaExprNotCallableIndexableOrDeref>(Expr.Callee->getSourceRange(), sema::formatTypeName(Session, Callee.Type), "called"));
            Indirect = Info.FuncSig;
            for (const auto& Arg : Expr.Args)
            {
                if (Arg.IsPackExpansion)
                {
                    unsupportedSyntax(Arg.Span, "argument pack expansion");
                    return Err;
                }
                INK_RETURN_IF(Arg.Label, errorExpr<core::DiagnosticKind::SemaNoMatchingOverload>(Arg.Span, sema::formatTypeName(Session, Callee.Type), "indirect calls do not accept named arguments"));
            }
            INK_RETURN_IF(Expr.Args.size() < Indirect->Params.size() || (!Indirect->IsCVariadic && Expr.Args.size() > Indirect->Params.size()), errorExpr<core::DiagnosticKind::SemaNoMatchingOverload>(Span, sema::formatTypeName(Session, Callee.Type), "argument count mismatch"));
        }

        std::vector<CheckedExprResult> Probed;
        Probed.reserve(Expr.Args.size());
        bool Failed = false;
        for (const auto& Arg : Expr.Args)
        {
            Probed.push_back(checkExpr(Arg.Value, CurrentScope, std::nullopt, ExprUse::Argument));
            Failed |= Probed.back().isError();
        }
        INK_RETURN_IF(Failed, Err);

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
                    Plans.push_back({Type, Overloads.matchArgument(Probed[I], Type, Active->Source, Expr.Args[I].Span, true)});
                    ParamMap.push_back(static_cast<std::uint32_t>(I));
                }
                else
                {
                    auto Plan = Overloads.matchVariadicArgument(Probed[I], Indirect->Abi, Active->Source, Expr.Args[I].Span);
                    if (!Plan)
                    {
                        Session.diagEmitter().emitErrorDiagnostic(std::move(Plan.error()));
                        return Err;
                    }
                    Plans.push_back({Probed[I].Type, std::move(*Plan)});
                    Variadic.push_back(static_cast<std::uint32_t>(I));
                }
            }
        }
        else
        {
            const auto* First = Session.findLoadedDeclHeader(Callee.overloads().front());
            const auto Name = First && First->Name != core::NAME_None ? core::NamePool::instance().text(First->Name) : std::string_view("<func>");
            Direct = Overloads.resolveDirectCall(Name, Callee.overloads(), Expr.Args, Probed, Active->IsComptimeOnly, Active->Source, Span);
            INK_RETURN_IF(!Direct, Err);
            Desc.Target = hir::HirDirectCallTarget{Direct->Header->Def};
            Desc.ResultType = Direct->Detail->Signature.CanonicalSig.ReturnType;
            Desc.IsNoReturn = Direct->Detail->IsNoReturn;
            Plans = std::move(Direct->Arguments);
            ParamMap = std::move(Direct->ParamToEvalOrderMap);
            Variadic = std::move(Direct->VariadicEvalIndices);
        }

        // The selected signature fixes conversions. Evaluate supplied arguments
        // in source order, followed by omitted defaults in parameter order.
        const hir::AbiKind CallAbi = Indirect ? Indirect->Abi : Direct->Detail->Signature.CanonicalSig.Abi;
        std::vector<const hir::HirExpr*> OrderedArgs;
        OrderedArgs.reserve(std::max(Plans.size(), ParamMap.size()));
        for (std::size_t I = 0; I < Plans.size(); ++I)
        {
            const auto* Value = materializeArgument(std::move(Probed[I]), Plans[I], Expr.Args[I].Span, CallAbi);
            INK_RETURN_IF(!Value, Err);
            OrderedArgs.push_back(Value);
        }
        if (Direct)
        {
            for (std::size_t P = 0; P < ParamMap.size(); ++P)
            {
                if (ParamMap[P] == DirectCallPlan::UseDefault)
                {
                    INK_RETURN_IF(!ensureDefaultChecked(*Direct->Header, *Direct->Detail, P), Err);
                    // Definition-site lints belong to ensureDefaultChecked. Rebuild
                    // only this operand with fresh caller slots and the same effects.
                    const LintSnapshotGuard Replay(Session.lintScopes(), Session.context().lintRegistry().allActiveBitsMask());
                    const auto* Value = evaluateDefaultArgument(*Direct->Header, Direct->Detail->Signature.Params[P]);
                    INK_RETURN_IF(!Value, Err);
                    ParamMap[P] = static_cast<std::uint32_t>(OrderedArgs.size());
                    OrderedArgs.push_back(Value);
                }
            }
        }
        Desc.OrderedEvalArgs = OrderedArgs;
        Desc.ParamToEvalOrderMap = ParamMap;
        Desc.VariadicEvalIndices = Variadic;
        return callResult(Desc);
    }
} // namespace ink::sema
