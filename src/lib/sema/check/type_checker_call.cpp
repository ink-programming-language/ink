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
#include "protocol_capability.h"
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
        if (IsRef)
        {
            const auto* Cast = std::get_if<hir::HirCastKind>(&Plan.Conversion.Action);
            const bool IsPolyRef = Cast && (*Cast == hir::HirCastKind::ClassPtrOrRefUpcast || *Cast == hir::HirCastKind::MakeInterfaceFatPtr || *Cast == hir::HirCastKind::ParentInterfaceUpcast);
            if (!IsPolyRef)
            {
                Value = applyConversion(std::move(Value), Type.ElementType, Plan.Conversion.Action, Span);
                INK_RETURN_IF(Value.isError(), nullptr);
            }
            return bindReference(std::move(Value), Plan.ParameterType, ReferenceUse::Argument, Span);
        }
        Value = applyConversion(std::move(Value), Plan.ParameterType, Plan.Conversion.Action, Span);
        INK_RETURN_IF(Value.isError(), nullptr);
        return initializeOwnedValue(Value, Span);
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

    CheckedExprResult TypeChecker::checkCallExpr(const frontend::ast::CallExpr& Expr, ScopeId CurrentScope, std::optional<CheckedExprResult> BoundCallee, std::optional<hir::TypeId> ExpectedType)
    {
        const auto Err = CheckedExprResult::error(Session.typeTable().builtinError());
        // IIFE: (lambda(x) => x + 1)(5) directly checks arguments, infers omitted parameter types, and calls without boxing.
        if (!BoundCallee)
        {
            const frontend::ast::Expr* Peeled = Expr.Callee;
            while (const auto* Paren = frontend::ast::dynCast<frontend::ast::ParenExpr>(Peeled))
            {
                Peeled = Paren->Inner;
            }
            if (const auto* Lambda = frontend::ast::dynCast<frontend::ast::LambdaExpr>(Peeled))
            {
                std::vector<CheckedExprResult> IifeArgs;
                std::vector<core::SourceRange> IifeSpans;
                IifeArgs.reserve(Expr.Args.size());
                IifeSpans.reserve(Expr.Args.size());
                for (const auto& Arg : Expr.Args)
                {
                    if (Arg.IsPackExpansion)
                    {
                        unsupportedSyntax(Arg.Span, "argument pack expansion");
                        return Err;
                    }
                    auto Val = checkExpr(Arg.Value, CurrentScope, std::nullopt, ExprUse::Argument);
                    INK_RETURN_IF(Val.isError(), Err);
                    IifeArgs.push_back(std::move(Val));
                    IifeSpans.push_back(Arg.Span);
                }
                auto ClosureVal = checkLambdaExpr(*Lambda, CurrentScope, ExpectedType, IifeArgs, IifeSpans, true);
                INK_RETURN_IF(ClosureVal.isError() || !ClosureVal.expression(), Err);
                const auto& ClosureInfo = Session.typeTable().get(ClosureVal.Type);
                const hir::DefId ClosureDef = ClosureInfo.NominalDef;
                const auto* Detail = Session.findFunctionDetail(ClosureDef, ClosureInfo.InstanceKey);
                INK_RETURN_IF(!Detail, Err);
                const auto EnvRefType = Session.typeTable().internReference(ClosureVal.Type, hir::Qualifier::Const);
                const auto* EnvRef = bindReference(std::move(ClosureVal), EnvRefType, ReferenceUse::Argument, Expr.Callee->getSourceRange());
                INK_RETURN_IF(!EnvRef, Err);

                const auto Span = Expr.getSourceRange();
                const auto Plan = Overloads.resolveDirectCall("<lambda>", std::span(&ClosureDef, 1U), Expr.Args, IifeArgs, Active->IsComptimeOnly, Active->Source, Span, true, EnvRef);
                INK_RETURN_IF(!Plan, Err);
                std::vector<const hir::HirExpr*> OrderedArgs;
                OrderedArgs.reserve(std::max(Plan->Arguments.size(), Plan->ParamToEvalOrderMap.size()));
                for (std::size_t I = 0U; I < Plan->Arguments.size(); ++I)
                {
                    const auto* Mat = materializeArgument(std::move(IifeArgs[I]), Plan->Arguments[I], Expr.Args[I].Span, Detail->Signature.CanonicalSig.Abi);
                    INK_RETURN_IF(!Mat, Err);
                    OrderedArgs.push_back(Mat);
                }
                std::vector<std::uint32_t> ParamMap = Plan->ParamToEvalOrderMap;
                for (std::size_t P = 0U; P < ParamMap.size(); ++P)
                {
                    if (ParamMap[P] == DirectCallPlan::UseDefault)
                    {
                        const auto* ClosureHdr = Session.findLoadedDeclHeader(ClosureDef);
                        INK_RETURN_IF(!ClosureHdr || !ensureDefaultChecked(*ClosureHdr, *Detail, P), Err);
                        const LintSnapshotGuard Replay(Session.lintScopes(), Session.context().lintRegistry().allActiveBitsMask());
                        const auto* Val = evaluateDefaultArgument(*ClosureHdr, Detail->Signature.Params[P]);
                        INK_RETURN_IF(!Val, Err);
                        ParamMap[P] = static_cast<std::uint32_t>(OrderedArgs.size());
                        OrderedArgs.push_back(Val);
                    }
                }
                hir::HirCallDesc Desc;
                Desc.Target = hir::HirDirectCallTarget{ClosureDef, ClosureInfo.InstanceKey, EnvRef};
                Desc.ResultType = Detail->Signature.CanonicalSig.ReturnType;
                Desc.IsNoReturn = Detail->IsNoReturn;
                Desc.OrderedEvalArgs = OrderedArgs;
                Desc.ParamToEvalOrderMap = ParamMap;
                Desc.Span = Span;
                return callResult(Desc);
            }
        }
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
        bool ExplicitCalleeMove = false;
        if (Callee.overloads().empty())
        {
            const auto& Info = Session.typeTable().get(Callee.Type);
            if (Info.Kind == hir::SemTypeKind::Closure && Info.NominalDef.valid())
            {
                const hir::DefId ClosureDef = Info.NominalDef;
                const auto* ClosureHdr = Session.findLoadedDeclHeader(ClosureDef);
                const hir::HirExpr* EnvArg = nullptr;
                if (ClosureHdr && ClosureHdr->IsAsync)
                {
                    EnvArg = initializeOwnedValue(Callee, Expr.Callee->getSourceRange());
                    INK_RETURN_IF(!EnvArg, Err);
                }
                else
                {
                    const auto EnvRefType = Session.typeTable().internReference(Callee.Type, hir::Qualifier::Const);
                    EnvArg = bindReference(std::move(Callee), EnvRefType, ReferenceUse::Argument, Expr.Callee->getSourceRange());
                    INK_RETURN_IF(!EnvArg, Err);
                }
                BoundCall Call;
                INK_RETURN_IF(!bindCallArguments(Call, "<closure>", std::span(&ClosureDef, 1U), Expr.Args, CurrentScope, Span, EnvArg, nullptr, std::nullopt, true), Err);
                return callResult(Call.Desc);
            }
            INK_RETURN_IF(Info.Kind != hir::SemTypeKind::Function || !Info.FuncSig, errorExpr<core::DiagnosticKind::SemaExprNotCallableIndexableOrDeref>(Expr.Callee->getSourceRange(), sema::formatTypeName(Session, Callee.Type), "called"));
            Indirect = Info.FuncSig;
            if (!hir::isSingleSlotFunction(*Indirect) && Callee.expression() != nullptr)
            {
                const auto Kind = Callee.expression()->kind();
                ExplicitCalleeMove = Kind == hir::HirExprKind::MoveSlot || Kind == hir::HirExprKind::MovePlace;
            }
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

        // Handle Type.method(receiver, args...) qualified static calls (class-super-dispatch).
        if (!Indirect && Callee.QualifiedReceiverType.valid())
        {
            auto SplitLayer = [&](std::span<const hir::DefId> Layer, std::vector<hir::DefId>& StaticOut, std::vector<hir::DefId>& InstanceOut)
            {
                for (const auto Cand : Layer)
                {
                    const auto* Hdr = Session.findLoadedDeclHeader(Cand);
                    if (Hdr && Hdr->IsStatic)
                    {
                        StaticOut.push_back(Cand);
                    }
                    else if (Hdr)
                    {
                        InstanceOut.push_back(Cand);
                    }
                }
            };
            std::vector<std::vector<hir::DefId>> StaticLayers;
            std::vector<std::vector<hir::DefId>> InstanceLayers;
            {
                std::vector<hir::DefId> S0;
                std::vector<hir::DefId> I0;
                SplitLayer(Callee.overloads(), S0, I0);
                if (!S0.empty())
                {
                    StaticLayers.push_back(std::move(S0));
                }
                if (!I0.empty())
                {
                    InstanceLayers.push_back(std::move(I0));
                }
                for (const auto& Fb : Callee.FallbackLayers)
                {
                    std::vector<hir::DefId> SL;
                    std::vector<hir::DefId> IL;
                    SplitLayer(Fb, SL, IL);
                    if (!SL.empty())
                    {
                        StaticLayers.push_back(std::move(SL));
                    }
                    if (!IL.empty())
                    {
                        InstanceLayers.push_back(std::move(IL));
                    }
                }
            }
            const bool TryInstance = !InstanceLayers.empty() && !Expr.Args.empty() && !Expr.Args.front().Label && !Expr.Args.front().IsPackExpansion;
            if (!StaticLayers.empty() && !TryInstance)
            {
                BoundCall Call;
                const auto Rest = std::span<const std::vector<hir::DefId>>(StaticLayers).subspan(1U);
                INK_RETURN_IF(!bindCallArguments(Call, Name, StaticLayers.front(), Expr.Args, CurrentScope, Span, nullptr, nullptr, std::nullopt, true, false, Rest), Err);
                return callResult(Call.Desc);
            }
            if (TryInstance)
            {
                // Probe receiver (first positional arg) without auto-deref on pointers.
                const auto RecvVal = checkExpr(Expr.Args.front().Value, CurrentScope, std::nullopt, ExprUse::Argument);
                INK_RETURN_IF(RecvVal.isError(), Err);
                const hir::TypeId QualType = Callee.QualifiedReceiverType;
                const bool RecvMatches = RecvVal.expression() != nullptr && (RecvVal.Type == QualType || ConversionChecker::polymorphicUpcastKind(Session, RecvVal.Type, QualType).has_value());
                if (RecvMatches)
                {
                    std::vector<std::vector<hir::DefId>> EligibleLayers;
                    for (const auto& Layer : InstanceLayers)
                    {
                        std::vector<hir::DefId> Eligible;
                        for (const auto Cand : Layer)
                        {
                            const auto* Detail = Session.readFunctionSignature(Cand, Active->Source, Span);
                            if (!Detail)
                            {
                                continue;
                            }
                            if (Detail->Signature.ReceiverIsMutRef && RecvVal.Category != hir::PlaceCategory::MutablePlace)
                            {
                                continue;
                            }
                            Eligible.push_back(Cand);
                        }
                        if (!Eligible.empty())
                        {
                            EligibleLayers.push_back(std::move(Eligible));
                        }
                    }
                    if (!EligibleLayers.empty())
                    {
                        BoundCall Call;
                        const auto Rest = std::span<const std::vector<hir::DefId>>(EligibleLayers).subspan(1U);
                        INK_RETURN_IF(!bindCallArguments(Call, Name, EligibleLayers.front(), Expr.Args.subspan(1U), CurrentScope, Span, RecvVal.expression(), nullptr, std::nullopt, true, false, Rest), Err);
                        return callResult(Call.Desc);
                    }
                }
                if (!StaticLayers.empty())
                {
                    BoundCall Call;
                    const auto Rest = std::span<const std::vector<hir::DefId>>(StaticLayers).subspan(1U);
                    INK_RETURN_IF(!bindCallArguments(Call, Name, StaticLayers.front(), Expr.Args, CurrentScope, Span, nullptr, nullptr, std::nullopt, true, false, Rest), Err);
                    return callResult(Call.Desc);
                }
                return errorExpr<core::DiagnosticKind::SemaNoMatchingOverload>(Span, Name, "receiver does not match qualified type '" + formatTypeName(Session, QualType) + "'");
            }
        }

        BoundCall Call;
        INK_RETURN_IF(!bindCallArguments(Call, Name, Callee.overloads(), Expr.Args, CurrentScope, Span, Indirect ? Callee.expression() : Callee.Receiver, Indirect, std::nullopt, Callee.BypassVirtualDispatch, ExplicitCalleeMove, Callee.FallbackLayers), Err);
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
        Trial.IsSpeculative = true;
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
    bool TypeChecker::bindCallArguments(BoundCall& Call, std::string_view Name, std::span<const hir::DefId> Candidates, std::span<const frontend::ast::Argument> Args, ScopeId CurrentScope, core::SourceRange Span, const hir::HirExpr* ReceiverOrCallee, const hir::SemFuncSig* Indirect, std::optional<CheckedExprResult> Single, bool BypassVirtualDispatch, bool ExplicitCalleeMove, std::span<const std::vector<hir::DefId>> FallbackLayers)
    {
        // Pre-resolve contextual parameter types for lambda arguments with omitted annotations per closure-type-inference.
        std::vector<std::optional<hir::TypeId>> ContextualLambdaTypes(Args.size());
        for (std::size_t I = 0U; I < Args.size(); ++I)
        {
            if (Single && I == 0U)
            {
                continue;
            }
            if (!isLambdaWithInferredTypes(Args[I].Value))
            {
                continue;
            }
            const frontend::ast::Expr* Peeled = Args[I].Value;
            while (const auto* Paren = frontend::ast::dynCast<frontend::ast::ParenExpr>(Peeled))
            {
                Peeled = Paren->Inner;
            }
            const auto* Lambda = frontend::ast::cast<frontend::ast::LambdaExpr>(Peeled);
            std::vector<const hir::SemFuncSig*> MatchingParamSigs;
            if (Indirect && I < Indirect->Params.size())
            {
                const auto& PT = Session.typeTable().get(argumentValueType(Indirect->Params[I].Type));
                if (PT.Kind == hir::SemTypeKind::Function && PT.FuncSig && PT.FuncSig->Params.size() == Lambda->Params.size())
                {
                    MatchingParamSigs.push_back(PT.FuncSig);
                }
            }
            else if (!Indirect)
            {
                for (const hir::DefId CandDef : Candidates)
                {
                    const auto* Detail = Session.readFunctionSignature(CandDef, Active->Source, Span);
                    if (!Detail)
                    {
                        continue;
                    }
                    const auto& Params = Detail->Signature.Params;
                    if (Args.size() > Params.size() && !Detail->Signature.CanonicalSig.IsCVariadic)
                    {
                        continue;
                    }
                    std::optional<std::size_t> ParamIdx;
                    if (Args[I].Label && Args[I].Label->isIdentifier())
                    {
                        for (std::size_t P = 0U; P < Params.size(); ++P)
                        {
                            if (!Params[P].IsAnonymous && Params[P].Name == Args[I].Label->identifier())
                            {
                                ParamIdx = P;
                                break;
                            }
                        }
                    }
                    else if (I < Params.size())
                    {
                        ParamIdx = I;
                    }
                    if (!ParamIdx.has_value())
                    {
                        continue;
                    }
                    const auto& PT = Session.typeTable().get(argumentValueType(Params[*ParamIdx].Type));
                    if (PT.Kind == hir::SemTypeKind::Function && PT.FuncSig && PT.FuncSig->Params.size() == Lambda->Params.size())
                    {
                        MatchingParamSigs.push_back(PT.FuncSig);
                    }
                }
            }
            if (MatchingParamSigs.empty())
            {
                continue;
            }
            // Verify consensus on every omitted parameter type (no speculative trial on conflicting overloads!).
            const auto* FirstSig = MatchingParamSigs.front();
            std::vector<hir::SemFuncParam> ConsensusParams(Lambda->Params.size());
            bool Conflict = false;
            for (std::size_t P = 0U; P < Lambda->Params.size(); ++P)
            {
                const hir::TypeId ExpectedP = FirstSig->Params[P].Type;
                for (std::size_t C = 1U; C < MatchingParamSigs.size(); ++C)
                {
                    if (MatchingParamSigs[C]->Params[P].Type != ExpectedP)
                    {
                        if (const auto* Normal = Lambda->Params[P].normal(); Normal && Normal->Type == nullptr)
                        {
                            Conflict = true;
                            break;
                        }
                    }
                }
                if (Conflict)
                {
                    break;
                }
                ConsensusParams[P] = {ExpectedP};
            }
            if (Conflict)
            {
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaLambdaTypeInferenceFailed>(Active->Source, Args[I].Span, "overloaded call candidates disagree on omitted lambda parameter type");
                return false;
            }
            hir::TypeId ConsensusRet = FirstSig->ReturnType;
            for (std::size_t C = 1U; C < MatchingParamSigs.size(); ++C)
            {
                if (MatchingParamSigs[C]->ReturnType != ConsensusRet)
                {
                    ConsensusRet = Session.typeTable().builtinError();
                    break;
                }
            }
            hir::SemFuncSig ConsensusSig;
            ConsensusSig.Abi = FirstSig->Abi;
            ConsensusSig.Spelling = FirstSig->Spelling;
            ConsensusSig.Params = ConsensusParams;
            ConsensusSig.ReturnType = ConsensusRet;
            ContextualLambdaTypes[I] = Session.typeTable().internFunc(ConsensusSig);
        }

        std::vector<CheckedExprResult> Probed(Args.size());
        bool Failed = false;
        for (std::size_t I = 0; I < Args.size(); ++I)
        {
            if (ContextualLambdaTypes[I].has_value())
            {
                Probed[I] = checkExpr(Args[I].Value, CurrentScope, ContextualLambdaTypes[I], ExprUse::Argument);
                Failed |= Probed[I].isError();
            }
            else
            {
                Failed |= !probeArgument(Args[I], CurrentScope, Probed[I], std::move(Single));
            }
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
            const auto IndKind = hir::isSingleSlotFunction(*Indirect) ? hir::IndirectCallKind::SingleSlotFuncPtr : (ExplicitCalleeMove ? hir::IndirectCallKind::TwoSlotFuncExplicitMove : hir::IndirectCallKind::TwoSlotFunc);
            Desc.Target = hir::HirIndirectCallTarget{ReceiverOrCallee, IndKind};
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
            if (FallbackLayers.empty())
            {
                Direct = Overloads.resolveDirectCall(Name, Candidates, Args, Probed, Active->IsComptimeOnly, Active->Source, Span, true, ReceiverOrCallee, MatchLiteral);
            }
            else
            {
                std::vector<std::vector<hir::DefId>> AllLayers;
                AllLayers.reserve(1U + FallbackLayers.size());
                AllLayers.emplace_back(Candidates.begin(), Candidates.end());
                for (const auto& Layer : FallbackLayers)
                {
                    AllLayers.push_back(Layer);
                }
                Direct = Overloads.resolveLayeredCall(Name, AllLayers, Args, Probed, Active->IsComptimeOnly, Active->Source, Span, true, ReceiverOrCallee, MatchLiteral);
            }
            INK_RETURN_IF(!Direct, false);
            const hir::HirExpr* Receiver = ReceiverOrCallee;
            const hir::TypeId StaticRecvType = Receiver ? Receiver->type() : hir::TypeId{};
            if (Receiver && Direct->Detail->Signature.HasReceiver && !Direct->Detail->Signature.ReceiverIsByValue)
            {
                CheckedExprResult Base;
                Base.Payload = Receiver;
                Base.Type = Receiver->type();
                Base.Category = Receiver->category();
                const hir::TypeId ExpectedRef = Direct->Detail->Signature.CanonicalSig.ReceiverType;
                const bool IsInterfaceRecv = hir::hasTypeFlag(Session.typeTable().get(StaticRecvType).Flags, hir::TypeFlags::IsInterface);
                // When calling through an interface receiver &I, bind to &I / &const I directly (NOT parent interface)
                // so the virtual call carries the receiver's static interface table slot!
                const hir::TypeId BindRefType = (!BypassVirtualDispatch && IsInterfaceRecv) ? Session.typeTable().internReference(StaticRecvType, Direct->Detail->Signature.ReceiverIsMutRef ? hir::Qualifier::Mut : hir::Qualifier::Const) : ExpectedRef;
                Receiver = bindReference(Base, BindRefType, ReferenceUse::Argument, Receiver->span());
                INK_RETURN_IF(!Receiver, false);
            }
            else if (Receiver && Direct->Detail->Signature.HasReceiver && Direct->Detail->Signature.ReceiverIsByValue)
            {
                CheckedExprResult Base;
                Base.Payload = Receiver;
                Base.Type = Receiver->type();
                Base.Category = Receiver->category();
                Receiver = initializeOwnedValue(Base, Receiver->span());
                INK_RETURN_IF(!Receiver, false);
            }

            // Decide between DirectStatic, ClassVirtualSlot, and InterfaceVirtualSlot.
            bool EmittedVirtual = false;
            if (!BypassVirtualDispatch && Receiver != nullptr && StaticRecvType.valid())
            {
                const auto& RecvTypeInfo = Session.typeTable().get(StaticRecvType);
                if (hir::hasTypeFlag(RecvTypeInfo.Flags, hir::TypeFlags::IsInterface))
                {
                    if (const auto* Hier = Session.findNominalHierarchy(StaticRecvType))
                    {
                        if (const auto It = Hier->InterfaceBindings.find(StaticRecvType); It != Hier->InterfaceBindings.end())
                        {
                            for (std::uint32_t SlotIdx = 0U; SlotIdx < It->second.size(); ++SlotIdx)
                            {
                                if (It->second[SlotIdx].Requirement.MethodDef == Direct->Header->Def)
                                {
                                    Desc.Target = hir::HirVirtualCallTarget{Receiver, SlotIdx, StaticRecvType};
                                    EmittedVirtual = true;
                                    break;
                                }
                            }
                        }
                    }
                }
                else if (hir::hasTypeFlag(RecvTypeInfo.Flags, hir::TypeFlags::IsClass))
                {
                    if (const auto* VTable = Session.layoutTable().findClassVTable(StaticRecvType))
                    {
                        for (std::uint32_t SlotIdx = 0U; SlotIdx < VTable->MethodSlots.size(); ++SlotIdx)
                        {
                            if (VTable->MethodSlots[SlotIdx].MethodDef == Direct->Header->Def)
                            {
                                Desc.Target = hir::HirVirtualCallTarget{Receiver, SlotIdx, std::nullopt};
                                EmittedVirtual = true;
                                break;
                            }
                        }
                    }
                }
            }
            if (!EmittedVirtual)
            {
                Desc.Target = hir::HirDirectCallTarget{Direct->Header->Def, nullptr, Receiver};
            }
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
            const SemDeclHeader* DefaultHeader = Direct->Header;
            const SemFunctionDetail* DefaultDetail = Direct->Detail;
            if (Direct->Header->Kind == SemDeclKind::Method && Direct->Header->OwnerDef.valid())
            {
                if (const auto OwnerType = Session.typeTable().findNominal(Direct->Header->OwnerDef))
                {
                    if (const auto* Hier = Session.findNominalHierarchy(*OwnerType))
                    {
                        for (std::size_t S = 0U; S < Hier->MethodSlots.size() && S < Hier->VirtualIntroDecls.size(); ++S)
                        {
                            if (Hier->MethodSlots[S].MethodDef == Direct->Header->Def && Hier->VirtualIntroDecls[S].MethodDef != Direct->Header->Def)
                            {
                                if (const auto* IntroHdr = Session.findLoadedDeclHeader(Hier->VirtualIntroDecls[S].MethodDef))
                                {
                                    if (const auto* IntroFn = Session.findFunctionDetail(Hier->VirtualIntroDecls[S].MethodDef))
                                    {
                                        DefaultHeader = IntroHdr;
                                        DefaultDetail = IntroFn;
                                    }
                                }
                                break;
                            }
                        }
                    }
                }
            }
            for (std::size_t P = 0; P < ParamMap.size(); ++P)
            {
                if (ParamMap[P] == DirectCallPlan::UseDefault)
                {
                    INK_RETURN_IF(!ensureDefaultChecked(*DefaultHeader, *DefaultDetail, P), false);
                    // Definition-site lints belong to ensureDefaultChecked. Rebuild
                    // only this operand with fresh caller slots and the same effects.
                    const LintSnapshotGuard Replay(Session.lintScopes(), Session.context().lintRegistry().allActiveBitsMask());
                    const auto* Value = evaluateDefaultArgument(*DefaultHeader, DefaultDetail->Signature.Params[P]);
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
