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
#include "ink/sema/expand/quote_splice_engine.h"
#include "ink/sema/generics/pack_expander.h"
#include "ink/sema/generics/template_instantiator.h"
#include "ink/sema/query/query_engine.h"
#include "ink/sema/reflect/comptime_reflect_builder.h"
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
        std::vector<frontend::ast::Argument> ExpandedCallArgs;
        std::vector<CheckedExprResult> PrecheckedCallArgs;
        std::vector<bool> IsPrecheckedCallArg;
        const bool HasPackCallArg = std::ranges::any_of(CallArgs, [](const frontend::ast::Argument& A)
                                                        {
                                                            return A.IsPackExpansion;
                                                        });
        if (HasPackCallArg)
        {
            INK_RETURN_IF(!expandPackArguments(CallArgs, CurrentScope, ExpandedCallArgs, PrecheckedCallArgs, IsPrecheckedCallArg), Err);
            CallArgs = ExpandedCallArgs;
        }
        if (TypeArgs.size() != Form.TypeArity || CallArgs.size() != Form.Arity || (!Form.AllowLabels && ((!TypeArgs.empty() && TypeArgs.front().Label) || CallArgs.front().Label)))
        {
            if (Form.Kind == WellKnownItemKind::TypeOfSpecialForm)
            {
                return errorExpr<core::DiagnosticKind::SemaInvalidTypeofOperand>(Span, "typeof requires a single unlabeled expression argument");
            }
            return errorExpr<core::DiagnosticKind::SemaInvalidCastForm>(Span, std::string(Name), "<arguments>");
        }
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
            const auto Scope = Builder.beginFunction({.Signature = {.ReturnType = Table.builtinVoid()}, .IsComptimeOnly = Active->IsComptimeOnly, .Source = Active->Source, .Span = Arg.Span}, Active->Coroutine);
            ConstProgress Progress{.TypeOnly = true};
            ActiveFuncState State{.OwnerDef = Active->OwnerDef, .InstanceKey = Active->InstanceKey, .OwnerModule = Active->OwnerModule, .ExtensionDefinitionModule = Active->ExtensionDefinitionModule, .Source = Active->Source, .CurrentHygiene = Active->CurrentHygiene, .CurrentCallSiteHygiene = Active->CurrentCallSiteHygiene, .ReturnType = Active->ReturnType, .Coroutine = Active->Coroutine, .ReceiverSlot = Active->ReceiverSlot, .ReceiverType = Active->ReceiverType, .DefaultCaptures = Active->DefaultCaptures, .ClosureEnvSlot = Active->ClosureEnvSlot, .ClosureEnvType = Active->ClosureEnvType, .ClosureFields = Active->ClosureFields, .ClosureSelfCaptureIndex = Active->ClosureSelfCaptureIndex, .ClosureCaptureFieldByDef = Active->ClosureCaptureFieldByDef, .IsSpeculative = true, .IsComptimeOnly = Active->IsComptimeOnly, .IsExpansionConstant = Active->IsExpansionConstant, .ExpansionConstantContext = Active->ExpansionConstantContext, .InDeferBody = Active->InDeferBody, .LocalSlotsByDef = Active->LocalSlotsByDef, .ForwardParamModes = Active->ForwardParamModes, .AllocatedParamSlots = Active->AllocatedParamSlots, .AllocatedParamTypes = Active->AllocatedParamTypes, .AllocatedParamForwardModes = Active->AllocatedParamForwardModes, .ValuePacks = Active->ValuePacks, .ControlDepth = Active->ControlDepth, .ComptimeLocals = Active->ComptimeLocals, .CurrentCleanup = Scope, .Builder = &Builder, .Progress = &Progress};
            hir::TypeId Type;
            {
                const ScopedValue Guard(Active, &State);
                auto Operand = (HasPackCallArg && !IsPrecheckedCallArg.empty() && IsPrecheckedCallArg.front()) ? std::move(PrecheckedCallArgs.front()) : checkExpr(Arg.Value, CurrentScope);
                INK_RETURN_IF(Operand.isError(), Err);
                INK_RETURN_IF(!Operand.overloads().empty(), errorExpr<core::DiagnosticKind::SemaInvalidTypeofOperand>(Arg.Span, "unresolved overload set"));
                Operand = landUntypedToDefault(std::move(Operand), Arg.Span);
                INK_RETURN_IF(Operand.isError(), Err);
                Type = Operand.Type;
            }
            INK_RETURN_IF(!Table.contains(Type), errorExpr<core::DiagnosticKind::SemaInvalidTypeofOperand>(Arg.Span, "no static type"));
            return buildConstantRvalue(Session.constValPool().intern(ComptimeValue::makeMetaType(Table.builtinMetaType(), Type)), Span);
        }
        const auto ResolveMetaTypeOperand = [&](const frontend::ast::Argument& OperandArg, bool NeedHirExpr) -> std::pair<std::optional<hir::TypeId>, const hir::HirExpr*>
        {
            // Check whether argument is a runtime/comptime MetaType value expression first
            // (e.g. `comptime func f(t: type)`, `ty.resolvedType.value()`, `typeof(x)`, `s.tyField`).
            const auto IsValueExprNotTypeSyntax = [&](const frontend::ast::Expr* E) -> bool
            {
                while (E != nullptr && E->getKind() == frontend::ast::ExprKind::Paren)
                {
                    E = frontend::ast::cast<frontend::ast::ParenExpr>(E)->Inner;
                }
                INK_RETURN_IF(E == nullptr, false);
                if (E->getKind() == frontend::ast::ExprKind::Call)
                {
                    return true;
                }
                const frontend::ast::Expr* Root = E;
                while (Root != nullptr && Root->getKind() == frontend::ast::ExprKind::MemberAccess)
                {
                    Root = frontend::ast::cast<frontend::ast::MemberAccessExpr>(Root)->Base;
                    while (Root != nullptr && Root->getKind() == frontend::ast::ExprKind::Paren)
                    {
                        Root = frontend::ast::cast<frontend::ast::ParenExpr>(Root)->Inner;
                    }
                }
                INK_RETURN_IF(Root == nullptr, false);
                if (Root->getKind() == frontend::ast::ExprKind::Call)
                {
                    return true;
                }
                if (const auto* Id = frontend::ast::dynCast<frontend::ast::IdentifierExpr>(Root))
                {
                    const auto Lookup = Session.unwrapModuleLoad(Session.nameResolver().lookupUnqualified(CurrentScope, Id->Name, Active->CurrentHygiene, Session.nameResolver().scope(CurrentScope).CurrentOrder));
                    if (Lookup && Lookup->Kind == LookupOutcomeKind::DependsOnPendingExpansion)
                    {
                        Session.queryEngine().recordExpansionWait(Lookup->PendingProducers, CurrentScope, Id->Name, Active->CurrentHygiene, Active->Source, Id->getSourceRange());
                        return true;
                    }
                    if (Lookup && Lookup->Kind == LookupOutcomeKind::Decls && Lookup->Decls.size() == 1U)
                    {
                        const auto* Hdr = Session.findLoadedDeclHeader(Lookup->Decls.front());
                        if (Hdr && (Hdr->Kind == SemDeclKind::LocalVar || Hdr->Kind == SemDeclKind::Param || Hdr->Kind == SemDeclKind::GlobalVar || Hdr->Kind == SemDeclKind::StaticField))
                        {
                            return true;
                        }
                    }
                }
                return false;
            };

            std::optional<hir::TypeId> KnownType;
            const hir::HirExpr* HirNode = nullptr;
            if (IsValueExprNotTypeSyntax(OperandArg.Value))
            {
                INK_RETURN_IF(Session.queryEngine().hasPendingExpansionWait(), (std::pair<std::optional<hir::TypeId>, const hir::HirExpr*>{std::nullopt, nullptr}));
                auto CheckedArg = checkExpr(OperandArg.Value, CurrentScope, Session.typeTable().builtinMetaType(), ExprUse::TypeOperand);
                if (CheckedArg.isError() || (NeedHirExpr && !CheckedArg.expression()))
                {
                    return {std::nullopt, nullptr};
                }
                if (CheckedArg.Type != Session.typeTable().builtinMetaType())
                {
                    errorExpr<core::DiagnosticKind::SemaTypeMismatch>(OperandArg.Span, "type", formatTypeName(Session, CheckedArg.Type));
                    return {std::nullopt, nullptr};
                }
                HirNode = CheckedArg.expression();
                if (CheckedArg.ConstValue)
                {
                    KnownType = Session.constValPool().get(*CheckedArg.ConstValue).metaTypeValue();
                }
                if (NeedHirExpr || KnownType.has_value())
                {
                    return {KnownType, HirNode};
                }
            }
            const hir::TypeId Resolved = Types.resolveTypeExpr(OperandArg.Value, CurrentScope, {}, TypePositionKind::GeneralTypeExpr, Active->InstanceKey, true);
            if (!Resolved.valid() || Resolved == Err.Type)
            {
                return {std::nullopt, nullptr};
            }
            KnownType = Resolved;
            if (NeedHirExpr)
            {
                const hir::ConstValId MetaVal = Session.constValPool().intern(ComptimeValue::makeMetaType(Session.typeTable().builtinMetaType(), Resolved));
                HirNode = Active->Builder->buildConstVal(MetaVal, Session.typeTable().builtinMetaType(), hir::PlaceCategory::Rvalue, OperandArg.Span);
            }
            return {KnownType, HirNode};
        };

        if (Form.Kind == WellKnownItemKind::TypeInfoSpecialForm || Form.Kind == WellKnownItemKind::DeclShapeSpecialForm || Form.Kind == WellKnownItemKind::RuntimeTypeInfoSpecialForm)
        {
            const bool IsRuntimeHandle = Form.Kind == WellKnownItemKind::RuntimeTypeInfoSpecialForm;
            if (!IsRuntimeHandle)
            {
                INK_RETURN_IF(!Active->IsComptimeOnly, errorExpr<core::DiagnosticKind::SemaComptimeFuncCalledInRuntime>(Span, std::string(Name)));
            }
            const auto& Arg = CallArgs.front();
            const auto [KnownTargetType, TypeExprHir] = ResolveMetaTypeOperand(Arg, true);
            INK_RETURN_IF(TypeExprHir == nullptr, Err);

            if (IsRuntimeHandle)
            {
                const hir::TypeId RttiTy = Session.wellKnownNominalType(WellKnownItemKind::RuntimeTypeInfoStruct);
                INK_RETURN_IF(!RttiTy.valid(), errorExpr<core::DiagnosticKind::SemaUndefinedSymbol>(Span, "std.builtin.RuntimeTypeInfo"));
                if (!KnownTargetType.has_value())
                {
                    if (!Active->IsComptimeOnly)
                    {
                        return errorExpr<core::DiagnosticKind::SemaRuntimeTypeInfoMissingReflect>(Arg.Span, "<dynamic type>");
                    }
                    CheckedExprResult Out;
                    Out.Type = RttiTy;
                    Out.Payload = Active->Builder->buildComptimeTypeQuery(hir::ComptimeTypeQueryKind::RuntimeTypeInfo, TypeExprHir, RttiTy, Active->OwnerModule.Index, std::nullopt, Span);
                    return Out;
                }
                if (!Session.typeHasReflectMetadata(*KnownTargetType))
                {
                    return errorExpr<core::DiagnosticKind::SemaRuntimeTypeInfoMissingReflect>(Span, formatTypeName(Session, *KnownTargetType));
                }
                CheckedExprResult Out;
                Out.Type = RttiTy;
                Out.Payload = Active->Builder->buildComptimeTypeQuery(hir::ComptimeTypeQueryKind::RuntimeTypeInfo, TypeExprHir, RttiTy, Active->OwnerModule.Index, std::nullopt, Span);
                Out.ConstValue = Session.constValPool().intern(ComptimeValue::makeRuntimeTypeInfo(RttiTy, *KnownTargetType));
                return Out;
            }

            const WellKnownItemKind ResultKind = Form.Kind == WellKnownItemKind::TypeInfoSpecialForm ? WellKnownItemKind::TypeInfoStruct : WellKnownItemKind::TypeDeclInfoStruct;
            const hir::TypeId ResultTy = Session.wellKnownNominalType(ResultKind);
            INK_RETURN_IF(!ResultTy.valid(), errorExpr<core::DiagnosticKind::SemaUndefinedSymbol>(Span, Form.Kind == WellKnownItemKind::TypeInfoSpecialForm ? "std.builtin.TypeInfo" : "std.builtin.TypeDeclInfo"));
            const auto QueryKind = Form.Kind == WellKnownItemKind::TypeInfoSpecialForm ? hir::ComptimeTypeQueryKind::TypeInfo : hir::ComptimeTypeQueryKind::DeclShape;
            CheckedExprResult Out;
            Out.Type = ResultTy;
            Out.Payload = Active->Builder->buildComptimeTypeQuery(QueryKind, TypeExprHir, ResultTy, Active->OwnerModule.Index, std::nullopt, Span);
            return Out;
        }
        if (Form.Kind == WellKnownItemKind::RuntimeTypeOfSpecialForm || Form.Kind == WellKnownItemKind::RuntimeSizeOfSpecialForm || Form.Kind == WellKnownItemKind::RuntimeAlignOfSpecialForm)
        {
            INK_RETURN_IF(Active->IsComptimeOnly, errorExpr<core::DiagnosticKind::SemaRuntimeReflectInComptime>(Span, std::string(Name)));
            auto Operand = checkExpr(CallArgs.front().Value, CurrentScope, std::nullopt, ExprUse::Value);
            INK_RETURN_IF(Operand.isError() || !Operand.expression(), Err);
            const auto& OpInfo = Session.typeTable().get(Operand.Type);
            bool IsPolymorphic = false;
            if (hir::hasTypeFlag(OpInfo.Flags, hir::TypeFlags::IsClass | hir::TypeFlags::IsInterface))
            {
                IsPolymorphic = true;
            }
            else if (OpInfo.Kind == hir::SemTypeKind::Pointer || OpInfo.Kind == hir::SemTypeKind::Reference)
            {
                const auto& InnerInfo = Session.typeTable().get(OpInfo.ElementType);
                IsPolymorphic = hir::hasTypeFlag(InnerInfo.Flags, hir::TypeFlags::IsClass | hir::TypeFlags::IsInterface);
            }
            if (!IsPolymorphic)
            {
                return errorExpr<core::DiagnosticKind::SemaDynamicReflectNonPolymorphic>(Span, std::string(Name), formatTypeName(Session, Operand.Type));
            }
            if (Form.Kind == WellKnownItemKind::RuntimeTypeOfSpecialForm)
            {
                const auto OptDef = Session.wellKnownItems().tryGet(WellKnownItemKind::OptionalType);
                const hir::TypeId RttiTy = Session.wellKnownNominalType(WellKnownItemKind::RuntimeTypeInfoStruct);
                INK_RETURN_IF(!OptDef || !RttiTy.valid(), errorExpr<core::DiagnosticKind::SemaUndefinedSymbol>(Span, "std.builtin.RuntimeTypeInfo"));
                hir::TypeId OptRttiTy;
                const std::array<hir::GenericArg, 1U> OptArgs = {hir::GenericArg::makeType(RttiTy)};
                const hir::MonomorphKey* OptKey = Session.internMonomorphKey(hir::MonomorphKey{.ParentInstance = nullptr, .TemplateDef = *OptDef, .CanonicalArgs = OptArgs});
                if (Instantiator != nullptr)
                {
                    auto Inst = Instantiator->instantiateNominalType(*OptDef, *OptKey, Active->OwnerModule, Active->Source, Span, false);
                    INK_RETURN_IF(!Inst.has_value(), Err);
                    OptRttiTy = *Inst;
                }
                else
                {
                    OptRttiTy = Session.typeTable().findNominal(*OptDef, OptKey).value_or(Session.typeTable().internNominalInstance(*OptDef, *OptKey, hir::TypeFlags::None));
                }
                CheckedExprResult Out;
                Out.Type = OptRttiTy;
                Out.Payload = Active->Builder->buildDynamicReflectQuery(hir::DynamicReflectQueryKind::TypeOf, Operand.expression(), OptRttiTy, Span);
                return Out;
            }
            const hir::TypeId USizeTy = Session.typeTable().builtinSizeInt(hir::Signedness::Unsigned);
            const auto DKind = Form.Kind == WellKnownItemKind::RuntimeSizeOfSpecialForm ? hir::DynamicReflectQueryKind::SizeOf : hir::DynamicReflectQueryKind::AlignOf;
            CheckedExprResult Out;
            Out.Type = USizeTy;
            Out.Payload = Active->Builder->buildDynamicReflectQuery(DKind, Operand.expression(), USizeTy, Span);
            return Out;
        }
        if (Form.Kind == WellKnownItemKind::PackLenSpecialForm)
        {
            const auto* ArgId = frontend::ast::dynCast<frontend::ast::IdentifierExpr>(CallArgs.front().Value);
            INK_RETURN_IF(ArgId == nullptr, errorExpr<core::DiagnosticKind::SemaPackExpansionWithoutPack>(CallArgs.front().Span));
            std::optional<std::size_t> PackLen;
            if (const auto VIt = Active->ValuePacks.find(ArgId->Name); VIt != Active->ValuePacks.end())
            {
                PackLen = VIt->second.Elements.size();
            }
            else
            {
                for (ScopeId Cur = CurrentScope; Cur.valid(); Cur = Session.nameResolver().scope(Cur).Parent)
                {
                    const auto& Bound = Session.nameResolver().scope(Cur).BoundTemplateArgs;
                    if (const auto It = Bound.find(ArgId->Name); It != Bound.end() && It->second.isPack())
                    {
                        PackLen = It->second.packElements().size();
                        break;
                    }
                }
            }
            INK_RETURN_IF(!PackLen.has_value(), errorExpr<core::DiagnosticKind::SemaPackExpansionWithoutPack>(CallArgs.front().Span));
            const hir::TypeId SizeTy = Session.typeTable().builtinSizeInt(hir::Signedness::Unsigned);
            const auto Bits = core::IntegerBits::fromUnsigned(static_cast<std::uint32_t>(Session.target().pointerWidth()), *PackLen);
            INK_RETURN_IF(!Bits.has_value(), Err);
            return buildConstantRvalue(Session.constValPool().intern(ComptimeValue::makeUnsignedInt(SizeTy, *Bits)), Span);
        }
        if (Form.Kind == WellKnownItemKind::AllocBufferFunc || Form.Kind == WellKnownItemKind::FreeBufferFunc)
        {
            return checkBufferCall(Form, TypeArgs.front(), CallArgs.front(), CurrentScope, Span);
        }
        if (Form.Kind == WellKnownItemKind::CompileErrorSpecialForm || Form.Kind == WellKnownItemKind::CompileWarningSpecialForm)
        {
            const bool IsWarning = Form.Kind == WellKnownItemKind::CompileWarningSpecialForm;
            if (CallArgs.front().Label && CallArgs.front().Label->identifier() != core::NamePool::instance().intern("msg"))
            {
                return errorExpr<core::DiagnosticKind::SemaInvalidCastForm>(Span, std::string(Name), "<arguments>");
            }
            const auto StrTy = Session.typeTable().builtinString();
            const auto VoidTy = Session.typeTable().builtinVoid();
            if (Active->IsComptimeOnly)
            {
                auto Msg = finalizeUntypedOrConvert(checkExpr(CallArgs.front().Value, CurrentScope, StrTy, ExprUse::Argument), StrTy, CallArgs.front().Span);
                INK_RETURN_IF(Msg.isError() || !Msg.expression(), Err);
                CheckedExprResult Out;
                Out.Type = VoidTy;
                Out.IsDivergent = !IsWarning;
                Out.Payload = Active->Builder->buildCompileDiag(IsWarning, Msg.expression(), Span);
                return Out;
            }
            const auto MsgVal = evalConstantExpr(CallArgs.front().Value, StrTy, CurrentScope, Active->Source, true);
            INK_RETURN_IF(!MsgVal, Err);
            const std::string MsgText = Session.constValPool().get(*MsgVal).stringValue();
            if (IsWarning)
            {
                Session.diagEmitter().emitWarning<core::DiagnosticKind::SemaUserCompileWarning>(Active->Source, Span, {}, MsgText);
                return buildConstantRvalue(Session.constValPool().intern(ComptimeValue::makeVoid(VoidTy)), Span);
            }
            Session.diagEmitter().reportError<core::DiagnosticKind::SemaUserCompileError>(Active->Source, Span, MsgText);
            CheckedExprResult Out;
            Out.Type = VoidTy;
            Out.IsDivergent = true;
            Out.Payload = Active->Builder->buildTrap(hir::HirTrapKind::Unreachable, VoidTy, Span);
            return Out;
        }
        if (Form.Kind == WellKnownItemKind::ReadFileFunc || Form.Kind == WellKnownItemKind::ReadFileBytesFunc)
        {
            INK_RETURN_IF(!Active->IsComptimeOnly, errorExpr<core::DiagnosticKind::SemaComptimeFuncCalledInRuntime>(Span, std::string(Name)));
            if (CallArgs.front().Label && CallArgs.front().Label->identifier() != core::NamePool::instance().intern("path"))
            {
                return errorExpr<core::DiagnosticKind::SemaInvalidCastForm>(Span, std::string(Name), "<arguments>");
            }
            const auto StrTy = Session.typeTable().builtinString();
            auto PathArg = finalizeUntypedOrConvert(checkExpr(CallArgs.front().Value, CurrentScope, StrTy, ExprUse::Argument), StrTy, CallArgs.front().Span);
            INK_RETURN_IF(PathArg.isError() || !PathArg.expression(), Err);
            const hir::TypeId ElemTy = Form.Kind == WellKnownItemKind::ReadFileFunc ? StrTy : Session.typeTable().internSlice(Session.typeTable().builtinInt(8U, hir::Signedness::Unsigned), hir::Qualifier::Const);
            hir::TypeId ResultTy = ElemTy;
            if (const auto OptDef = Session.wellKnownItems().tryGet(WellKnownItemKind::OptionalType))
            {
                if (const auto* OptHdr = Session.findLoadedDeclHeader(*OptDef))
                {
                    if (!OptHdr->IsTemplate)
                    {
                        ResultTy = Session.typeTable().internNominal(*OptDef, hir::TypeFlags::None);
                    }
                    else if (Instantiator != nullptr)
                    {
                        const std::array<hir::GenericArg, 1U> OptArgs = {hir::GenericArg::makeType(ElemTy)};
                        const hir::MonomorphKey* OptKey = Session.internMonomorphKey(hir::MonomorphKey{.ParentInstance = nullptr, .TemplateDef = *OptDef, .CanonicalArgs = OptArgs});
                        auto Inst = Instantiator->instantiateNominalType(*OptDef, *OptKey, Active->OwnerModule, Active->Source, Span, false);
                        INK_RETURN_IF(!Inst.has_value(), Err);
                        ResultTy = *Inst;
                    }
                }
            }
            const std::array Args{PathArg.expression()};
            constexpr std::array Map{0U};
            hir::HirCallDesc Desc;
            Desc.Target = hir::HirIntrinsicCallTarget{.Kind = Form.Kind == WellKnownItemKind::ReadFileFunc ? hir::HirIntrinsicKind::ReadFile : hir::HirIntrinsicKind::ReadFileBytes, .TargetType = ElemTy};
            Desc.OrderedEvalArgs = Args;
            Desc.ParamToEvalOrderMap = Map;
            Desc.ResultType = ResultTy;
            Desc.Span = Span;
            return callResult(Desc);
        }
        const auto Protocol = protocolForForm(Form.Kind);
        if (Protocol || Form.Kind == WellKnownItemKind::IsMovableSpecialForm || Form.Kind == WellKnownItemKind::IsUnmanagedSpecialForm)
        {
            const auto [KnownType, IgnoredHir] = ResolveMetaTypeOperand(CallArgs.front(), false);
            static_cast<void>(IgnoredHir);
            INK_RETURN_IF(!KnownType.has_value() || !KnownType->valid() || *KnownType == Err.Type, Err);
            const hir::TypeId Type = *KnownType;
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
                Answer = Form.Kind == WellKnownItemKind::IsMovableSpecialForm ? hir::isMovableType(T) : hir::hasTypeFlag(T.Flags, hir::TypeFlags::IsUnmanaged);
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
            CheckedExprResult Operand = (HasPackCallArg && !IsPrecheckedCallArg.empty() && IsPrecheckedCallArg.front()) ? std::move(PrecheckedCallArgs.front()) : checkExpr(CallArgs[0].Value, CurrentScope, std::nullopt);
            INK_RETURN_IF(Operand.isError(), Err);
            INK_RETURN_IF(!Operand.expression(), errorExpr<core::DiagnosticKind::SemaMoveNonMovablePlace>(Span, "untyped expression"));
            const auto& Type = Session.typeTable().get(Operand.Type);
            INK_RETURN_IF(!hir::isMovableType(Type), errorExpr<core::DiagnosticKind::SemaMoveNonMovableType>(Span, sema::formatTypeName(Session, Operand.Type)));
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
                Operand.IsExplicitMove = true;
                return Operand;
            }
            if (Operand.expression()->kind() == hir::HirExprKind::SlotRef)
            {
                const auto* Ref = hir::cast<hir::HirSlotRefExpr>(Operand.expression());
                CheckedExprResult Out;
                Out.Type = Operand.Type;
                Out.IsExplicitMove = true;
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
            INK_RETURN_IF(Place->isUnalignedPacked(), errorExpr<core::DiagnosticKind::SemaPackedUnalignedAccessForbidden>(Span, formatTypeName(Session, Operand.Type), "moving from a packed unaligned field requires natural alignment"));
            INK_RETURN_IF(!Manual || Operand.Category != hir::PlaceCategory::MutablePlace, errorExpr<core::DiagnosticKind::SemaMoveNonMovablePlace>(Span, "a place without mutable storage"));
            CheckedExprResult Out;
            Out.Type = Operand.Type;
            Out.IsExplicitMove = true;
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
            if ((TargetInfo.Kind == hir::SemTypeKind::Nominal || TargetInfo.Kind == hir::SemTypeKind::NominalInstance) && TargetType != Operand.Type && !Operand.IsDivergent && !hir::hasTypeFlag(TargetInfo.Flags, hir::TypeFlags::IsOpaqueFfi | hir::TypeFlags::IsInterface))
            {
                // Keep exact literals until overload resolution. The protocol
                // is target-side only and never participates in implicit casts.
                const CheckedExprResult Base{.Type = TargetType};
                constexpr std::string_view Method = protocolName(ProtocolMethod::CastFrom);
                const core::Name CastMethodName = core::NamePool::instance().intern(Method);
                CandidateHosts CastHosts;
                const auto Methods = lookupMethods(Base, CastMethodName, Span, true);
                auto ExtLayers = lookupExtendMethodLayers(TargetType, hir::PlaceCategory::MutablePlace, CastMethodName, Span, true, nullptr, &CastHosts);
                std::vector<std::vector<hir::DefId>> CastLayers;
                if (!Methods.empty())
                {
                    CastLayers.push_back(Methods);
                }
                for (auto& L : ExtLayers)
                {
                    CastLayers.push_back(std::move(L));
                }
                const auto Invalid = [&]()
                {
                    Session.diagEmitter().reportError<core::DiagnosticKind::SemaIllegalCastConversion>(Active->Source, Span, formatTypeName(Session, Operand.Type), formatTypeName(Session, TargetType), Name);
                };
                const GenericCallContext CastGenCtx{.CallScope = CurrentScope, .DefaultHostInstance = TargetInfo.InstanceKey, .HostInstances = &CastHosts};
                const auto Plan = Overloads.resolveLayeredCall(Method, CastLayers, CallArgs, {&Operand, 1U}, Active->IsComptimeOnly, Active->Source, Span, true, nullptr, {}, Invalid, &CastGenCtx);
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

        const bool InGenericInst = Active->InstanceKey != nullptr;
        if (Form.Kind == WellKnownItemKind::CheckCastSpecialForm)
        {
            const auto Action = Conv.checkCheckedCast(TargetType, Operand, Active->Source, Span, InGenericInst);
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
        const auto Action = Conv.checkExplicitCast(Form, TargetType, Operand, Active->Source, Span, InGenericInst);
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
        if (Instantiator != nullptr && Out.Type.valid())
        {
            const auto& OutInfo = Session.typeTable().get(Out.Type);
            if (OutInfo.Kind == hir::SemTypeKind::NominalInstance && OutInfo.NominalDef.valid() && OutInfo.InstanceKey != nullptr && (Session.layoutTable().findNominalInfo(Out.Type) == nullptr || Session.findExpandedContainer(OutInfo.NominalDef, OutInfo.InstanceKey) == nullptr))
            {
                const auto* NomHdr = Session.findLoadedDeclHeader(OutInfo.NominalDef);
                const bool HasRealTemplate = NomHdr != nullptr && NomHdr->IsTemplate && (NomHdr->AstDecl != nullptr || Session.getSourceModule(ModuleId{NomHdr->Def.ModuleIndex}) == nullptr || Session.findTemplateSkeleton(NomHdr->Def) != nullptr);
                if (HasRealTemplate)
                {
                    (void)Instantiator->instantiateNominalType(OutInfo.NominalDef, *OutInfo.InstanceKey, Active->OwnerModule, Active->Source, Desc.Span, Session.diagEmitter().inSfinaeTrap());
                }
            }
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

    const hir::HirExpr* TypeChecker::evaluateDefaultArgument(const SemDeclHeader& Header, const SemParamDetail& Param, const hir::HirExpr* Environment)
    {
        const ScopedValue NoSuspend(Active->Coroutine, std::optional<hir::HirCoroutineInfo>{});
        const auto Span = Param.DefaultAst->getSourceRange();
        const ScopedSourceAndModule SourceGuard(*Active, Header.Origin.Source, ModuleId{Header.Def.ModuleIndex}, registerDeclOrigin(Header));

        const hir::SemType& ParamTypeInfo = Session.typeTable().get(Param.Type);
        const hir::TypeId ExpectedType = ParamTypeInfo.Kind == hir::SemTypeKind::Reference ? ParamTypeInfo.ElementType : Param.Type;
        std::vector<const hir::HirExpr*> Fields;
        if (Header.Kind == SemDeclKind::Closure && Environment)
        {
            auto* Base = Environment;
            if (const auto* Ref = hir::dynCast<hir::HirBindRefExpr>(Base))
            {
                Base = Ref->TargetPlace;
            }
            if (const auto* Temporary = hir::dynCast<hir::HirStmtExpr>(Base))
            {
                Base = Temporary->ResultExpr;
            }
            const auto& Type = Session.typeTable().get(Base->type());
            for (const auto& Field : Type.ClosureCaptures)
            {
                Fields.push_back(Active->Builder->buildFieldAccess(Base, static_cast<std::uint32_t>(Fields.size()), Field.FieldType, hir::PlaceCategory::ConstPlace, hir::PackedAccess::Aligned, Span));
            }
        }
        const ScopedValue Captures(Active->DefaultCaptures, DefaultCaptureContext{Param.DefinitionScope, Fields});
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

    bool TypeChecker::ensureDefaultChecked(const SemDeclHeader& Header, const SemFunctionDetail& Detail, std::size_t Index, const hir::HirExpr* Environment)
    {
        const SemParamDetail& Param = Detail.Signature.Params[Index];
        if (!Param.DefaultAst || !Param.DefinitionScope.valid() || !Param.Type.valid() || Param.Type == Session.typeTable().builtinError())
        {
            Session.recordCheckedDefaultArg(Header.Def, Index, nullptr);
            return false;
        }

        const auto Evaluate = [&]()
        {
            const hir::HirExpr* DraftEnvironment = nullptr;
            if (Header.Kind == SemDeclKind::Closure && Environment)
            {
                const auto& EnvTy = Session.typeTable().get(Environment->type());
                const auto Type = EnvTy.Kind == hir::SemTypeKind::Reference ? EnvTy.ElementType : Environment->type();
                const auto Slot = Active->Builder->allocateSlot({.Kind = hir::LocalSlotKind::ClosureEnv, .Type = Type, .Mutability = hir::Qualifier::Const, .Span = Header.Origin.Span, .DeclarationScope = Active->CurrentCleanup});
                DraftEnvironment = Active->Builder->buildSlotRef(Slot, Type, hir::PlaceCategory::ConstPlace, Header.Origin.Span);
            }
            return evaluateDefaultArgument(Header, Param, DraftEnvironment);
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
        const bool HasSpliceOrDynArg = std::ranges::any_of(Expr.Args, [](const frontend::ast::Argument& Arg)
                                                           {
                                                               return (Arg.IsPackExpansion && Arg.Value != nullptr && Arg.Value->getKind() == frontend::ast::ExprKind::Splice) || (Arg.Label.has_value() && Arg.Label->isDynamicIdent());
                                                           });
        if (HasSpliceOrDynArg)
        {
            std::vector<frontend::ast::Argument> ExpandedArgs;
            ExpandedArgs.reserve(Expr.Args.size());
            for (const frontend::ast::Argument& Arg : Expr.Args)
            {
                if (Arg.IsPackExpansion && Arg.Value != nullptr && Arg.Value->getKind() == frontend::ast::ExprKind::Splice)
                {
                    const auto* Splice = frontend::ast::cast<frontend::ast::SpliceExpr>(Arg.Value);
                    std::vector<const frontend::ast::Expr*> Spliced;
                    INK_RETURN_IF(!expandExprSpliceSequence(*Splice, CurrentScope, Arg.Span, Spliced), Err);
                    for (const frontend::ast::Expr* SplicedExpr : Spliced)
                    {
                        ExpandedArgs.push_back(frontend::ast::Argument{std::nullopt, SplicedExpr, false, frontend::tokenizer::Token::InvalidPrePruneOrdinal, Arg.Span});
                    }
                    continue;
                }
                frontend::ast::Argument Copy = Arg;
                if (Copy.Label.has_value() && Copy.Label->isDynamicIdent() && Copy.Label->dynamicIdent() != nullptr)
                {
                    const auto Res = resolveDynamicIdent(*Copy.Label->dynamicIdent(), false, CurrentScope);
                    INK_RETURN_IF(!Res, Err);
                    Copy.Label = frontend::ast::DeclName::makeIdentifier(Res->Name, Copy.Label->Span);
                }
                ExpandedArgs.push_back(Copy);
            }
            const auto* SynthCall = Session.syntheticAstContext().make<frontend::ast::CallExpr>(Expr.Callee, Session.syntheticAstContext().copySpan(ExpandedArgs), Expr.IsOptional, Expr.getSourceRange());
            return checkCallExpr(*SynthCall, CurrentScope, std::move(BoundCallee), ExpectedType);
        }
        // Direct call to @wrap original implementation: $(wrap.original)(args...).
        if (!BoundCallee)
        {
            const frontend::ast::Expr* Peeled = Expr.Callee;
            while (const auto* Paren = frontend::ast::dynCast<frontend::ast::ParenExpr>(Peeled))
            {
                Peeled = Paren->Inner;
            }
            if (const auto* SpliceCallee = frontend::ast::dynCast<frontend::ast::SpliceExpr>(Peeled))
            {
                if (const auto CalleeVal = resolveSpliceConstant(*SpliceCallee, CurrentScope); CalleeVal && CalleeVal->Kind == ComptimeValueKind::CodeFragment)
                {
                    if (const CodeFragmentRecord* Frag = QuoteSpliceEngine(Session).getFragment(CodeFragmentId{CalleeVal->BlobOrFragmentId}); Frag != nullptr && Frag->SpecialKind == SpecialFragmentKind::WrapOriginal)
                    {
                        return checkWrapDirectCallExpr(*Frag, Expr, CurrentScope);
                    }
                }
            }
        }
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
                std::vector<frontend::ast::Argument> Arguments;
                std::vector<CheckedExprResult> IifeArgs;
                std::vector<bool> Checked;
                INK_RETURN_IF(!expandPackArguments(Expr.Args, CurrentScope, Arguments, IifeArgs, Checked), Err);
                for (std::size_t I = 0; I < Arguments.size(); ++I)
                {
                    if (!Checked[I])
                    {
                        IifeArgs[I] = checkExpr(Arguments[I].Value, CurrentScope, std::nullopt, ExprUse::Argument);
                        INK_RETURN_IF(IifeArgs[I].isError(), Err);
                    }
                }
                auto ClosureVal = checkLambdaExpr(*Lambda, CurrentScope, ExpectedType, IifeArgs, Arguments, true);
                INK_RETURN_IF(ClosureVal.isError() || !ClosureVal.expression(), Err);
                const auto& ClosureInfo = Session.typeTable().get(ClosureVal.Type);
                const hir::DefId ClosureDef = ClosureInfo.NominalDef;
                const auto* Detail = Session.findFunctionDetail(ClosureDef, ClosureInfo.InstanceKey);
                INK_RETURN_IF(!Detail, Err);
                const hir::HirExpr* EnvArg = nullptr;
                if (Lambda->IsAsync)
                {
                    if (!isCopyConstructible(ClosureVal.Type, Expr.Callee->getSourceRange()))
                    {
                        return errorExpr<core::DiagnosticKind::SemaAsyncClosureNotCopyable>(Expr.Callee->getSourceRange(), "async lambda", "closure environment is not copyable");
                    }
                    EnvArg = initializeOwnedValue(ClosureVal, Expr.Callee->getSourceRange());
                    INK_RETURN_IF(!EnvArg, Err);
                }
                else
                {
                    const auto EnvRefType = Session.typeTable().internReference(ClosureVal.Type, hir::Qualifier::Const);
                    EnvArg = bindReference(std::move(ClosureVal), EnvRefType, ReferenceUse::Argument, Expr.Callee->getSourceRange());
                    INK_RETURN_IF(!EnvArg, Err);
                }

                const auto Span = Expr.getSourceRange();
                const GenericCallContext ClosureContext{.CallScope = CurrentScope, .DefaultHostInstance = ClosureInfo.InstanceKey};
                const auto Plan = Overloads.resolveDirectCall("<lambda>", std::span(&ClosureDef, 1U), Arguments, IifeArgs, Active->IsComptimeOnly, Active->Source, Span, true, EnvArg, {}, {}, &ClosureContext);
                INK_RETURN_IF(!Plan, Err);
                std::vector<const hir::HirExpr*> OrderedArgs;
                OrderedArgs.reserve(std::max(Plan->Arguments.size(), Plan->ParamToEvalOrderMap.size()));
                for (std::size_t I = 0U; I < Plan->Arguments.size(); ++I)
                {
                    const auto* Mat = materializeArgument(std::move(IifeArgs[I]), Plan->Arguments[I], Arguments[I].Span, Detail->Signature.CanonicalSig.Abi);
                    INK_RETURN_IF(!Mat, Err);
                    OrderedArgs.push_back(Mat);
                }
                std::vector<std::uint32_t> ParamMap = Plan->ParamToEvalOrderMap;
                for (std::size_t P = 0U; P < ParamMap.size(); ++P)
                {
                    if (ParamMap[P] == DirectCallPlan::UseDefault)
                    {
                        const auto* ClosureHdr = Session.findLoadedDeclHeader(ClosureDef);
                        INK_RETURN_IF(!ClosureHdr || !ensureDefaultChecked(*ClosureHdr, *Detail, P, EnvArg), Err);
                        const LintSnapshotGuard Replay(Session.lintScopes(), Session.context().lintRegistry().allActiveBitsMask());
                        const auto* Val = evaluateDefaultArgument(*ClosureHdr, Detail->Signature.Params[P], EnvArg);
                        INK_RETURN_IF(!Val, Err);
                        ParamMap[P] = static_cast<std::uint32_t>(OrderedArgs.size());
                        OrderedArgs.push_back(Val);
                    }
                }
                hir::HirCallDesc Desc;
                Desc.Target = hir::HirDirectCallTarget{ClosureDef, ClosureInfo.InstanceKey, EnvArg};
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
        // Handle bare generic type construction (`Wrapper(v)`, `SamePair(1, 2)`) and explicit `Wrapper[i32](v)` or `Wrapper.make(v)` / `Wrapper.make[U](v)`!
        if (Callee.GenericTypeDef.has_value() && Instantiator != nullptr)
        {
            const hir::DefId GenDef = *Callee.GenericTypeDef;
            const SemDeclHeader* GenHdr = Session.findLoadedDeclHeader(GenDef);
            const auto LoadedSkel = Session.unwrapModuleLoad(Session.getTemplateSkeleton(GenDef));
            INK_RETURN_IF(!GenHdr || !LoadedSkel || !*LoadedSkel, Err);

            // Case A: `Wrapper.make(v)` or `Wrapper.make[U](v)` or `Holder.unwrap(h)` (Target is MemberAccessExpr on GenericTypeDef).
            if (Callee.IsGenericTypeMember)
            {
                const auto* MemberTarget = frontend::ast::dynCast<frontend::ast::MemberAccessExpr>(Target);
                INK_RETURN_IF(MemberTarget == nullptr || !MemberTarget->Member.isIdentifier(), Err);
                std::vector<CallArgCandidateView> Views;
                Views.reserve(Expr.Args.size());
                for (const auto& Arg : Expr.Args)
                {
                    auto Probed = checkExpr(Arg.Value, CurrentScope, std::nullopt, ExprUse::Argument);
                    INK_RETURN_IF(Probed.isError(), Err);
                    CallArgCandidateView View;
                    if (Arg.Label && Arg.Label->isIdentifier())
                    {
                        View.Label = Arg.Label->identifier();
                    }
                    View.Type = Probed.Type;
                    View.Category = Probed.Category;
                    View.IsUntypedInt = Probed.isUntypedInt();
                    View.IsUntypedFloat = Probed.isUntypedFloat();
                    View.IsNullPtr = Probed.isNullPtr();
                    View.RawExpr = Arg.Value;
                    View.Span = Arg.Span;
                    Views.push_back(View);
                }
                auto Deduced = Instantiator->deducer().deduceOuterTypeArgs(**LoadedSkel, MemberTarget->Member.identifier(), Sub != nullptr, Sub ? Sub->Args : std::span<const frontend::ast::GenericArg>{}, Views, CurrentScope, std::nullopt, Active->Source, Span);
                INK_RETURN_IF(!Deduced.succeeded(), Err);
                const auto* Key = Instantiator->internMonomorphKey(nullptr, GenDef, Deduced.CanonicalArgs);
                const auto Inst = GenHdr->Kind == SemDeclKind::TypeAlias ? Instantiator->instantiateTypeAlias(GenDef, *Key, Active->OwnerModule, Active->Source, Span, false) : Instantiator->instantiateNominalType(GenDef, *Key, Active->OwnerModule, Active->Source, Span, false);
                INK_RETURN_IF(!Inst.has_value(), Err);
                const auto MemberName = MemberTarget->Member.identifier();
                CandidateHosts Hosts;
                CheckedExprResult SynthBase{.Type = *Inst, .Category = hir::PlaceCategory::MutablePlace};
                auto StaticCands = lookupMethods(SynthBase, MemberName, MemberTarget->Member.Span, true, nullptr, nullptr, &Hosts);
                auto InstCands = lookupInstanceMethods(SynthBase, MemberName, MemberTarget->Member.Span, nullptr, nullptr, &Hosts);
                auto Layers = lookupExtendLayers(*Inst, hir::PlaceCategory::MutablePlace, MemberName, MemberTarget->Member.Span, ExtendLookupKind::QualifiedMethod, nullptr, &Hosts);
                CheckedExprResult ResolvedCallee;
                CheckedExprResult::OverloadSet Primary = std::move(StaticCands);
                Primary.insert(Primary.end(), InstCands.begin(), InstCands.end());
                if (Primary.empty() && !Layers.empty())
                {
                    Primary = std::move(Layers.front());
                    Layers.erase(Layers.begin());
                }
                INK_RETURN_IF(Primary.empty(), errorExpr<core::DiagnosticKind::SemaMemberNotFound>(MemberTarget->Member.Span, formatTypeName(Session, *Inst), core::NamePool::instance().text(MemberName)));
                ResolvedCallee.Payload = std::move(Primary);
                ResolvedCallee.FallbackLayers = std::move(Layers);
                ResolvedCallee.CandidateHostInstances = std::move(Hosts);
                ResolvedCallee.HostInstanceKey = Session.typeTable().get(*Inst).InstanceKey;
                ResolvedCallee.QualifiedReceiverType = *Inst;
                ResolvedCallee.BypassVirtualDispatch = true;
                if (Sub != nullptr)
                {
                    ResolvedCallee.HasExplicitGenericArgs = true;
                    ResolvedCallee.ExplicitGenericArgs = Sub->Args;
                }
                return checkCallExpr(Expr, CurrentScope, std::move(ResolvedCallee), ExpectedType);
            }

            // Case B: `Wrapper[i32](v)` (Sub != nullptr) or `Wrapper(v)` / `SamePair(1, 2)` (outer deduction!).
            hir::TypeId InstType;
            if (Sub != nullptr)
            {
                auto Deduced = Instantiator->deducer().deduceExplicitOnly(**LoadedSkel, Sub->Args, CurrentScope, false, Active->Source, Span);
                INK_RETURN_IF(!Deduced.succeeded(), Err);
                const auto* Key = Instantiator->internMonomorphKey(nullptr, GenDef, Deduced.CanonicalArgs);
                const auto Inst = GenHdr->Kind == SemDeclKind::TypeAlias ? Instantiator->instantiateTypeAlias(GenDef, *Key, Active->OwnerModule, Active->Source, Span, false) : Instantiator->instantiateNominalType(GenDef, *Key, Active->OwnerModule, Active->Source, Span, false);
                INK_RETURN_IF(!Inst.has_value(), Err);
                InstType = *Inst;
            }
            else
            {
                std::vector<CallArgCandidateView> Views;
                Views.reserve(Expr.Args.size());
                for (const auto& Arg : Expr.Args)
                {
                    auto Probed = checkExpr(Arg.Value, CurrentScope, std::nullopt, ExprUse::Argument);
                    INK_RETURN_IF(Probed.isError(), Err);
                    CallArgCandidateView View;
                    if (Arg.Label && Arg.Label->isIdentifier())
                    {
                        View.Label = Arg.Label->identifier();
                    }
                    View.Type = Probed.Type;
                    View.Category = Probed.Category;
                    View.IsUntypedInt = Probed.isUntypedInt();
                    View.IsUntypedFloat = Probed.isUntypedFloat();
                    View.IsNullPtr = Probed.isNullPtr();
                    View.RawExpr = Arg.Value;
                    View.Span = Arg.Span;
                    Views.push_back(View);
                }
                auto Deduced = Instantiator->deducer().deduceOuterTypeArgs(**LoadedSkel, core::NAME_None, false, {}, Views, CurrentScope, std::nullopt, Active->Source, Span);
                INK_RETURN_IF(!Deduced.succeeded(), Err);
                const auto* Key = Instantiator->internMonomorphKey(nullptr, GenDef, Deduced.CanonicalArgs);
                const auto Inst = GenHdr->Kind == SemDeclKind::TypeAlias ? Instantiator->instantiateTypeAlias(GenDef, *Key, Active->OwnerModule, Active->Source, Span, false) : Instantiator->instantiateNominalType(GenDef, *Key, Active->OwnerModule, Active->Source, Span, false);
                INK_RETURN_IF(!Inst.has_value(), Err);
                InstType = *Inst;
            }
            return checkAggregateConstruction(InstType, Expr.Args, CurrentScope, Span);
        }
        const auto* MemberTarget = frontend::ast::dynCast<frontend::ast::MemberAccessExpr>(Target);
        auto NotifyCommittedMember = [&](const CheckedExprResult& CallOut, const hir::HirCallDesc* CallDesc = nullptr)
        {
            if (MemberObserver == nullptr || MemberTarget == nullptr || CallOut.isError() || Session.diagEmitter().inSfinaeTrap())
            {
                return;
            }
            const core::Name MemberName = MemberTarget->Member.isIdentifier() ? MemberTarget->Member.identifier() : core::NAME_None;
            const hir::MonomorphKey* HostInst = Callee.HostInstanceKey;
            CheckedExprResult RecvVal;
            if (Callee.Receiver != nullptr)
            {
                RecvVal.Type = Callee.Receiver->type();
                RecvVal.Category = Callee.Receiver->category();
                RecvVal.Payload = Callee.Receiver;
            }
            else if (Callee.QualifiedReceiverType.valid())
            {
                RecvVal.Type = Callee.QualifiedReceiverType;
            }
            else
            {
                RecvVal = Callee;
            }
            std::optional<hir::DefId> TargetDef;
            std::optional<hir::HirIntrinsicKind> Intrinsic;
            DirectCallPlan SynthesizedPlan;
            const DirectCallPlan* PlanPtr = nullptr;
            if (CallDesc != nullptr)
            {
                if (const auto* Direct = std::get_if<hir::HirDirectCallTarget>(&CallDesc->Target))
                {
                    TargetDef = Direct->Callee;
                    if (Direct->Instance != nullptr)
                    {
                        HostInst = Direct->Instance;
                    }
                    SynthesizedPlan.Header = Session.findLoadedDeclHeader(Direct->Callee);
                    SynthesizedPlan.Detail = Session.findFunctionDetail(Direct->Callee, Direct->Instance);
                    SynthesizedPlan.ProbedReturnType = CallDesc->ResultType;
                    PlanPtr = &SynthesizedPlan;
                }
                else if (const auto* Intr = std::get_if<hir::HirIntrinsicCallTarget>(&CallDesc->Target))
                {
                    Intrinsic = Intr->Kind;
                    if (Intr->DirectCallee.valid())
                    {
                        TargetDef = Intr->DirectCallee;
                    }
                    if (Intr->CalleeInstance != nullptr)
                    {
                        HostInst = Intr->CalleeInstance;
                    }
                }
            }
            else if (CallOut.expression() != nullptr && CallOut.expression()->kind() == hir::HirExprKind::Call)
            {
                const auto* CallExprNode = hir::cast<hir::HirCallExpr>(CallOut.expression());
                if (const auto* Direct = CallExprNode->directTarget())
                {
                    TargetDef = Direct->Callee;
                    if (Direct->Instance != nullptr)
                    {
                        HostInst = Direct->Instance;
                    }
                    SynthesizedPlan.Header = Session.findLoadedDeclHeader(Direct->Callee);
                    SynthesizedPlan.Detail = Session.findFunctionDetail(Direct->Callee, Direct->Instance);
                    SynthesizedPlan.ProbedReturnType = CallExprNode->type();
                    PlanPtr = &SynthesizedPlan;
                }
                else if (const auto* Intr = CallExprNode->intrinsicTarget())
                {
                    Intrinsic = Intr->Kind;
                    if (Intr->DirectCallee.valid())
                    {
                        TargetDef = Intr->DirectCallee;
                    }
                    if (Intr->CalleeInstance != nullptr)
                    {
                        HostInst = Intr->CalleeInstance;
                    }
                }
            }
            MemberObserver->onCommittedAccess(Session, Active->Source, *MemberTarget, MemberName, HostInst, RecvVal, RecvVal, TargetDef, PlanPtr, Intrinsic);
        };
        if (const auto* Method = std::get_if<CheckedExprResult::PointerMethod>(&Callee.Payload))
        {
            INK_RETURN_IF(Sub, errorExpr<core::DiagnosticKind::SemaNoMatchingOverload>(Span, "pointer method", "unexpected type arguments"));
            auto PtrOut = checkPointerMethod(Callee, *Method, Expr, CurrentScope);
            NotifyCommittedMember(PtrOut);
            return PtrOut;
        }
        // Only the member selection denotes a pending explicit destructor.
        // Its completed call also carries ExplicitDeinit, but produces void.
        if (MemberTarget && Callee.expression() && Callee.expression()->kind() == hir::HirExprKind::ExplicitDeinit)
        {
            INK_RETURN_IF(Sub || !Expr.Args.empty(), errorExpr<core::DiagnosticKind::SemaNoMatchingOverload>(Span, protocolName(ProtocolMethod::Deinit), "explicit destruction takes no arguments"));
            NotifyCommittedMember(Callee);
            return Callee;
        }
        if (Callee.ConstValue && Callee.Type == Session.typeTable().builtinMetaType())
        {
            return checkAggregateConstruction(Session.constValPool().get(*Callee.ConstValue).metaTypeValue(), Expr.Args, CurrentScope, Span);
        }
        if (Callee.overloads().size() == 1U)
        {
            const auto Method = Callee.overloads().front();
            const auto* MethodHdr = Session.findLoadedDeclHeader(Method);
            if (MethodHdr && (!MethodHdr->IsTemplate || MethodHdr->IsSynthesized) && Callee.Receiver && Session.wellKnownItems().identify(Session.typeTable().get(Callee.Receiver->type()).NominalDef) == WellKnownItemKind::OptionalType)
            {
                const auto* Key = Session.typeTable().get(Callee.Receiver->type()).InstanceKey;
                if (Key && Session.findFunctionDetail(Method, Key) == nullptr)
                {
                    static_cast<void>(Types.resolveFuncSignature(Method, Key));
                }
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
                    enqueueIfInstantiated(Method, Key, Span);
                    auto Out = callResult(Call);
                    NotifyCommittedMember(Out, &Call);
                    return Out;
                }
            }
            if (const auto Kind = Session.wellKnownItems().identify(Callee.overloads().front()))
            {
                if (*Kind == WellKnownItemKind::IsDebugBuildFunc)
                {
                    INK_RETURN_IF(Sub || !Expr.Args.empty(), errorExpr<core::DiagnosticKind::SemaNoMatchingOverload>(Span, "isDebugBuild", "expected 0 arguments"));
                    const hir::TypeId BoolTy = Session.typeTable().builtinBool();
                    const hir::ConstValId ValId = Session.constValPool().intern(ComptimeValue::makeBool(BoolTy, Session.options().CurrentBuildMode == core::BuildMode::Debug));
                    return buildConstantRvalue(ValId, Span);
                }
                if (*Kind == WellKnownItemKind::SliceFromRawParts || *Kind == WellKnownItemKind::MutSliceFromRawParts)
                {
                    INK_RETURN_IF(Sub || Expr.Args.size() != 2U || !Callee.QualifiedReceiverType.valid(), errorExpr<core::DiagnosticKind::SemaNoMatchingOverload>(Span, "fromRawParts", "expected (ptr, len) arguments"));
                    const hir::TypeId SliceTy = Callee.QualifiedReceiverType;
                    const auto& SliceInfo = Session.typeTable().get(SliceTy);
                    const hir::TypeId PtrTy = Session.typeTable().internPointer(SliceInfo.ElementType, SliceInfo.IsConstQual ? hir::Qualifier::Const : hir::Qualifier::Mut);
                    const hir::TypeId USizeTy = Session.typeTable().builtinSizeInt(hir::Signedness::Unsigned);
                    // Support positional and named arguments (ptr=, len=) while preserving source evaluation order.
                    std::optional<std::uint32_t> PtrEvalIdx;
                    std::optional<std::uint32_t> LenEvalIdx;
                    bool SawNamed = false;
                    for (std::uint32_t I = 0U; I < 2U; ++I)
                    {
                        const auto& Arg = Expr.Args[I];
                        if (Arg.Label.has_value())
                        {
                            SawNamed = true;
                            const std::string_view LabelText = core::NamePool::instance().text(Arg.Label->identifier());
                            if (LabelText == "ptr")
                            {
                                INK_RETURN_IF(PtrEvalIdx.has_value(), errorExpr<core::DiagnosticKind::SemaNoMatchingOverload>(Arg.Span, "fromRawParts", "duplicate named argument 'ptr'"));
                                PtrEvalIdx = I;
                            }
                            else if (LabelText == "len")
                            {
                                INK_RETURN_IF(LenEvalIdx.has_value(), errorExpr<core::DiagnosticKind::SemaNoMatchingOverload>(Arg.Span, "fromRawParts", "duplicate named argument 'len'"));
                                LenEvalIdx = I;
                            }
                            else
                            {
                                return errorExpr<core::DiagnosticKind::SemaNoMatchingOverload>(Arg.Span, "fromRawParts", "unknown named argument (expected 'ptr' or 'len')");
                            }
                        }
                        else
                        {
                            INK_RETURN_IF(SawNamed, errorExpr<core::DiagnosticKind::SemaNoMatchingOverload>(Arg.Span, "fromRawParts", "positional argument cannot follow named argument"));
                            if (I == 0U)
                            {
                                PtrEvalIdx = I;
                            }
                            else
                            {
                                LenEvalIdx = I;
                            }
                        }
                    }
                    INK_RETURN_IF(!PtrEvalIdx.has_value() || !LenEvalIdx.has_value(), errorExpr<core::DiagnosticKind::SemaNoMatchingOverload>(Span, "fromRawParts", "expected (ptr, len) arguments"));
                    std::array<const hir::HirExpr*, 2> EvalArgs{nullptr, nullptr};
                    for (std::uint32_t I = 0U; I < 2U; ++I)
                    {
                        const hir::TypeId ExpectedTy = (I == *PtrEvalIdx) ? PtrTy : USizeTy;
                        auto Checked = finalizeUntypedOrConvert(checkExpr(Expr.Args[I].Value, CurrentScope, ExpectedTy, ExprUse::Argument), ExpectedTy, Expr.Args[I].Span);
                        INK_RETURN_IF(Checked.isError() || !Checked.expression(), Err);
                        EvalArgs[I] = Checked.expression();
                    }
                    const std::array<std::uint32_t, 2> MapArr{*PtrEvalIdx, *LenEvalIdx};
                    hir::HirCallDesc Call;
                    Call.Target = hir::HirIntrinsicCallTarget{.Kind = *Kind == WellKnownItemKind::SliceFromRawParts ? hir::HirIntrinsicKind::SliceFromRawParts : hir::HirIntrinsicKind::MutSliceFromRawParts, .TargetType = SliceInfo.ElementType};
                    Call.OrderedEvalArgs = EvalArgs;
                    Call.ParamToEvalOrderMap = MapArr;
                    Call.ResultType = SliceTy;
                    Call.Span = Span;
                    auto Out = callResult(Call);
                    NotifyCommittedMember(Out, &Call);
                    return Out;
                }
                if (*Kind == WellKnownItemKind::AsyncGeneratorNext)
                {
                    INK_RETURN_IF(Sub || !Expr.Args.empty(), errorExpr<core::DiagnosticKind::SemaNoMatchingOverload>(Span, "next", "expected no arguments"));
                    auto Out = buildGeneratorNextCall(Callee.Receiver, Span);
                    NotifyCommittedMember(Out);
                    return Out;
                }
                const auto* Form = std::ranges::find(SpecialForms, *Kind, &SpecialFormDescriptor::Kind);
                INK_RETURN_IF(Form != std::end(SpecialForms), checkSpecialFormCall(*Form, Sub ? Sub->Args : std::span<const frontend::ast::GenericArg>{}, Expr.Args, CurrentScope, Span));
            }
        }
        if (Sub != nullptr && !Callee.overloads().empty())
        {
            Callee.HasExplicitGenericArgs = true;
            Callee.ExplicitGenericArgs = Sub->Args;
        }
        else if (Sub)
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
                    if (!Callee.IsExplicitMove && !isCopyConstructible(Callee.Type, Expr.Callee->getSourceRange()))
                    {
                        return errorExpr<core::DiagnosticKind::SemaAsyncClosureNotCopyable>(Expr.Callee->getSourceRange(), "async closure", "closure environment is not copyable");
                    }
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
                const GenericCallContext ClosureContext{.CallScope = CurrentScope, .DefaultHostInstance = Info.InstanceKey};
                INK_RETURN_IF(!bindCallArguments(Call, "<closure>", std::span(&ClosureDef, 1U), Expr.Args, CurrentScope, Span, EnvArg, nullptr, std::nullopt, true, false, {}, &ClosureContext), Err);
                auto Out = callResult(Call.Desc);
                NotifyCommittedMember(Out, &Call.Desc);
                return Out;
            }
            INK_RETURN_IF(Info.Kind != hir::SemTypeKind::Function || !Info.FuncSig, errorExpr<core::DiagnosticKind::SemaExprNotCallableIndexableOrDeref>(Expr.Callee->getSourceRange(), sema::formatTypeName(Session, Callee.Type), "called"));
            Indirect = Info.FuncSig;
            if (!hir::isSingleSlotFunction(*Indirect) && Callee.expression() != nullptr)
            {
                const auto Kind = Callee.expression()->kind();
                ExplicitCalleeMove = Callee.IsExplicitMove || Kind == hir::HirExprKind::MoveSlot || Kind == hir::HirExprKind::MovePlace;
            }
            for (const auto& Arg : Expr.Args)
            {
                INK_RETURN_IF(Arg.Label, errorExpr<core::DiagnosticKind::SemaNoMatchingOverload>(Arg.Span, sema::formatTypeName(Session, Callee.Type), "indirect calls do not accept named arguments"));
            }
        }

        const auto* First = Indirect ? nullptr : Session.findLoadedDeclHeader(Callee.overloads().front());
        const auto Name = First && First->Name != core::NAME_None ? core::NamePool::instance().text(First->Name) : std::string_view("<func>");

        const GenericCallContext GenCtx{.HasExplicitGenericArgs = Callee.HasExplicitGenericArgs, .ExplicitGenericArgs = Callee.ExplicitGenericArgs, .CallScope = CurrentScope, .DefaultHostInstance = Callee.HostInstanceKey, .HostInstances = &Callee.CandidateHostInstances, .QualifiedReceiverType = Callee.QualifiedReceiverType};
        BoundCall Call;
        INK_RETURN_IF(!bindCallArguments(Call, Name, Callee.overloads(), Expr.Args, CurrentScope, Span, Indirect ? Callee.expression() : Callee.Receiver, Indirect, std::nullopt, Callee.BypassVirtualDispatch, ExplicitCalleeMove, Callee.FallbackLayers, &GenCtx), Err);
        auto Out = callResult(Call.Desc);
        NotifyCommittedMember(Out, &Call.Desc);
        return Out;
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

    ScopeId TypeChecker::createPackElementScope(ScopeId CurrentScope, std::span<const core::Name> PackNames, std::size_t E, core::SourceRange Span)
    {
        const ScopeId ElemScope = Session.nameResolver().createScope(CurrentScope, Active->OwnerModule, ScopeKind::TemplateParams);
        Session.nameResolver().scope(ElemScope).ActiveSkeleton = Session.nameResolver().scope(CurrentScope).ActiveSkeleton;
        Session.nameResolver().scope(ElemScope).ActiveSyntaxRoot = Session.nameResolver().scope(CurrentScope).ActiveSyntaxRoot;
        for (const core::Name PName : PackNames)
        {
            for (ScopeId Cur = CurrentScope; Cur.valid(); Cur = Session.nameResolver().scope(Cur).Parent)
            {
                const auto& Bound = Session.nameResolver().scope(Cur).BoundTemplateArgs;
                if (const auto It = Bound.find(PName); It != Bound.end() && It->second.isPack())
                {
                    Session.nameResolver().scope(ElemScope).BoundTemplateArgs[PName] = It->second.packElements()[E];
                    break;
                }
            }
            if (const auto VIt = Active->ValuePacks.find(PName); VIt != Active->ValuePacks.end() && E < VIt->second.Elements.size())
            {
                const auto& Elem = VIt->second.Elements[E];
                SemDeclHeader ParamHdr;
                ParamHdr.OwnerDef = Active->OwnerDef;
                ParamHdr.LexicalScope = ElemScope;
                ParamHdr.Kind = SemDeclKind::Param;
                ParamHdr.Name = PName;
                ParamHdr.Origin.Source = Active->Source;
                ParamHdr.Origin.Span = Span;
                const hir::DefId TempDef = Session.allocateDefId(Active->OwnerModule, std::move(ParamHdr));
                const hir::TypeId SlotTy = Elem.SlotType;
                SemVarDetail Var;
                Var.Type = SlotTy;
                Var.Mutability = (Session.typeTable().get(SlotTy).Kind == hir::SemTypeKind::Reference || (Elem.Mode && *Elem.Mode == hir::ForwardMode::OwnedRvalue)) ? frontend::ast::MutabilityKind::Const : frontend::ast::MutabilityKind::Var;
                Var.HasInitializer = true;
                Session.storeVarDetail(TempDef, std::move(Var));
                Session.nameResolver().scope(ElemScope).Symbols[PName].push_back(ScopeBindingEntry{.Def = TempDef, .IsValueBinding = true});
                bindPackElement(TempDef, Elem);
            }
        }
        return ElemScope;
    }

    bool TypeChecker::expandPackArguments(std::span<const frontend::ast::Argument> RawInputArgs, ScopeId CurrentScope, std::vector<frontend::ast::Argument>& ExpandedArgsStorage, std::vector<CheckedExprResult>& PrecheckedPackArgs, std::vector<bool>& IsPrecheckedPackArg)
    {
        const PackLengthMap KnownPacks = PackExpander::buildPackLengthMap(Session, CurrentScope, &Active->ValuePacks);
        for (const auto& RawArg : RawInputArgs)
        {
            if (!RawArg.IsPackExpansion)
            {
                ExpandedArgsStorage.push_back(RawArg);
                PrecheckedPackArgs.emplace_back();
                IsPrecheckedPackArg.push_back(false);
                continue;
            }
            std::vector<core::Name> PackNames;
            std::size_t PackLen = 0U;
            INK_RETURN_IF(!PackExpander(Session).collectParticipatingPacks(RawArg.Value, KnownPacks, PackNames, PackLen, Active->Source, RawArg.Span), false);
            for (std::size_t E = 0U; E < PackLen; ++E)
            {
                const ScopedExpressionExpansion Expansion(*Active, {ExpansionPointKind::PackExpansion, expressionModule(), RawArg.EllipsisTokenOrdinal, static_cast<std::uint32_t>(E)});
                const auto ElemScope = createPackElementScope(CurrentScope, PackNames, E, RawArg.Span);
                auto Checked = checkExpr(RawArg.Value, ElemScope, std::nullopt, ExprUse::Argument);
                INK_RETURN_IF(Checked.isError(), false);
                frontend::ast::Argument Flat = RawArg;
                Flat.IsPackExpansion = false;
                ExpandedArgsStorage.push_back(Flat);
                PrecheckedPackArgs.push_back(std::move(Checked));
                IsPrecheckedPackArg.push_back(true);
            }
        }
        return true;
    }

    // Constructors and ordinary calls use the same independent probe, private
    // contextual checks, winner replay and definition-site default arguments.
    bool TypeChecker::bindCallArguments(BoundCall& Call, std::string_view Name, std::span<const hir::DefId> Candidates, std::span<const frontend::ast::Argument> RawInputArgs, ScopeId CurrentScope, core::SourceRange Span, const hir::HirExpr* ReceiverOrCallee, const hir::SemFuncSig* Indirect, std::optional<CheckedExprResult> Single, bool BypassVirtualDispatch, bool ExplicitCalleeMove, std::span<const std::vector<hir::DefId>> FallbackLayers, const GenericCallContext* GenericCtx)
    {
        // Expand any pack-expanded call arguments (e.g. foo(args...), foo(forward(args)...), foo(combine(xs, ys)...))!
        std::vector<frontend::ast::Argument> ExpandedArgsStorage;
        std::vector<CheckedExprResult> PrecheckedPackArgs;
        std::vector<bool> IsPrecheckedPackArg;
        const bool HasPackArg = std::ranges::any_of(RawInputArgs, [](const frontend::ast::Argument& A)
                                                    {
                                                        return A.IsPackExpansion;
                                                    });
        if (HasPackArg)
        {
            INK_RETURN_IF(!expandPackArguments(RawInputArgs, CurrentScope, ExpandedArgsStorage, PrecheckedPackArgs, IsPrecheckedPackArg), false);
        }
        const std::span<const frontend::ast::Argument> Args = HasPackArg ? std::span<const frontend::ast::Argument>(ExpandedArgsStorage) : RawInputArgs;
        if (Indirect && (Args.size() < Indirect->Params.size() || (!Indirect->IsCVariadic && Args.size() > Indirect->Params.size())))
        {
            Session.diagEmitter().reportError<core::DiagnosticKind::SemaNoMatchingOverload>(Active->Source, Span, Name, "argument count mismatch");
            return false;
        }

        if (!Indirect)
        {
            // Early semantic diagnostics for AttrInfo.asRecord[T]() (INK-S0943) and RuntimeTypeInfo.findMethod[I](name) (INK-S0946)
            // before return-type instantiation emits generic pointer/overload errors.
            if (Candidates.size() == 1U && GenericCtx != nullptr && GenericCtx->ExplicitGenericArgs.size() == 1U && !GenericCtx->ExplicitGenericArgs[0].Label && !GenericCtx->ExplicitGenericArgs[0].IsPackExpansion && GenericCtx->ExplicitGenericArgs[0].Value != nullptr)
            {
                const auto& OnlyGenericArg = GenericCtx->ExplicitGenericArgs[0];
                const hir::DefId OnlyCand = Candidates.front();
                const bool IsAsRecordCand = Session.wellKnownItems().identify(OnlyCand) == WellKnownItemKind::AttrInfoAsRecordIntrinsic;
                const auto ReflectCandOp = IsAsRecordCand ? std::nullopt : WellKnownItems::identifyRuntimeReflectMethod(Session, OnlyCand);
                if (IsAsRecordCand)
                {
                    const hir::TypeId TargetT = Types.resolveTypeExpr(OnlyGenericArg.Value, CurrentScope, {}, TypePositionKind::GeneralTypeExpr, Active->InstanceKey, true);
                    INK_RETURN_IF(!TargetT.valid() || TargetT == Session.typeTable().builtinError(), false);
                    const auto& TInfo = Session.typeTable().get(TargetT);
                    if (TInfo.Kind == hir::SemTypeKind::Void || TInfo.Kind == hir::SemTypeKind::Reference || TInfo.Kind == hir::SemTypeKind::ComptimeInt || TInfo.Kind == hir::SemTypeKind::ComptimeFloat || TInfo.Kind == hir::SemTypeKind::UntypedNullptr)
                    {
                        Session.diagEmitter().reportError<core::DiagnosticKind::SemaAttrAsRecordInvalidType>(Active->Source, Span, formatTypeName(Session, TargetT));
                        return false;
                    }
                }
                else if (ReflectCandOp == hir::HirRuntimeReflectOpKind::TypeInfoFindMethodInInterface)
                {
                    const hir::TypeId IfaceT = Types.resolveTypeExpr(OnlyGenericArg.Value, CurrentScope, {}, TypePositionKind::GeneralTypeExpr, Active->InstanceKey, true);
                    INK_RETURN_IF(!IfaceT.valid() || IfaceT == Session.typeTable().builtinError(), false);
                    if (!hir::hasTypeFlag(Session.typeTable().get(IfaceT).Flags, hir::TypeFlags::IsInterface))
                    {
                        Session.diagEmitter().reportError<core::DiagnosticKind::SemaReflectFindMethodRequiresInterface>(Active->Source, Span, formatTypeName(Session, IfaceT));
                        return false;
                    }
                }
            }
            for (const hir::DefId CandDef : Candidates)
            {
                ensureConcreteFuncSignature(CandDef);
            }
            for (const auto& Layer : FallbackLayers)
            {
                for (const hir::DefId CandDef : Layer)
                {
                    ensureConcreteFuncSignature(CandDef);
                }
            }
        }
        // Bind the independent arguments before asking surviving candidates for
        // a consensus. No contextual lambda body is checked speculatively here.
        std::vector<CheckedExprResult> Probed(Args.size());
        std::vector<const frontend::ast::LambdaExpr*> Deferred(Args.size(), nullptr);
        bool Failed = false;
        bool HasDeferred = false;
        for (std::size_t I = 0; I < Args.size(); ++I)
        {
            if (HasPackArg && IsPrecheckedPackArg[I])
            {
                Probed[I] = std::move(PrecheckedPackArgs[I]);
            }
            else if (!(Single && I == 0U) && isLambdaWithInferredTypes(Args[I].Value))
            {
                const auto* Expr = Args[I].Value;
                while (const auto* Paren = frontend::ast::dynCast<frontend::ast::ParenExpr>(Expr))
                {
                    Expr = Paren->Inner;
                }
                Deferred[I] = frontend::ast::cast<frontend::ast::LambdaExpr>(Expr);
                HasDeferred = true;
            }
            else
            {
                Failed |= !probeArgument(Args[I], CurrentScope, Probed[I], std::move(Single));
            }
        }
        INK_RETURN_IF(Failed, false);
        std::vector<std::vector<const hir::SemFuncSig*>> Contexts;
        bool HasTemplateCand = false;
        if (HasDeferred)
        {
            Contexts.resize(Args.size());
            const auto FunctionSig = [&](hir::TypeId Type, const frontend::ast::LambdaExpr& Lambda) -> const hir::SemFuncSig*
            {
                INK_RETURN_IF(!Type.valid(), nullptr);
                const auto& PT = Session.typeTable().get(argumentValueType(Type));
                INK_RETURN_IF(PT.Kind != hir::SemTypeKind::Function || !PT.FuncSig || PT.FuncSig->Params.size() != Lambda.Params.size(), nullptr);
                for (std::size_t P = 0; P < Lambda.Params.size(); ++P)
                {
                    const auto* Normal = Lambda.Params[P].normal();
                    INK_RETURN_IF(Normal && !Normal->Type && !sameRefModifier(Normal->Modifier, Session.typeTable().get(PT.FuncSig->Params[P].Type)), nullptr);
                }
                return PT.FuncSig;
            };
            if (Indirect)
            {
                for (std::size_t I = 0; I < Indirect->Params.size(); ++I)
                {
                    if (Deferred[I])
                    {
                        if (const auto* Sig = FunctionSig(Indirect->Params[I].Type, *Deferred[I]))
                        {
                            Contexts[I].push_back(Sig);
                        }
                    }
                }
            }
            else
            {
                for (std::size_t L = 0; L <= FallbackLayers.size(); ++L)
                {
                    const auto Layer = L == 0 ? Candidates : std::span<const hir::DefId>(FallbackLayers[L - 1]);
                    bool Matched = false;
                    for (const auto Method : CandidateHosts::bind(Layer, GenericCtx ? GenericCtx->HostInstances : nullptr, GenericCtx ? GenericCtx->DefaultHostInstance : nullptr))
                    {
                        if (const auto* Header = Session.findLoadedDeclHeader(Method.MethodDef); Header && Header->IsTemplate)
                        {
                            HasTemplateCand = true;
                            continue;
                        }
                        const auto Plan = Overloads.bindContextualCandidate(Method, Args, Probed, GenericCtx, Active->IsComptimeOnly, Active->Source, Span);
                        if (!Plan)
                        {
                            continue;
                        }
                        const auto Offset = Plan->ConsumesFirstArgument ? 1U : 0U;
                        bool Viable = true;
                        for (std::size_t A = 0; A < Plan->Arguments.size(); ++A)
                        {
                            const auto I = A + Offset;
                            const auto Type = Plan->Arguments[A].ParameterType;
                            if (Deferred[I])
                            {
                                Viable = FunctionSig(Type, *Deferred[I]) != nullptr;
                            }
                            else if (Type.valid() && !isAggregateLiteral(Args[I].Value))
                            {
                                Viable = Overloads.matchArgument(Probed[I], Type, Active->Source, Args[I].Span, false).Rank != ConversionRank::Inviable;
                            }
                            if (!Viable)
                            {
                                break;
                            }
                        }
                        if (!Viable)
                        {
                            continue;
                        }
                        Matched = true;
                        for (std::size_t I = Offset; I < Args.size(); ++I)
                        {
                            if (Deferred[I])
                            {
                                Contexts[I].push_back(FunctionSig(Plan->Arguments[I - Offset].ParameterType, *Deferred[I]));
                            }
                        }
                    }
                    if (Matched || HasTemplateCand)
                    {
                        break;
                    }
                }
            }
        }
        for (std::size_t I = 0; I < Contexts.size(); ++I)
        {
            const auto* Lambda = Deferred[I];
            if (!Lambda)
            {
                continue;
            }
            const auto& MatchingParamSigs = Contexts[I];
            if (MatchingParamSigs.empty())
            {
                if (!HasTemplateCand)
                {
                    Failed |= !probeArgument(Args[I], CurrentScope, Probed[I]);
                }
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
            Probed[I] = checkExpr(Args[I].Value, CurrentScope, Session.typeTable().internFunc(ConsensusSig), ExprUse::Argument);
            Failed |= Probed[I].isError();
        }
        INK_RETURN_IF(Failed, false);
        const auto MatchLiteral = [&](std::size_t I, hir::TypeId Parameter)
        {
            return matchLiteral(Args[I], Probed[I], CurrentScope, Parameter);
        };

        GenericCallContext EffectiveGenCtx;
        if (GenericCtx != nullptr)
        {
            EffectiveGenCtx = *GenericCtx;
        }
        EffectiveGenCtx.CallScope = CurrentScope;
        EffectiveGenCtx.CheckLambda = [&](std::size_t ArgIdx, hir::TypeId ExpectedLambdaTy) -> std::optional<CheckedExprResult>
        {
            auto Res = checkExpr(Args[ArgIdx].Value, CurrentScope, ExpectedLambdaTy, ExprUse::Argument);
            if (Res.isError())
            {
                return std::nullopt;
            }
            Probed[ArgIdx] = Res;
            return Res;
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
            Direct = Overloads.resolveLayeredCall(Name, FallbackLayers, Args, Probed, Active->IsComptimeOnly, Active->Source, Span, true, ReceiverOrCallee, MatchLiteral, {}, &EffectiveGenCtx, Candidates);
            INK_RETURN_IF(!Direct, false);
            Session.nameResolver().recordSelectedOverload(Direct->Header->Def, Direct->InstanceKey);

            if (Active->RuntimeIterationDependency && !Direct->Detail->IsComptimeOnly && Direct->Header->Kind != SemDeclKind::Constructor)
            {
                *Active->RuntimeIterationDependency = true;
            }
            if (Direct->ConsumesFirstArgument)
            {
                ReceiverOrCallee = Probed.front().expression();
            }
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
                                if (It->second[SlotIdx].Requirement.method(Session.typeTable()) == hir::ResolvedMethodRef{Direct->Header->Def, Direct->InstanceKey})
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
                            if (VTable->MethodSlots[SlotIdx] == hir::ResolvedMethodRef{Direct->Header->Def, Direct->InstanceKey})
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
                Desc.Target = hir::HirDirectCallTarget{Direct->Header->Def, Direct->InstanceKey, Receiver};
                if (Direct->Header->Kind != SemDeclKind::Closure)
                {
                    enqueueIfInstantiated(Direct->Header->Def, Direct->InstanceKey, Span);
                }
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
            const auto SourceIndex = I + (Direct && Direct->ConsumesFirstArgument ? 1U : 0U);
            INK_RETURN_IF(!replayLiteral(Args[SourceIndex], Probed[SourceIndex], CurrentScope, Plans[I]), false);
            const auto* Value = materializeArgument(std::move(Probed[SourceIndex]), Plans[I], Args[SourceIndex].Span, CallAbi);
            INK_RETURN_IF(!Value, false);
            OrderedArgs.push_back(Value);
        }
        if (Direct)
        {
            const SemDeclHeader* DefaultHeader = Direct->Header;
            const SemFunctionDetail* DefaultDetail = Direct->Detail;
            if (const auto& Ref = Direct->DefaultSource; Ref.valid())
            {
                DefaultHeader = Session.findLoadedDeclHeader(Ref.MethodDef);
                DefaultDetail = Session.findFunctionDetail(Ref.MethodDef, Ref.InstanceKey);
                INK_RETURN_IF(!DefaultHeader || !DefaultDetail, false);
            }
            for (std::size_t P = 0; P < ParamMap.size(); ++P)
            {
                if (ParamMap[P] == DirectCallPlan::UseDefault)
                {
                    INK_RETURN_IF(!ensureDefaultChecked(*DefaultHeader, *DefaultDetail, P, ReceiverOrCallee), false);
                    // Definition-site lints belong to ensureDefaultChecked. Rebuild
                    // only this operand with fresh caller slots and the same effects.
                    const LintSnapshotGuard Replay(Session.lintScopes(), Session.context().lintRegistry().allActiveBitsMask());
                    const auto* Value = evaluateDefaultArgument(*DefaultHeader, DefaultDetail->Signature.Params[P], ReceiverOrCallee);
                    INK_RETURN_IF(!Value, false);
                    ParamMap[P] = static_cast<std::uint32_t>(OrderedArgs.size());
                    OrderedArgs.push_back(Value);
                }
            }
        }
        Desc.OrderedEvalArgs = OrderedArgs;
        Desc.ParamToEvalOrderMap = ParamMap;
        Desc.VariadicEvalIndices = Variadic;

        // Lower verified std.builtin reflection methods directly to CompilerIntrinsic calls (arch-sema-builtin-methods).
        if (Direct && Desc.directTarget() != nullptr)
        {
            const auto DirectDef = Direct->Header->Def;
            const bool IsAsRecord = Session.wellKnownItems().identify(DirectDef) == WellKnownItemKind::AttrInfoAsRecordIntrinsic;
            const auto ReflectOp = IsAsRecord ? std::nullopt : WellKnownItems::identifyRuntimeReflectMethod(Session, DirectDef);
            if (IsAsRecord || ReflectOp.has_value())
            {
                if (ReflectOp.has_value() && Active->IsComptimeOnly)
                {
                    const std::string_view MethodText = Direct->Header->Name != core::NAME_None ? core::NamePool::instance().text(Direct->Header->Name) : std::string_view{"runtimeReflect"};
                    Session.diagEmitter().reportError<core::DiagnosticKind::SemaRuntimeReflectInComptime>(Active->Source, Span, std::string(MethodText));
                    return false;
                }
                const auto* DirectTarget = Desc.directTarget();
                const hir::HirExpr* RecvExpr = DirectTarget ? DirectTarget->Receiver : nullptr;
                if (RecvExpr != nullptr)
                {
                    OrderedArgs.insert(OrderedArgs.begin(), RecvExpr);
                    for (std::uint32_t& Idx : ParamMap)
                    {
                        ++Idx;
                    }
                    ParamMap.insert(ParamMap.begin(), 0U);
                }
                hir::HirIntrinsicCallTarget IntrTarget;
                IntrTarget.Kind = IsAsRecord ? hir::HirIntrinsicKind::AttrInfoAsRecord : hir::HirIntrinsicKind::RuntimeReflectOp;
                if (ReflectOp.has_value())
                {
                    IntrTarget.SubOp = *ReflectOp;
                }
                if (Direct->InstanceKey != nullptr && !Direct->InstanceKey->CanonicalArgs.empty() && Direct->InstanceKey->CanonicalArgs[0].isType())
                {
                    IntrTarget.TargetType = Direct->InstanceKey->CanonicalArgs[0].typeArg();
                }
                if (ReflectOp == hir::HirRuntimeReflectOpKind::TypeInfoFindMethodInInterface && (!IntrTarget.TargetType.valid() || !hir::hasTypeFlag(Session.typeTable().get(IntrTarget.TargetType).Flags, hir::TypeFlags::IsInterface)))
                {
                    Session.diagEmitter().reportError<core::DiagnosticKind::SemaReflectFindMethodRequiresInterface>(Active->Source, Span, formatTypeName(Session, IntrTarget.TargetType));
                    return false;
                }
                Desc.Target = IntrTarget;
                Desc.OrderedEvalArgs = OrderedArgs;
                Desc.ParamToEvalOrderMap = ParamMap;
            }
        }
        return true;
    }

    const hir::HirExpr* TypeChecker::buildWrapReceiverArg(const SemFunctionDetail& OrigDetail, core::SourceRange Span)
    {
        if (!OrigDetail.Signature.HasReceiver || !Active->ReceiverSlot.valid())
        {
            return nullptr;
        }
        const auto& RecvInfo = Session.typeTable().get(Active->ReceiverType);
        if (RecvInfo.Kind == hir::SemTypeKind::Reference)
        {
            return Active->Builder->buildSlotRef(Active->ReceiverSlot, Active->ReceiverType, hir::PlaceCategory::ConstPlace, Span);
        }
        // By-value `self`: copy if implicitly copyable, otherwise move-slot (checked by FlowAnalyzer for double move).
        if (isCopyConstructible(Active->ReceiverType, Span))
        {
            CheckedExprResult SelfRes;
            SelfRes.Type = Active->ReceiverType;
            SelfRes.Category = hir::PlaceCategory::MutablePlace;
            SelfRes.Payload = Active->Builder->buildSlotRef(Active->ReceiverSlot, Active->ReceiverType, hir::PlaceCategory::MutablePlace, Span);
            return initializeOwnedValue(SelfRes, Span);
        }
        if (hir::hasTypeFlag(RecvInfo.Flags, hir::TypeFlags::IsNonMovable))
        {
            Session.diagEmitter().reportError<core::DiagnosticKind::SemaMoveNonMovableType>(Active->Source, Span, formatTypeName(Session, Active->ReceiverType));
            return nullptr;
        }
        return Active->Builder->buildMoveSlot(Active->ReceiverSlot, Active->ReceiverType, Span);
    }

    TypeChecker::WrapTarget TypeChecker::resolveWrapTarget(const CodeFragmentRecord& Frag, core::SourceRange Span)
    {
        const hir::DefId OrigDef = Frag.BoundWrapTargetDef;
        const SemDeclHeader* OrigHdr = Session.findLoadedDeclHeader(OrigDef);
        INK_RETURN_IF(OrigHdr == nullptr, WrapTarget{});

        const hir::MonomorphKey* OrigInst = nullptr;
        if (Active->InstanceKey != nullptr)
        {
            if (OrigHdr->IsTemplate)
            {
                hir::MonomorphKey Raw = *Active->InstanceKey;
                Raw.TemplateDef = OrigDef;
                OrigInst = Session.internMonomorphKey(Raw);
            }
            else if (OrigHdr->OwnerDef.valid())
            {
                OrigInst = Active->InstanceKey;
            }
        }
        if (OrigInst != nullptr)
        {
            INK_RETURN_IF(!Types.resolveFuncSignature(OrigDef, OrigInst), WrapTarget{});
            enqueueIfInstantiated(OrigDef, OrigInst, Span);
        }
        else
        {
            ensureConcreteFuncSignature(OrigDef);
        }
        const SemFunctionDetail* OrigDetail = Session.readFunctionSignature(OrigDef, Active->Source, Span, OrigInst);
        return {OrigDef, OrigHdr, OrigInst, OrigDetail};
    }

    CheckedExprResult TypeChecker::checkWrapOriginalCallExpr(const CodeFragmentRecord& Frag, core::SourceRange Span)
    {
        const auto Err = CheckedExprResult::error(Session.typeTable().builtinError());
        const auto [OrigDef, OrigHdr, OrigInst, OrigDetail] = resolveWrapTarget(Frag, Span);
        INK_RETURN_IF(OrigDetail == nullptr, Err);

        const hir::HirExpr* RecvArg = nullptr;
        if (OrigDetail->Signature.HasReceiver)
        {
            RecvArg = buildWrapReceiverArg(*OrigDetail, Span);
            INK_RETURN_IF(RecvArg == nullptr, Err);
        }

        std::vector<const hir::HirExpr*> OrderedArgs;
        std::vector<std::uint32_t> ParamMap;
        OrderedArgs.reserve(Active->AllocatedParamSlots.size());
        ParamMap.reserve(Active->AllocatedParamSlots.size());
        for (std::size_t I = 0U; I < Active->AllocatedParamSlots.size(); ++I)
        {
            const hir::LocalSlotId Slot = Active->AllocatedParamSlots[I];
            const hir::TypeId ParamTy = Active->AllocatedParamTypes[I];
            const auto FwdMode = Active->AllocatedParamForwardModes[I];
            const auto& TyInfo = Session.typeTable().get(ParamTy);
            const hir::HirExpr* ArgHir = nullptr;
            if (TyInfo.Kind == hir::SemTypeKind::Reference)
            {
                ArgHir = Active->Builder->buildSlotRef(Slot, ParamTy, hir::PlaceCategory::ConstPlace, Span);
            }
            else if (FwdMode.has_value() && *FwdMode == hir::ForwardMode::OwnedRvalue)
            {
                ArgHir = Active->Builder->buildMoveSlot(Slot, ParamTy, Span);
            }
            else if (isCopyConstructible(ParamTy, Span))
            {
                CheckedExprResult Place;
                Place.Type = ParamTy;
                Place.Category = hir::PlaceCategory::MutablePlace;
                Place.Payload = Active->Builder->buildSlotRef(Slot, ParamTy, hir::PlaceCategory::MutablePlace, Span);
                ArgHir = initializeOwnedValue(Place, Span);
            }
            else if (!hir::hasTypeFlag(TyInfo.Flags, hir::TypeFlags::IsNonMovable))
            {
                ArgHir = Active->Builder->buildMoveSlot(Slot, ParamTy, Span);
            }
            else
            {
                return errorExpr<core::DiagnosticKind::SemaMoveNonMovableType>(Span, formatTypeName(Session, ParamTy));
            }
            INK_RETURN_IF(ArgHir == nullptr, Err);
            ParamMap.push_back(static_cast<std::uint32_t>(OrderedArgs.size()));
            OrderedArgs.push_back(ArgHir);
        }

        hir::HirCallDesc Desc;
        Desc.Target = hir::HirDirectCallTarget{OrigDef, OrigInst, RecvArg};
        Desc.OrderedEvalArgs = OrderedArgs;
        Desc.ParamToEvalOrderMap = ParamMap;
        Desc.ResultType = OrigDetail->Signature.CanonicalSig.ReturnType;
        Desc.IsNoReturn = OrigDetail->IsNoReturn;
        Desc.Span = Span;
        return callResult(Desc);
    }

    CheckedExprResult TypeChecker::checkWrapDirectCallExpr(const CodeFragmentRecord& Frag, const frontend::ast::CallExpr& Expr, ScopeId CurrentScope)
    {
        const auto Err = CheckedExprResult::error(Session.typeTable().builtinError());
        const core::SourceRange Span = Expr.getSourceRange();
        const auto [OrigDef, OrigHdr, OrigInst, OrigDetail] = resolveWrapTarget(Frag, Span);
        INK_RETURN_IF(OrigDetail == nullptr, Err);

        const hir::HirExpr* RecvArg = nullptr;
        if (OrigDetail->Signature.HasReceiver && Active->ReceiverSlot.valid())
        {
            const auto& RecvInfo = Session.typeTable().get(Active->ReceiverType);
            if (RecvInfo.Kind == hir::SemTypeKind::Reference)
            {
                const hir::HirExpr* RefSlot = Active->Builder->buildSlotRef(Active->ReceiverSlot, Active->ReceiverType, hir::PlaceCategory::ConstPlace, Span);
                const hir::PlaceCategory DerefCat = RecvInfo.IsConstQual ? hir::PlaceCategory::ConstPlace : hir::PlaceCategory::MutablePlace;
                RecvArg = Active->Builder->buildDeref(RefSlot, RecvInfo.ElementType, DerefCat, Span);
            }
            else
            {
                RecvArg = Active->Builder->buildSlotRef(Active->ReceiverSlot, Active->ReceiverType, hir::PlaceCategory::MutablePlace, Span);
            }
            INK_RETURN_IF(RecvArg == nullptr, Err);
        }

        const std::string OrigName = OrigHdr->Name != core::NAME_None ? std::string(core::NamePool::instance().text(OrigHdr->Name)) : std::string("<original>");
        const std::array<hir::DefId, 1> SingleCand{OrigDef};
        GenericCallContext GenCtx;
        GenCtx.CallScope = CurrentScope;
        GenCtx.DefaultHostInstance = OrigInst;
        BoundCall Call;
        INK_RETURN_IF(!bindCallArguments(Call, OrigName, SingleCand, Expr.Args, CurrentScope, Span, RecvArg, nullptr, std::nullopt, true, false, {}, OrigInst != nullptr ? &GenCtx : nullptr), Err);

        // Enforce mem-move-assign source-borrow identity contract on wrapped __move_assign__ calls (INK-S0567).
        if (Active->IsMoveAssignWrapper && !Active->AllocatedParamSlots.empty())
        {
            const hir::LocalSlotId ExpectedOtherSlot = Active->AllocatedParamSlots[0];
            bool SameSource = false;
            if (Call.Arguments.size() == 1U && Call.Arguments[0] != nullptr)
            {
                const hir::HirExpr* Cur = Call.Arguments[0];
                while (Cur != nullptr)
                {
                    if (const auto* Bind = hir::dynCast<hir::HirBindRefExpr>(Cur))
                    {
                        Cur = Bind->TargetPlace;
                        continue;
                    }
                    if (const auto* Deref = hir::dynCast<hir::HirDerefExpr>(Cur))
                    {
                        Cur = Deref->PtrExpr;
                        continue;
                    }
                    if (const auto* SlotRef = hir::dynCast<hir::HirSlotRefExpr>(Cur))
                    {
                        SameSource = SlotRef->Slot == ExpectedOtherSlot;
                    }
                    break;
                }
            }
            if (!SameSource)
            {
                return errorExpr<core::DiagnosticKind::SemaExplicitMoveAssignCall>(Span);
            }
        }

        return callResult(Call.Desc);
    }
} // namespace ink::sema
