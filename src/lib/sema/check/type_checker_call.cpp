#include "ink/sema/check/type_checker.h"
#include "ink/sema/resolve/operator_protocol.h"

#include "ink/core/diagnostic/diagnostic.h"
#include "ink/core/name/name_pool.h"
#include "ink/core/numeric/integer_bits.h"
#include "ink/core/support/macro_utils.h"
#include "ink/hir/hir_visitor.h"
#include "ink/hir/hir_builder.h"
#include "ink/sema/check/conversion_checker.h"
#include "ink/sema/check/overload_resolver.h"
#include "ink/sema/comptime/comptime_value.h"
#include "ink/sema/diagnostics/lint_registry.h"
#include "ink/sema/diagnostics/sema_diag_emitter.h"
#include "ink/sema/query/query_engine.h"
#include "ink/sema/resolve/name_resolver.h"
#include "ink/sema/session/module_interface.h"
#include "ink/sema/session/sem_decl.h"
#include "ink/sema/session/sema_session.h"
#include "ink/sema/session/type_display.h"
#include "ink/sema/types/type_resolver.h"
#include "candidate_batch.h"
#include "type_checker_diagnostics.h"

#include <algorithm>
#include <iterator>
#include <string>
#include <utility>

namespace ink::sema
{
    namespace
    {
        std::optional<ProtocolOpKind> protocolForForm(WellKnownItemKind Kind)
        {
            using enum WellKnownItemKind;
            switch (Kind)
            {
            case IsCopyConstructibleSpecialForm:
                return ProtocolOpKind::CopyConstructible;
            case IsCopyAssignableSpecialForm:
                return ProtocolOpKind::CopyAssignable;
            case IsMoveAssignableSpecialForm:
                return ProtocolOpKind::MoveAssignable;
            case HasEqSpecialForm:
                return ProtocolOpKind::HasEq;
            case HasLtSpecialForm:
                return ProtocolOpKind::HasLt;
            case HasLeSpecialForm:
                return ProtocolOpKind::HasLe;
            case HasGtSpecialForm:
                return ProtocolOpKind::HasGt;
            case HasGeSpecialForm:
                return ProtocolOpKind::HasGe;
            default:
                return std::nullopt;
            }
        }
    } // namespace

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
        if (Form.Kind == WellKnownItemKind::TypeOfSpecialForm)
        {
            // Discard all expression storage and cleanup actions together.
            // Queries still run in the caller's dependency graph. In
            // particular, looking at an annotated global must only read its
            // GlobalDeclType, even if its initializer is currently active.
            auto& Table = Session.typeTable();
            const auto& Arg = CallArgs.front();
            hir::HirArena Arena;
            hir::HirBuilder Builder(Arena, Table);
            const auto Scope = Builder.beginFunction({.Signature = {.ReturnType = Table.builtinVoid()}, .Source = Active->Source, .Span = Arg.Span});
            ConstProgress Progress{.TypeOnly = true};
            ActiveFuncState State{.OwnerDef = Active->OwnerDef, .OwnerModule = Active->OwnerModule, .Source = Active->Source, .ReceiverSlot = Active->ReceiverSlot, .ReceiverType = Active->ReceiverType, .LocalSlotsByDef = Active->LocalSlotsByDef, .ComptimeLocals = Active->ComptimeLocals, .CurrentCleanup = Scope, .Builder = &Builder, .Progress = &Progress};
            hir::TypeId Type;
            {
                const ScopedValue Guard(Active, &State);
                auto Operand = checkExpr(Arg.Value, CurrentScope);
                INK_RETURN_IF(Operand.isError(), Err);
                INK_RETURN_IF(!Operand.overloads().empty(), errorExpr<core::DiagnosticKind::SemaInvalidTypeofOperand>(Arg.Span, "unresolved overload set"));
                Operand = landUntypedToDefault(std::move(Operand), Arg.Span);
                INK_RETURN_IF(Operand.isError(), Err);
                Type = Operand.Type;
            }
            INK_RETURN_IF(!Table.contains(Type), errorExpr<core::DiagnosticKind::SemaInvalidTypeofOperand>(Arg.Span, "no static type"));
            return buildConstantRvalue(Session.constValPool().intern(ComptimeValue::makeMetaType(Table.builtinMetaType(), Type)), Span);
        }
        if (Form.Kind == WellKnownItemKind::AllocBufferFunc || Form.Kind == WellKnownItemKind::FreeBufferFunc)
        {
            return checkBufferCall(Form, TypeArgs.front(), CallArgs.front(), CurrentScope, Span);
        }
        const auto Protocol = protocolForForm(Form.Kind);
        if (Protocol || Form.Kind == WellKnownItemKind::IsMovableSpecialForm || Form.Kind == WellKnownItemKind::IsUnmanagedSpecialForm)
        {
            const auto Type = Types.resolveTypeExpr(CallArgs.front().Value, CurrentScope, {}, TypePositionKind::GeneralTypeExpr, nullptr, true);
            INK_RETURN_IF(Type == Err.Type, Err);
            const auto& T = Session.typeTable().get(Type);
            bool Answer = false;
            if (Protocol)
            {
                const auto Result = queryProtocol(*Protocol, Type, Active->OwnerModule, {}, Active->Source, Span);
                INK_RETURN_IF(!Result, Err);
                Answer = *Result;
            }
            else
            {
                for (const auto Input : Session.nominalFlagInputs(Type))
                {
                    Session.queryEngine().recordDependency(QueryKey::makeType(QueryKind::NominalInfoBuild, Input), Active->Source, Span);
                }
                Answer = Form.Kind == WellKnownItemKind::IsMovableSpecialForm ? T.Kind != hir::SemTypeKind::Void && T.Kind != hir::SemTypeKind::Reference && !hir::hasTypeFlag(T.Flags, hir::TypeFlags::IsInterface | hir::TypeFlags::IsOpaqueFfi | hir::TypeFlags::IsNonMovable) : hir::hasTypeFlag(T.Flags, hir::TypeFlags::IsUnmanaged);
            }
            return buildConstantRvalue(Session.constValPool().intern(ComptimeValue::makeBool(Session.typeTable().builtinBool(), Answer)), Span);
        }
        INK_RETURN_IF(Form.Kind == WellKnownItemKind::AddrOfSpecialForm, buildAddressOfResult(checkExpr(CallArgs[0].Value, CurrentScope, std::nullopt, ExprUse::AddressOf), Span, "addrOf requires a place"));

        if (Form.Kind == WellKnownItemKind::PtrAddrSpecialForm || Form.Kind == WellKnownItemKind::PtrDataSpecialForm)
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
            if (Form.Kind == WellKnownItemKind::PtrDataSpecialForm)
            {
                auto& Table = Session.typeTable();
                const auto Qual = Table.get(Ptr.Type).IsConstQual ? hir::Qualifier::Const : hir::Qualifier::Mut;
                Out.Type = Table.internPointer(Table.builtinInt(8U, hir::Signedness::Unsigned), Qual);
                Out.Payload = Active->Builder->buildCast(hir::HirCastKind::ExtractPtrData, Ptr.expression(), Out.Type, Span);
                return Out;
            }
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
            if (Operand.Category == hir::PlaceCategory::Rvalue)
            {
                const auto* Owner = Session.findLoadedDeclHeader(Active->OwnerDef);
                const auto* Nominal = Session.layoutTable().findNominalInfo(Operand.Type);
                const bool Scalar = hir::isNumericScalarType(Type) || Type.Kind == hir::SemTypeKind::Bool || Type.Kind == hir::SemTypeKind::Char || (Nominal && Nominal->EnumTagType.valid());
                // A call has an independently determined result type. Removing
                // move cannot propagate a new literal context into its args.
                if (Scalar && Owner && !Owner->IsTemplate && !Operand.IsDivergent && Operand.expression()->kind() == hir::HirExprKind::Call)
                {
                    Operand.RedundantMove = Span;
                }
                return Operand;
            }
            if (Operand.expression()->kind() == hir::HirExprKind::SlotRef)
            {
                const auto* Ref = hir::cast<hir::HirSlotRefExpr>(Operand.expression());
                CheckedExprResult Out;
                Out.Type = Operand.Type;
                Out.Payload = Active->Builder->buildMoveSlot(Ref->Slot, Operand.Type, Span);
                return Out;
            }
            const auto* Place = Operand.expression();
            bool Manual = Place->kind() == hir::HirExprKind::FieldAccess || Place->kind() == hir::HirExprKind::TupleElement || Place->kind() == hir::HirExprKind::ArrayOrSliceIndex;
            if (const auto* Deref = hir::dynCast<hir::HirDerefExpr>(Place))
            {
                Manual = Session.typeTable().get(Deref->PtrExpr->type()).Kind == hir::SemTypeKind::Pointer;
                if (const auto* Ref = hir::dynCast<hir::HirSlotRefExpr>(Deref->PtrExpr); Ref && Ref->Slot == Active->ReceiverSlot)
                {
                    const auto* Info = Session.layoutTable().findNominalInfo(Operand.Type);
                    INK_RETURN_IF(Info && (Info->MoveAssign.MethodDef == Active->OwnerDef || Info->CopyAssign.MethodDef == Active->OwnerDef), errorExpr<core::DiagnosticKind::SemaAssignmentLifetimeViolation>(Span));
                }
            }
            INK_RETURN_IF(!Manual || Place->isUnalignedPacked() || Operand.Category != hir::PlaceCategory::MutablePlace, errorExpr<core::DiagnosticKind::SemaMoveNonMovablePlace>(Span, "a place without mutable storage"));
            CheckedExprResult Out;
            Out.Type = Operand.Type;
            Out.Payload = Active->Builder->buildMovePlace(Place, Operand.Type, Span);
            return Out;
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

        if (Form.Kind == WellKnownItemKind::CastSpecialForm && hir::isIntegerType(TargetInfo) && Operand.Type.valid())
        {
            const auto* Owner = Session.findLoadedDeclHeader(Session.typeTable().get(Operand.Type).NominalDef);
            if (Owner && Owner->Kind == SemDeclKind::Enum)
            {
                const auto Tag = Types.enumTagType(*Owner);
                INK_RETURN_IF(Tag == Err.Type, Err);
                if (!Operand.ConstValue)
                {
                    // Storage may be narrower than the declared discriminant.
                    // First recover that value before converting to the target.
                    INK_RETURN_IF(!Operand.expression(), Err);
                    Operand.Payload = Active->Builder->buildCast(hir::HirCastKind::IntExtendOrTrunc, Operand.expression(), Tag, Span);
                    Operand.Type = Tag;
                    Operand.Category = hir::PlaceCategory::Rvalue;
                    return applyConversion(std::move(Operand), TargetType, hir::HirCastKind::IntExtendOrTrunc, Span);
                }
                const auto& Bits = Session.constValPool().get(*Operand.ConstValue).intValue();
                const bool Signed = hir::isSignedIntegerType(Session.typeTable().get(Tag));
                Operand = buildConstantRvalue(Session.constValPool().intern(Signed ? ComptimeValue::makeSignedInt(Tag, Bits) : ComptimeValue::makeUnsignedInt(Tag, Bits)), Span);
            }
        }

        // Cross-class untyped scalar conversion: cast[f64](1) or cast[i32](3.7) lands untyped operand to default first.
        if (Form.Kind == WellKnownItemKind::CastSpecialForm)
        {
            if (TargetInfo.Kind == hir::SemTypeKind::Nominal && TargetType != Operand.Type && !Operand.IsDivergent && !hir::hasTypeFlag(TargetInfo.Flags, hir::TypeFlags::IsOpaqueFfi | hir::TypeFlags::IsInterface))
            {
                // Keep exact literals until overload resolution. The protocol
                // is target-side only and never participates in implicit casts.
                const CheckedExprResult Base{.Type = TargetType};
                constexpr std::string_view Method = protocolName(ProtocolMethod::CastFrom);
                const auto Methods = lookupMethods(Base, core::NamePool::instance().intern(Method), Span, true);
                const auto Invalid = [&]()
                {
                    Session.diagEmitter().reportError<core::DiagnosticKind::SemaIllegalCastConversion>(Active->Source, Span, formatTypeName(Session, Operand.Type), formatTypeName(Session, TargetType), Name);
                };
                const auto Plan = Overloads.resolveDirectCall(Method, Methods, CallArgs, {&Operand, 1U}, Active->IsComptimeOnly, Active->Source, Span, true, nullptr, {}, Invalid);
                INK_RETURN_IF(!Plan || Plan->Detail->Signature.CanonicalSig.ReturnType != TargetType, Err);
                return buildProtocolCall(*Plan, Base, CallArgs, {&Operand, 1U}, Span, false);
            }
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
        if (Operand.Type == TargetType && std::holds_alternative<IdentityConversion>(*Action) && Operand.Category != hir::PlaceCategory::Rvalue)
        {
            const auto* Owned = initializeOwnedValue(Operand, Span);
            INK_RETURN_IF(!Owned, Err);
            Operand.Payload = Owned;
        }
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
        return IsRef ? bindReference(std::move(Value), Plan.ParameterType, ReferenceUse::Argument, Span) : initializeOwnedValue(Value, Span);
    }

    const hir::HirExpr* TypeChecker::evaluateDefaultArgument(const SemDeclHeader& Header, const SemParamDetail& Param)
    {
        const ScopedValue NoSuspend(Active->Coroutine, std::optional<hir::HirCoroutineInfo>{});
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
        const SemParamDetail& Param = Detail.Signature.Params[Index];
        if (!Param.DefaultAst || !Param.DefinitionScope.valid() || !Param.Type.valid() || Param.Type == Session.typeTable().builtinError())
        {
            Session.recordCheckedDefaultArg(Header.Def, Index, nullptr);
            return false;
        }

        const auto Evaluate = [&]()
        {
            return evaluateDefaultArgument(Header, Param);
        };
        return checkDefaultInDraft(Header, Index, Param.DefaultAst->getSourceRange(), {.Signature = Detail.Signature.CanonicalSig, .IsComptimeOnly = Detail.IsComptimeOnly, .IsNoReturn = Detail.IsNoReturn}, Evaluate);
    }

    bool TypeChecker::checkDefaultInDraft(const SemDeclHeader& Header, std::size_t Index, core::SourceRange Span, hir::HirFunctionHeader Draft, const std::function<const hir::HirExpr*()>& Evaluate)
    {
        INK_RETURN_IF(Session.options().Cancel.isCancelled(), false);
        if (const auto Previous = Session.checkedDefaultArg(Header.Def, Index); Previous.wasChecked())
        {
            return !Previous.failed();
        }
        // Checking a nested default switches builders. Keep cycle detection
        // outside the temporary function state, keyed by its declaration.
        const auto Key = std::pair{Header.Def, Index};
        if (std::ranges::contains(CheckingDefaults, Key))
        {
            const auto Name = core::NamePool::instance().text(Header.Name);
            const auto Description = Header.Kind == SemDeclKind::Field ? "field default of " : "default argument of ";
            Session.diagEmitter().reportError<core::DiagnosticKind::SemaDependencyCycle>(Header.Origin.Source, Span, Description + std::string(Name));
            return false;
        }
        CheckingDefaults.push_back(Key);
        hir::HirBuilder Builder(Session.hirArena(), Session.typeTable());
        Draft.OwnerDef = Header.Def;
        Draft.InheritedAllowLintMask = Header.InheritedAllowLintMask;
        Draft.Source = Header.Origin.Source;
        Draft.Span = Header.Origin.Span;
        auto State = ActiveFuncState::beginFunction(Builder, Draft);
        const auto ErrorsBefore = Session.diagEmitter().hardErrorCount();
        const hir::HirExpr* Checked = nullptr;
        {
            const ScopedValue ActiveGuard(Active, &State);
            const LintSnapshotGuard LintGuard(Session.lintScopes(), Header.InheritedAllowLintMask);
            Checked = Evaluate();
        }
        Builder.abandonDraft();
        CheckingDefaults.pop_back();
        INK_RETURN_IF(Session.options().Cancel.isCancelled(), false);
        const bool Ok = Checked != nullptr && Session.diagEmitter().hardErrorCount() == ErrorsBefore;
        Session.recordCheckedDefaultArg(Header.Def, Index, Ok ? Checked : nullptr);
        return Ok;
    }

    CheckedExprResult TypeChecker::checkCallExpr(const frontend::ast::CallExpr& Expr, ScopeId CurrentScope, std::optional<CheckedExprResult> BoundCallee)
    {
        const auto Err = CheckedExprResult::error(Session.typeTable().builtinError());
        if (const auto* Member = frontend::ast::dynCast<frontend::ast::MemberAccessExpr>(Expr.Callee); Member && Member->Base->getKind() == frontend::ast::ExprKind::Self && Member->Member.isIdentifier())
        {
            const auto* Owner = Session.findLoadedDeclHeader(Active->OwnerDef);
            if (Owner && Owner->Kind == SemDeclKind::Constructor && Member->Member.identifier() == Owner->Name)
            {
                INK_RETURN_IF(Active->Delegation != &Expr, errorExpr<core::DiagnosticKind::SemaCtorDelegationNotFirstStmt>(Expr.getSourceRange()));
                const ScopedValue Guard(Active->InDelegationArgs, true);
                return checkAggregateConstruction(Session.typeTable().get(Active->ReceiverType).ElementType, Expr.Args, CurrentScope, Expr.getSourceRange(), true);
            }
        }
        const auto* Sub = BoundCallee ? nullptr : frontend::ast::dynCast<frontend::ast::SubscriptOrGenericExpr>(Expr.Callee);
        const auto* Target = Sub ? Sub->Target : Expr.Callee;
        CheckedExprResult Callee = BoundCallee ? std::move(*BoundCallee) : checkExpr(Target, CurrentScope, std::nullopt, ExprUse::Callee);
        INK_RETURN_IF(Callee.isError(), Err);

        const auto Span = Expr.getSourceRange();
        if (const auto* Method = std::get_if<CheckedExprResult::PointerMethod>(&Callee.Payload))
        {
            INK_RETURN_IF(Sub, errorExpr<core::DiagnosticKind::SemaNoMatchingOverload>(Span, "pointer method", "unexpected type arguments"));
            return checkPointerMethod(Callee, *Method, Expr, CurrentScope);
        }
        // Only the member selection denotes a pending explicit destructor.
        // Its completed call also carries ExplicitDeinit, but produces void.
        if (frontend::ast::dynCast<frontend::ast::MemberAccessExpr>(Target) && Callee.expression() && Callee.expression()->kind() == hir::HirExprKind::ExplicitDeinit)
        {
            INK_RETURN_IF(Sub || !Expr.Args.empty(), errorExpr<core::DiagnosticKind::SemaNoMatchingOverload>(Span, protocolName(ProtocolMethod::Deinit), "explicit destruction takes no arguments"));
            return Callee;
        }
        if (Callee.ConstValue && Callee.Type == Session.typeTable().builtinMetaType())
        {
            return checkAggregateConstruction(Session.constValPool().get(*Callee.ConstValue).metaTypeValue(), Expr.Args, CurrentScope, Span);
        }
        if (Callee.overloads().size() == 1U)
        {
            const auto Method = Callee.overloads().front();
            if (Callee.Receiver && Session.wellKnownItems().identify(Session.typeTable().get(Callee.Receiver->type()).NominalDef) == WellKnownItemKind::OptionalType)
            {
                const auto* Key = Session.typeTable().get(Callee.Receiver->type()).InstanceKey;
                const auto* Detail = Session.readFunctionSignature(Method, Active->Source, Span, Key);
                if (Key && Detail && Detail->Signature.HasReceiver && Detail->Signature.CanonicalSig.Params.empty())
                {
                    const auto& Sig = Detail->Signature.CanonicalSig;
                    INK_RETURN_IF(Sub || !Expr.Args.empty(), errorExpr<core::DiagnosticKind::SemaNoMatchingOverload>(Span, "optional", "expected no arguments"));
                    const CheckedExprResult Base{.Type = Callee.Receiver->type(), .Category = Callee.Receiver->category(), .Payload = Callee.Receiver};
                    const auto* Receiver = bindReference(Base, Sig.ReceiverType, ReferenceUse::Argument, Span);
                    INK_RETURN_IF(!Receiver, Err);
                    hir::HirCallDesc Call;
                    Call.Target = hir::HirDirectCallTarget{Method, Key, Receiver};
                    Call.ResultType = Sig.ReturnType;
                    Call.Span = Span;
                    return callResult(Call);
                }
            }
            if (const auto Kind = Session.wellKnownItems().identify(Callee.overloads().front()))
            {
                if (*Kind == WellKnownItemKind::AsyncGeneratorNext)
                {
                    INK_RETURN_IF(Sub || !Expr.Args.empty(), errorExpr<core::DiagnosticKind::SemaNoMatchingOverload>(Span, "next", "expected no arguments"));
                    return buildGeneratorNextCall(Callee.Receiver, Span);
                }
                const auto* Form = std::ranges::find(SpecialForms, *Kind, &SpecialFormDescriptor::Kind);
                INK_RETURN_IF(Form != std::end(SpecialForms), checkSpecialFormCall(*Form, Sub ? Sub->Args : std::span<const frontend::ast::GenericArg>{}, Expr.Args, CurrentScope, Span));
            }
        }
        // Attribute decoding precedes ordinary signature binding. Only the
        // intrinsic forms identified above can be evaluated at this point.
        INK_RETURN_IF(Active->ConstantMode == ConstantExprMode::AttributeArgument, Err);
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

        const auto* First = Indirect ? nullptr : Session.findLoadedDeclHeader(Callee.overloads().front());
        const auto Name = First && First->Name != core::NAME_None ? core::NamePool::instance().text(First->Name) : std::string_view("<func>");
        BoundCall Call;
        INK_RETURN_IF(!bindCallArguments(Call, Name, Callee.overloads(), Expr.Args, CurrentScope, Span, Indirect ? Callee.expression() : Callee.Receiver, Indirect), Err);
        return callResult(Call.Desc);
    }

    bool TypeChecker::isAggregateLiteral(const frontend::ast::Expr* Value)
    {
        while (const auto* Parens = frontend::ast::dynCast<frontend::ast::ParenExpr>(Value))
        {
            Value = Parens->Inner;
        }
        using enum frontend::ast::ExprKind;
        const auto Kind = Value->getKind();
        return Kind == ArrayLiteral || Kind == ArrayRepeat || Kind == UnresolvedSpreadCollection || Kind == MapLiteral || Kind == Tuple;
    }

    hir::TypeId TypeChecker::argumentValueType(hir::TypeId Parameter) const
    {
        const auto& Info = Session.typeTable().get(Parameter);
        return Info.Kind == hir::SemTypeKind::Reference ? Info.ElementType : Parameter;
    }

    CheckedExprResult TypeChecker::probeLiteral(const frontend::ast::Expr* Value, ScopeId CurrentScope, std::optional<hir::TypeId> Expected)
    {
        // Neither speculative slots nor suspension IDs can escape a
        // candidate. Keep only the result type and category. Replay the
        // selected literal once in the real builder, with normal lints.
        hir::HirArena Arena;
        hir::HirBuilder Scratch(Arena, Session.typeTable());
        auto Trial = *Active;
        Trial.Progress = nullptr;
        Trial.Builder = &Scratch;
        Trial.CurrentCleanup = Scratch.beginFunction({.OwnerDef = Trial.OwnerDef, .Signature = {.ReturnType = Trial.ReturnType}, .IsComptimeOnly = Trial.IsComptimeOnly, .Source = Trial.Source, .Span = Value->getSourceRange()}, Trial.Coroutine);
        const ScopedValue SwitchState(Active, &Trial);
        const LintSnapshotGuard Replay(Session.lintScopes(), Session.context().lintRegistry().allActiveBitsMask());
        auto Result = checkExpr(Value, CurrentScope, Expected, ExprUse::Argument);
        if (!Result.isError())
        {
            Result.Payload = static_cast<const hir::HirExpr*>(nullptr);
        }
        return Result;
    }

    bool TypeChecker::probeArgument(const frontend::ast::Argument& Arg, ScopeId Scope, CheckedExprResult& Out, std::optional<CheckedExprResult> Single)
    {
        if (Active->Progress || !isAggregateLiteral(Arg.Value))
        {
            Out = Single ? std::move(*Single) : checkExpr(Arg.Value, Scope, std::nullopt, ExprUse::Argument);
            return !Out.isError();
        }
        CandidateBatch Batch{Session.queryEngine(), {}};
        CandidateEffectScope Trial(Session.diagEmitter(), Batch.Pending.emplace_back());
        SfinaeDiagTrap Trap(Session.diagEmitter());
        Out = probeLiteral(Arg.Value, Scope, std::nullopt);
        return !Trap.encounteredHardError();
    }

    std::optional<ConversionPlan> TypeChecker::matchLiteral(const frontend::ast::Argument& Arg, const CheckedExprResult& Independent, ScopeId Scope, hir::TypeId Parameter)
    {
        INK_RETURN_IF(Active->Progress || Independent.expression() || !isAggregateLiteral(Arg.Value), std::nullopt);
        if (!Independent.isError())
        {
            auto Match = Overloads.matchArgument(Independent, Parameter, Active->Source, Arg.Span, false);
            INK_RETURN_IF(Match.Rank != ConversionRank::Inviable, Match);
        }
        const auto Literal = probeLiteral(Arg.Value, Scope, argumentValueType(Parameter));
        INK_RETURN_IF(Literal.isError(), ConversionPlan{});
        auto Plan = Overloads.matchArgument(Literal, Parameter, Active->Source, Arg.Span, true);
        if (!Independent.isError() && Plan.Rank != ConversionRank::Inviable)
        {
            Plan.Rank = retypedRank(Plan.Rank);
        }
        return Plan;
    }

    bool TypeChecker::replayLiteral(const frontend::ast::Argument& Arg, CheckedExprResult& Value, ScopeId Scope, const ArgumentPlan& Plan)
    {
        INK_RETURN_IF(Active->Progress || !isAggregateLiteral(Arg.Value), true);
        const auto Rank = Plan.Conversion.Rank;
        INK_RETURN_IF(Rank == ConversionRank::Inviable, false);
        const bool NeedsType = Value.isError() || (Rank >= ConversionRank::RetypedExact && Rank < ConversionRank::CVariadic);
        const auto Expected = NeedsType ? std::optional(argumentValueType(Plan.ParameterType)) : std::nullopt;
        Value = checkExpr(Arg.Value, Scope, Expected, ExprUse::Argument);
        return !Value.isError();
    }

    // Constructors and ordinary calls use the same independent probe, private
    // contextual checks, winner replay and definition-site default arguments.
    bool TypeChecker::bindCallArguments(BoundCall& Call, std::string_view Name, std::span<const hir::DefId> Candidates, std::span<const frontend::ast::Argument> Args, ScopeId CurrentScope, core::SourceRange Span, const hir::HirExpr* ReceiverOrCallee, const hir::SemFuncSig* Indirect, std::optional<CheckedExprResult> Single)
    {
        std::vector<CheckedExprResult> Probed(Args.size());
        bool Failed = false;
        for (std::size_t I = 0; I < Args.size(); ++I)
        {
            Failed |= !probeArgument(Args[I], CurrentScope, Probed[I], std::move(Single));
        }
        INK_RETURN_IF(Failed, false);
        const auto MatchLiteral = [&](std::size_t I, hir::TypeId Parameter)
        {
            return matchLiteral(Args[I], Probed[I], CurrentScope, Parameter);
        };

        auto& Desc = Call.Desc;
        Desc.Span = Span;
        std::vector<ArgumentPlan> Plans;
        auto& ParamMap = Call.ParamMap;
        auto& Variadic = Call.Variadic;
        std::optional<DirectCallPlan> Direct;
        if (Indirect)
        {
            Desc.Target = hir::HirIndirectCallTarget{ReceiverOrCallee, hir::isSingleSlotFunction(*Indirect) ? hir::IndirectCallKind::SingleSlotFuncPtr : hir::IndirectCallKind::TwoSlotFunc};
            Desc.ResultType = Indirect->ReturnType;
            for (std::size_t I = 0; I < Probed.size(); ++I)
            {
                if (I < Indirect->Params.size())
                {
                    const auto Type = Indirect->Params[I].Type;
                    const auto Contextual = MatchLiteral(I, Type);
                    Plans.push_back({Type, Contextual ? *Contextual : Overloads.matchArgument(Probed[I], Type, Active->Source, Args[I].Span, true)});
                    ParamMap.push_back(static_cast<std::uint32_t>(I));
                }
                else
                {
                    auto Plan = Overloads.matchVariadicArgument(Probed[I], Indirect->Abi, Active->Source, Args[I].Span);
                    if (!Plan)
                    {
                        Session.diagEmitter().emitErrorDiagnostic(std::move(Plan.error()));
                        return false;
                    }
                    Plans.push_back({Probed[I].Type, std::move(*Plan)});
                    Variadic.push_back(static_cast<std::uint32_t>(I));
                }
            }
        }
        else
        {
            Direct = Overloads.resolveDirectCall(Name, Candidates, Args, Probed, Active->IsComptimeOnly, Active->Source, Span, true, ReceiverOrCallee, MatchLiteral);
            INK_RETURN_IF(!Direct, false);
            const hir::HirExpr* Receiver = ReceiverOrCallee;
            if (Receiver && Direct->Detail->Signature.HasReceiver && !Direct->Detail->Signature.ReceiverIsByValue)
            {
                CheckedExprResult Base;
                Base.Payload = Receiver;
                Base.Type = Receiver->type();
                Base.Category = Receiver->category();
                Receiver = bindReference(Base, Direct->Detail->Signature.CanonicalSig.ReceiverType, ReferenceUse::Argument, Receiver->span());
                INK_RETURN_IF(!Receiver, false);
            }
            Desc.Target = hir::HirDirectCallTarget{Direct->Header->Def, nullptr, Receiver};
            Desc.ResultType = Direct->Detail->Signature.CanonicalSig.ReturnType;
            Desc.IsNoReturn = Direct->Detail->IsNoReturn;
            Plans = std::move(Direct->Arguments);
            ParamMap = std::move(Direct->ParamToEvalOrderMap);
            Variadic = std::move(Direct->VariadicEvalIndices);
        }

        // The selected signature fixes conversions. Evaluate supplied arguments
        // in source order, followed by omitted defaults in parameter order.
        const hir::AbiKind CallAbi = Indirect ? Indirect->Abi : Direct->Detail->Signature.CanonicalSig.Abi;
        auto& OrderedArgs = Call.Arguments;
        OrderedArgs.reserve(std::max(Plans.size(), ParamMap.size()));
        for (std::size_t I = 0; I < Plans.size(); ++I)
        {
            INK_RETURN_IF(!replayLiteral(Args[I], Probed[I], CurrentScope, Plans[I]), false);
            const auto* Value = materializeArgument(std::move(Probed[I]), Plans[I], Args[I].Span, CallAbi);
            INK_RETURN_IF(!Value, false);
            OrderedArgs.push_back(Value);
        }
        if (Direct)
        {
            for (std::size_t P = 0; P < ParamMap.size(); ++P)
            {
                if (ParamMap[P] == DirectCallPlan::UseDefault)
                {
                    INK_RETURN_IF(!ensureDefaultChecked(*Direct->Header, *Direct->Detail, P), false);
                    // Definition-site lints belong to ensureDefaultChecked. Rebuild
                    // only this operand with fresh caller slots and the same effects.
                    const LintSnapshotGuard Replay(Session.lintScopes(), Session.context().lintRegistry().allActiveBitsMask());
                    const auto* Value = evaluateDefaultArgument(*Direct->Header, Direct->Detail->Signature.Params[P]);
                    INK_RETURN_IF(!Value, false);
                    ParamMap[P] = static_cast<std::uint32_t>(OrderedArgs.size());
                    OrderedArgs.push_back(Value);
                }
            }
        }
        Desc.OrderedEvalArgs = OrderedArgs;
        Desc.ParamToEvalOrderMap = ParamMap;
        Desc.VariadicEvalIndices = Variadic;
        return true;
    }
} // namespace ink::sema
