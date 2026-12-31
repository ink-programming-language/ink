#include "ink/sema/check/type_checker.h"

#include "ink/core/diagnostic/diagnostic.h"
#include "ink/core/name/name_pool.h"
#include "ink/core/support/macro_utils.h"
#include "ink/core/name/module_names.h"
#include "ink/hir/hir_builder.h"
#include "ink/sema/check/conversion_checker.h"
#include "ink/sema/comptime/comptime_evaluator.h"
#include "ink/sema/comptime/comptime_value.h"
#include "ink/sema/diagnostics/lint_registry.h"
#include "ink/sema/diagnostics/sema_diag_emitter.h"
#include "ink/sema/generics/template_instantiator.h"
#include "ink/sema/expand/attribute_resolver.h"
#include "ink/sema/expand/quote_splice_engine.h"
#include "ink/sema/flow/flow_analyzer.h"
#include "ink/sema/generics/pack_expander.h"
#include "ink/sema/query/query_engine.h"
#include "ink/sema/resolve/name_resolver.h"
#include "ink/sema/resolve/operator_protocol.h"
#include "ink/sema/session/sem_decl.h"
#include "ink/sema/session/sema_session.h"
#include "ink/sema/session/type_display.h"
#include "ink/sema/types/type_resolver.h"
#include "type_checker_diagnostics.h"

#include <algorithm>
#include <string>
#include <unordered_set>
#include <vector>

namespace ink::sema
{
    bool TypeChecker::sameRefModifier(frontend::ast::RefModifierKind Mod, const hir::SemType& ExpectedParam) noexcept
    {
        switch (Mod)
        {
        case frontend::ast::RefModifierKind::None:
            return ExpectedParam.Kind != hir::SemTypeKind::Reference;
        case frontend::ast::RefModifierKind::Ref:
            return ExpectedParam.Kind == hir::SemTypeKind::Reference && !ExpectedParam.IsConstQual;
        case frontend::ast::RefModifierKind::ConstRef:
            return ExpectedParam.Kind == hir::SemTypeKind::Reference && ExpectedParam.IsConstQual;
        }
        return false;
    }

    namespace
    {
        const frontend::ast::LambdaExpr* unwrapLambda(const frontend::ast::Expr* Expr) noexcept
        {
            while (const auto* Paren = frontend::ast::dynCast<frontend::ast::ParenExpr>(Expr))
            {
                Expr = Paren->Inner;
            }
            return frontend::ast::dynCast<frontend::ast::LambdaExpr>(Expr);
        }
    } // namespace

    bool TypeChecker::isLambdaWithInferredTypes(const frontend::ast::Expr* Expr) noexcept
    {
        const auto* Lambda = unwrapLambda(Expr);
        INK_RETURN_IF(!Lambda, false);
        for (const auto& Param : Lambda->Params)
        {
            if (const auto* Normal = Param.normal(); Normal && Normal->Type == nullptr)
            {
                return true;
            }
        }
        return Lambda->ReturnType == nullptr;
    }

    CheckedExprResult TypeChecker::checkLambdaExpr(const frontend::ast::LambdaExpr& Expr, ScopeId CurrentScope, std::optional<hir::TypeId> ExpectedType, std::span<const CheckedExprResult> IifeArgs, std::span<const frontend::ast::Argument> IifeSyntax, bool IsIife)
    {
        const auto Err = CheckedExprResult::error(Session.typeTable().builtinError());
        const auto Span = Expr.getSourceRange();
        auto& Table = Session.typeTable();

        // Decode lambda attributes (e.g. #[abi("C")], #[noreturn], #[inline], #[cold], #[allow(...)]).
        std::uint64_t LambdaAllowMask = 0U;
        std::span<const AppliedAttribute> EvalAttrs;
        DeclAttrSummary AttrSummary;
        if (!Expr.Attributes.empty())
        {
            const std::uint64_t ErrorsBefore = Session.diagEmitter().hardErrorCount();
            EvalAttrs = AttrResolver.evalDeclAttributes(InstantiatedDeclKey{}, CurrentScope, Expr.Attributes, MetaTargetBit::Lambda, AttributeScope::Local, false);
            INK_RETURN_IF(Session.diagEmitter().hardErrorCount() > ErrorsBefore, Err);
            LambdaAllowMask = AttrResolver.collectAllowLintMask(EvalAttrs);
            INK_RETURN_IF(!BuiltinAttrDecoder(Session).decodeForLambda(EvalAttrs, AttrSummary, Active->Source, Span), Err);
        }
        if (Expr.IsAsync && (Expr.IsComptime || Active->IsComptimeOnly || AttrSummary.HasExplicitAbi || AttrSummary.IsNoReturn))
        {
            const std::string_view Reason = (Expr.IsComptime || Active->IsComptimeOnly) ? "async lambda cannot be compile-time" : AttrSummary.HasExplicitAbi ? "async lambda cannot use an external ABI"
                                                                                                                                                             : "async lambda cannot be #[noreturn]";
            return errorExpr<core::DiagnosticKind::SemaInvalidAsyncDeclaration>(Span, Reason);
        }

        // Extract expected signature hints when ExpectedType is a Function type.
        const hir::SemFuncSig* ExpectedSig = nullptr;
        std::optional<hir::TypeId> ExpectedRetType;
        if (ExpectedType.has_value() && Table.contains(*ExpectedType))
        {
            const auto& ExpInfo = Table.get(*ExpectedType);
            if (!IsIife && ExpInfo.Kind == hir::SemTypeKind::Function && ExpInfo.FuncSig != nullptr)
            {
                ExpectedSig = ExpInfo.FuncSig;
                if (ExpInfo.FuncSig->ReturnType != Table.builtinError())
                {
                    ExpectedRetType = ExpInfo.FuncSig->ReturnType;
                }
            }
            else if (IsIife && *ExpectedType != Table.builtinError())
            {
                ExpectedRetType = *ExpectedType;
            }
        }

        // 1. Check and evaluate captures in the OUTER lexical scope (left to right).
        struct CaptureBindingInfo
        {
                core::Name Name = core::NAME_None;
                hir::FieldMeta Field;
                const hir::HirExpr* InitHir = nullptr;
                bool IsSelf = false;
                core::SourceRange Span;
        };
        std::vector<CaptureBindingInfo> Captures;
        std::unordered_set<core::Name> SeenCaptureNames;
        std::unordered_set<core::Name> CapturePacks;
        bool CaptureFailed = false;
        if (Expr.Captures.has_value())
        {
            for (const auto& Cap : *Expr.Captures)
            {
                if (Cap.IsSelf)
                {
                    const auto SelfName = core::NamePool::instance().intern("self");
                    if (!SeenCaptureNames.insert(SelfName).second)
                    {
                        Session.diagEmitter().reportError<core::DiagnosticKind::SemaLambdaCaptureInvalid>(Active->Source, Cap.Span, "self", "duplicate capture of 'self'");
                        CaptureFailed = true;
                        continue;
                    }
                    if (!Active->ReceiverSlot.valid() && !Active->ClosureSelfCaptureIndex.has_value())
                    {
                        Session.diagEmitter().reportError<core::DiagnosticKind::SemaLambdaCaptureInvalid>(Active->Source, Cap.Span, "self", "no enclosing 'self' to capture");
                        CaptureFailed = true;
                        continue;
                    }
                    const auto* OwnerHdr = Session.findLoadedDeclHeader(Active->OwnerDef);
                    if (OwnerHdr && OwnerHdr->Kind == SemDeclKind::Constructor)
                    {
                        Session.diagEmitter().reportError<core::DiagnosticKind::SemaLambdaCaptureInvalid>(Active->Source, Cap.Span, "self", "cannot capture 'self' during Phase 1 constructor initialization");
                        CaptureFailed = true;
                        continue;
                    }
                    CheckedExprResult SelfVal;
                    if (Active->ClosureSelfCaptureIndex.has_value())
                    {
                        const auto& SelfField = Active->ClosureFields[*Active->ClosureSelfCaptureIndex];
                        const auto* EnvRef = Active->Builder->buildSlotRef(Active->ClosureEnvSlot, Active->ClosureEnvType, hir::PlaceCategory::ConstPlace, Cap.Span);
                        const auto* FieldExpr = Active->Builder->buildFieldAccess(EnvRef, *Active->ClosureSelfCaptureIndex, SelfField.FieldType, hir::PlaceCategory::ConstPlace, hir::PackedAccess::Aligned, Cap.Span);
                        if (SelfField.IsRef)
                        {
                            const auto& RefInfo = Table.get(SelfField.FieldType);
                            SelfVal.Type = RefInfo.ElementType;
                            SelfVal.Category = RefInfo.IsConstQual ? hir::PlaceCategory::ConstPlace : hir::PlaceCategory::MutablePlace;
                            SelfVal.Payload = Active->Builder->buildDeref(FieldExpr, SelfVal.Type, SelfVal.Category, Cap.Span);
                        }
                        else
                        {
                            SelfVal.Type = SelfField.FieldType;
                            SelfVal.Category = hir::PlaceCategory::ConstPlace;
                            SelfVal.Payload = FieldExpr;
                        }
                    }
                    else
                    {
                        const auto& Receiver = Table.get(Active->ReceiverType);
                        const bool Ref = Receiver.Kind == hir::SemTypeKind::Reference;
                        const auto* Slot = Active->Builder->buildSlotRef(Active->ReceiverSlot, Active->ReceiverType, Ref ? hir::PlaceCategory::ConstPlace : hir::PlaceCategory::MutablePlace, Cap.Span);
                        SelfVal.Type = Ref ? Receiver.ElementType : Active->ReceiverType;
                        SelfVal.Category = Receiver.IsConstQual ? hir::PlaceCategory::ConstPlace : hir::PlaceCategory::MutablePlace;
                        SelfVal.Payload = Ref ? Active->Builder->buildDeref(Slot, SelfVal.Type, SelfVal.Category, Cap.Span) : Slot;
                    }
                    if (Cap.Modifier == frontend::ast::RefModifierKind::None)
                    {
                        const auto& ElemInfo = Table.get(SelfVal.Type);
                        if (hir::hasTypeFlag(ElemInfo.Flags, hir::TypeFlags::IsInterface) || (hir::hasTypeFlag(ElemInfo.Flags, hir::TypeFlags::IsClass) && !ConversionChecker::isFinalClass(Session, SelfVal.Type)))
                        {
                            Session.diagEmitter().reportError<core::DiagnosticKind::SemaLambdaCaptureInvalid>(Active->Source, Cap.Span, "self", "by-value capture of 'self' requires a value type or #[final] class");
                            CaptureFailed = true;
                            continue;
                        }
                        const auto* Owned = initializeOwnedValue(SelfVal, Cap.Span);
                        if (!Owned)
                        {
                            CaptureFailed = true;
                            continue;
                        }
                        hir::FieldMeta Meta{.Name = SelfName, .FieldType = SelfVal.Type, .IsConst = true, .IsRef = false};
                        Captures.push_back({SelfName, Meta, Owned, true, Cap.Span});
                    }
                    else
                    {
                        const bool WantMut = Cap.Modifier == frontend::ast::RefModifierKind::Ref;
                        if (WantMut && SelfVal.Category != hir::PlaceCategory::MutablePlace)
                        {
                            Session.diagEmitter().reportError<core::DiagnosticKind::SemaLambdaCaptureInvalid>(Active->Source, Cap.Span, "self", "cannot capture read-only 'self' as mutable reference");
                            CaptureFailed = true;
                            continue;
                        }
                        const auto RefTy = Table.internReference(SelfVal.Type, WantMut ? hir::Qualifier::Mut : hir::Qualifier::Const);
                        const auto* Bound = bindReference(std::move(SelfVal), RefTy, ReferenceUse::Argument, Cap.Span);
                        if (!Bound)
                        {
                            CaptureFailed = true;
                            continue;
                        }
                        hir::FieldMeta Meta{.Name = SelfName, .FieldType = RefTy, .IsConst = !WantMut, .IsRef = true};
                        Captures.push_back({SelfName, Meta, Bound, true, Cap.Span});
                    }
                    continue;
                }

                core::Name CapName = core::NAME_None;
                if (Cap.Name.isIdentifier())
                {
                    CapName = Cap.Name.identifier();
                }
                else if (Cap.Name.isDynamicIdent() && Cap.Name.dynamicIdent())
                {
                    const auto Dynamic = resolveDynamicIdent(*Cap.Name.dynamicIdent(), false, CurrentScope);
                    INK_RETURN_IF(!Dynamic, Err);
                    CapName = Dynamic->Name;
                }
                INK_RETURN_IF(CapName == core::NAME_None, errorExpr<core::DiagnosticKind::SemaLambdaCaptureInvalid>(Cap.Span, "<capture>", "expected a capture name"));
                const std::string CapText(core::NamePool::instance().text(CapName));
                if (!SeenCaptureNames.insert(CapName).second)
                {
                    Session.diagEmitter().reportError<core::DiagnosticKind::SemaLambdaCaptureInvalid>(Active->Source, Cap.Span, CapText, "duplicate capture name");
                    CaptureFailed = true;
                    continue;
                }

                frontend::ast::IdentifierExpr Implicit(CapName, Cap.Name.Span);
                const auto* Initializer = Cap.Init ? Cap.Init : &Implicit;
                std::vector<CheckedExprResult> Elements;
                if (Cap.IsPackExpansion)
                {
                    CapturePacks.insert(CapName);
                    const frontend::ast::Argument Pattern{.Value = Initializer, .IsPackExpansion = true, .EllipsisTokenOrdinal = Cap.EllipsisTokenOrdinal, .Span = Cap.Span};
                    std::vector<frontend::ast::Argument> Expanded;
                    std::vector<bool> Checked;
                    INK_RETURN_IF(!expandPackArguments(std::span(&Pattern, 1U), CurrentScope, Expanded, Elements, Checked), Err);
                }
                else
                {
                    const auto* Ident = frontend::ast::dynCast<frontend::ast::IdentifierExpr>(Initializer);
                    if (Ident && Cap.Modifier != frontend::ast::RefModifierKind::None)
                    {
                        const auto Lookup = Session.unwrapModuleLoad(Session.nameResolver().lookupUnqualified(CurrentScope, Ident->Name, Active->CurrentHygiene, Session.nameResolver().scope(CurrentScope).CurrentOrder));
                        if (Lookup && Lookup->Decls.size() == 1U && Active->ComptimeLocals.contains(Lookup->Decls.front()))
                        {
                            const auto Def = Lookup->Decls.front();
                            if (Active->ComptimeLocals.find(Def)->second.Persistent)
                            {
                                if (!Expr.IsComptime || Cap.Modifier != frontend::ast::RefModifierKind::ConstRef)
                                {
                                    Session.diagEmitter().reportError<core::DiagnosticKind::SemaLambdaCaptureInvalid>(Active->Source, Cap.Span, CapText, "an outer comptime variable can only be borrowed read-only by a comptime lambda");
                                    CaptureFailed = true;
                                    continue;
                                }
                                Elements.push_back(readComptimeLocal(Def, Cap.Span, true));
                            }
                        }
                    }
                    if (Elements.empty())
                    {
                        Elements.push_back(checkExpr(Initializer, CurrentScope, std::nullopt, ExprUse::Value));
                    }
                }
                for (auto& TargetVal : Elements)
                {
                    if (TargetVal.isError())
                    {
                        CaptureFailed = true;
                        continue;
                    }
                    if (Cap.Modifier == frontend::ast::RefModifierKind::None)
                    {
                        TargetVal = landUntypedToDefault(std::move(TargetVal), Cap.Span);
                        if (TargetVal.isError() || !TargetVal.expression())
                        {
                            CaptureFailed = true;
                            continue;
                        }
                        const auto& CapTypeInfo = Table.get(TargetVal.Type);
                        if (CapTypeInfo.Kind == hir::SemTypeKind::Void || hir::hasTypeFlag(CapTypeInfo.Flags, hir::TypeFlags::IsInterface | hir::TypeFlags::IsOpaqueFfi))
                        {
                            Session.diagEmitter().reportError<core::DiagnosticKind::SemaLambdaCaptureInvalid>(Active->Source, Cap.Span, CapText, "cannot capture value of type '" + formatTypeName(Session, TargetVal.Type) + "'");
                            CaptureFailed = true;
                            continue;
                        }
                        if (!Active->IsComptimeOnly && hir::hasTypeFlag(CapTypeInfo.Flags, hir::TypeFlags::IsComptimeOnly))
                        {
                            Session.diagEmitter().reportError<core::DiagnosticKind::SemaLambdaCaptureInvalid>(Active->Source, Cap.Span, CapText, "runtime lambda cannot capture compile-time value");
                            CaptureFailed = true;
                            continue;
                        }
                        const auto* Owned = initializeOwnedValue(TargetVal, Cap.Span);
                        if (!Owned)
                        {
                            CaptureFailed = true;
                            continue;
                        }
                        hir::FieldMeta Meta{.Name = CapName, .FieldType = TargetVal.Type, .IsConst = true, .IsRef = false};
                        Captures.push_back({CapName, Meta, Owned, false, Cap.Span});
                    }
                    else
                    {
                        const bool WantMut = Cap.Modifier == frontend::ast::RefModifierKind::Ref;
                        if (!TargetVal.expression() || TargetVal.Category == hir::PlaceCategory::Rvalue)
                        {
                            Session.diagEmitter().reportError<core::DiagnosticKind::SemaLambdaCaptureInvalid>(Active->Source, Cap.Span, CapText, "reference capture requires an lvalue place");
                            CaptureFailed = true;
                            continue;
                        }
                        if (TargetVal.expression()->isUnalignedPacked())
                        {
                            Session.diagEmitter().reportError<core::DiagnosticKind::SemaPackedUnalignedAccessForbidden>(Active->Source, Cap.Span, formatTypeName(Session, TargetVal.Type), "lambda reference capture");
                            CaptureFailed = true;
                            continue;
                        }
                        if (WantMut && TargetVal.Category != hir::PlaceCategory::MutablePlace)
                        {
                            Session.diagEmitter().reportError<core::DiagnosticKind::SemaLambdaCaptureInvalid>(Active->Source, Cap.Span, CapText, "cannot capture read-only place as mutable reference");
                            CaptureFailed = true;
                            continue;
                        }
                        if (!Active->IsComptimeOnly && hir::hasTypeFlag(Table.get(TargetVal.Type).Flags, hir::TypeFlags::IsComptimeOnly))
                        {
                            Session.diagEmitter().reportError<core::DiagnosticKind::SemaLambdaCaptureInvalid>(Active->Source, Cap.Span, CapText, "runtime lambda cannot capture compile-time place by reference");
                            CaptureFailed = true;
                            continue;
                        }
                        const auto RefTy = Table.internReference(TargetVal.Type, WantMut ? hir::Qualifier::Mut : hir::Qualifier::Const);
                        const auto* Bound = bindReference(std::move(TargetVal), RefTy, ReferenceUse::Argument, Cap.Span);
                        if (!Bound)
                        {
                            CaptureFailed = true;
                            continue;
                        }
                        hir::FieldMeta Meta{.Name = CapName, .FieldType = RefTy, .IsConst = !WantMut, .IsRef = true};
                        Captures.push_back({CapName, Meta, Bound, false, Cap.Span});
                    }
                }
            }
        }
        INK_RETURN_IF(CaptureFailed, Err);

        const AllowScopeGuard LambdaLintGuard(Session.lintScopes(), LambdaAllowMask, AttrResolver.collectExtensionAllows(EvalAttrs));

        // The speculative return pass and the final body walk visit the same
        // lexical sequence. Reuse each nested declaration, including siblings
        // expanded from the same syntax in distinct iterations.
        LambdaDraft Root;
        LambdaDraft* Draft = &Root;
        if (Active->EnclosingLambda)
        {
            auto& Children = Active->EnclosingLambda->Nested;
            const auto Index = Active->NextLambda++;
            if (Index >= Children.size())
            {
                Children.resize(Index + 1U);
            }
            Draft = &Children[Index];
        }
        const auto* Host = Active->InstanceKey;
        if (!Draft->Def.valid())
        {
            const std::uint32_t ClosureOrder = Session.allocateClosureExpandedOrder(Active->OwnerModule);
            SemDeclHeader ClosureHdr;
            ClosureHdr.OwnerDef = Active->OwnerDef;
            ClosureHdr.LexicalScope = CurrentScope;
            ClosureHdr.InheritedAllowLintMask = Session.lintScopes().currentEffectiveMask();
            ClosureHdr.Kind = SemDeclKind::Closure;
            ClosureHdr.Name = core::NamePool::instance().intern("$lambda_" + std::to_string(ClosureOrder));
            ClosureHdr.Visibility = frontend::ast::VisibilityKind::Private;
            ClosureHdr.IsComptime = Expr.IsComptime;
            ClosureHdr.IsAsync = Expr.IsAsync;
            ClosureHdr.IsSynthesized = true;
            ClosureHdr.ExpandedOrder = ClosureOrder;
            ClosureHdr.Origin.Source = Active->Source;
            ClosureHdr.Origin.Span = Span;
            ClosureHdr.Origin.KeywordOriginModule = expressionModule();
            ClosureHdr.Origin.KeywordTokenOrdinal = Expr.Introducer.PrePruneOrdinal;
            if (const auto* Owner = Session.findLoadedDeclHeader(Active->OwnerDef))
            {
                ClosureHdr.Origin.ExpansionChain = Owner->Origin.ExpansionChain;
                ClosureHdr.Origin.HostDefModule = Owner->Origin.HostDefModule;
                ClosureHdr.Origin.HostDeclDef = Owner->Origin.HostDeclDef;
                ClosureHdr.Origin.HostInstanceKey = Owner->Origin.HostDeclDef.valid() ? Owner->Origin.HostInstanceKey : Host;
            }
            if (!Active->ExpressionExpansion.empty())
            {
                std::vector<ExpansionPoint> Chain(ClosureHdr.Origin.ExpansionChain.begin(), ClosureHdr.Origin.ExpansionChain.end());
                Chain.insert(Chain.end(), Active->ExpressionExpansion.begin(), Active->ExpressionExpansion.end());
                ClosureHdr.Origin.ExpansionChain = Session.syntheticAstContext().copySpan(Chain);
            }
            Draft->Def = Session.allocateDefId(Active->OwnerModule, std::move(ClosureHdr));
        }
        const auto ClosureDef = Draft->Def;
        Session.getMutableDeclHeader(ClosureDef)->LexicalScope = CurrentScope;

        // Defaults can see the captures, while parameters only exist in the nested body scope.
        const auto CaptureScope = Session.nameResolver().createScope(CurrentScope, Active->OwnerModule, ScopeKind::LambdaParams, ClosureDef);
        std::vector<hir::DefId> CaptureDefs(Captures.size());
        std::vector<const hir::HirExpr*> CaptureInits;
        CaptureInits.reserve(Captures.size());
        for (std::uint32_t I = 0; I < Captures.size(); ++I)
        {
            const auto& Cap = Captures[I];
            CaptureInits.push_back(Cap.InitHir);
            if (Cap.IsSelf || CapturePacks.contains(Cap.Name))
            {
                continue;
            }
            SemDeclHeader CapHdr;
            CapHdr.OwnerDef = ClosureDef;
            CapHdr.LexicalScope = CaptureScope;
            CapHdr.Kind = SemDeclKind::LocalVar;
            CapHdr.Name = Cap.Name;
            CapHdr.Origin.Source = Active->Source;
            CapHdr.Origin.Span = Cap.Span;
            const hir::DefId CapDef = Session.allocateDefId(Active->OwnerModule, std::move(CapHdr));
            SemVarDetail CapVar;
            CapVar.Type = Cap.Field.FieldType;
            CapVar.Mutability = (Cap.Field.IsRef && !Cap.Field.IsConst) ? frontend::ast::MutabilityKind::Var : frontend::ast::MutabilityKind::Const;
            CapVar.HasInitializer = true;
            CapVar.DirectFieldOrdinal = I;
            Session.storeVarDetail(CapDef, std::move(CapVar));
            ScopeBindingEntry CapEntry;
            CapEntry.Def = CapDef;
            CapEntry.VisibleFromOrder = 0U;
            CapEntry.IsValueBinding = true;
            if (!Session.nameResolver().declareSymbol(CaptureScope, Cap.Name, CapEntry, Active->Source, Cap.Span))
            {
                return Err;
            }
            CaptureDefs[I] = CapDef;
        }
        const auto ProbeDefault = [&](const frontend::ast::Expr* Value)
        {
            const ScopedValue Guard(Active->DefaultCaptures, DefaultCaptureContext{CaptureScope, CaptureInits});
            return checkExpr(Value, CaptureScope, std::nullopt, ExprUse::Value);
        };

        // 2. Resolve parameter types (explicit, expected FuncType, IIFE arg, or default initializer).
        // Expand any spliced LambdaParams (`Code[CodeKind.Param]`) first, requiring explicit types on spliced lambda params!
        const bool HasSplicedLambdaParam = std::ranges::any_of(Expr.Params, [](const frontend::ast::LambdaParam& P)
                                                               {
                                                                   return P.isSplice();
                                                               });
        std::span<const frontend::ast::LambdaParam> Params = Expr.Params;
        std::vector<frontend::ast::LambdaParam> ExpandedLambdaParams;
        if (HasSplicedLambdaParam)
        {
            const HygieneId SiteHyg = Active->CurrentHygiene.valid() ? Active->CurrentHygiene : Session.hygieneTable().rootHygieneForModule(Active->OwnerModule);
            QuoteSpliceEngine Engine(Session, Evaluator);
            auto ConvertParamToLambdaParam = [&](const frontend::ast::Param& SubP) -> bool
            {
                const auto* Norm = SubP.normal();
                if (Norm == nullptr)
                {
                    return false;
                }
                if (Norm->IsForward || Norm->Type == nullptr)
                {
                    Session.diagEmitter().reportError<core::DiagnosticKind::SemaLambdaTypeInferenceFailed>(Active->Source, SubP.Span, "spliced lambda parameter requires an explicit type and cannot use 'forward'");
                    return false;
                }
                frontend::ast::NormalLambdaParam LP;
                LP.IsPack = Norm->IsPack;
                LP.EllipsisTokenOrdinal = Norm->EllipsisTokenOrdinal;
                LP.Name = Norm->Name;
                LP.Type = Norm->Type;
                LP.DefaultValue = Norm->DefaultValue;
                ExpandedLambdaParams.push_back(frontend::ast::LambdaParam{LP, SubP.Introducer, SubP.Span});
                return true;
            };
            for (const frontend::ast::LambdaParam& RawP : Expr.Params)
            {
                if (!RawP.isSplice())
                {
                    ExpandedLambdaParams.push_back(RawP);
                    continue;
                }
                const auto* Splice = RawP.splice();
                INK_RETURN_IF(Splice == nullptr || Splice->Splice == nullptr, Err);
                const auto Val = resolveSpliceConstant(*Splice->Splice, CurrentScope);
                INK_RETURN_IF(!Val, Err);
                if (Splice->IsPackExpansion)
                {
                    auto Seq = Engine.spliceSequence(*Val, frontend::ast::CodeSlotKind::Param, SiteHyg, Active->OwnerModule, Splice->Splice->DollarTokenOrdinal, Active->Source, RawP.Span);
                    if (!Seq)
                    {
                        Session.diagEmitter().emitErrorDiagnostic(std::move(Seq.error()));
                        return Err;
                    }
                    for (const auto& One : *Seq)
                    {
                        for (const auto& SubP : One.Slot.Params.Params)
                        {
                            INK_RETURN_IF(!ConvertParamToLambdaParam(SubP), Err);
                        }
                    }
                }
                else
                {
                    if (Val->Kind != ComptimeValueKind::CodeFragment)
                    {
                        return errorExpr<core::DiagnosticKind::SemaSpliceKindMismatch>(RawP.Span, "Param", formatTypeName(Session, Val->Type));
                    }
                    auto One = Engine.spliceFragment(CodeFragmentId{Val->BlobOrFragmentId}, frontend::ast::CodeSlotKind::Param, SiteHyg, Active->OwnerModule, Splice->Splice->DollarTokenOrdinal, Active->Source, RawP.Span);
                    if (!One)
                    {
                        Session.diagEmitter().emitErrorDiagnostic(std::move(One.error()));
                        return Err;
                    }
                    for (const auto& SubP : One->Slot.Params.Params)
                    {
                        INK_RETURN_IF(!ConvertParamToLambdaParam(SubP), Err);
                    }
                }
            }
            Params = ExpandedLambdaParams;
        }
        bool HasPackParam = false;
        for (const auto& P : Params)
        {
            if (const auto* Normal = P.normal(); Normal && Normal->IsPack)
            {
                HasPackParam = true;
                break;
            }
        }
        if (ExpectedSig != nullptr && !HasPackParam && Params.size() != ExpectedSig->Params.size())
        {
            return errorExpr<core::DiagnosticKind::SemaLambdaTypeInferenceFailed>(Span, "parameter count does not match expected function type");
        }
        ArgBindResult IifeBinding;
        if (IsIife && !HasPackParam)
        {
            std::vector<ParamBindSpec> Specs;
            for (const auto& Param : Params)
            {
                const auto* Normal = Param.normal();
                INK_RETURN_IF(!Normal, Err);
                Specs.push_back({Normal->Name.isIdentifier() ? Normal->Name.identifier() : core::NAME_None, Normal->Name.isDiscard(), Normal->DefaultValue != nullptr});
            }
            IifeBinding = bindArgumentsToParams(Specs, IifeSyntax);
            if (!IifeBinding.ok())
            {
                const auto Failure = formatArgBindError(IifeBinding, Specs, IifeSyntax, Span);
                return errorExpr<core::DiagnosticKind::SemaNoMatchingOverload>(Failure.Span, "<lambda>", Failure.Message);
            }
        }
        std::vector<SemParamDetail> ParamDetails;
        std::vector<hir::SemFuncParam> CanonicalParams;
        ParamDetails.reserve(Params.size());
        CanonicalParams.reserve(Params.size());
        std::unordered_set<core::Name> SeenParamNames;
        bool ParamFailed = false;
        for (std::size_t I = 0U; I < Params.size(); ++I)
        {
            const auto* Normal = Params[I].normal();
            if (!Normal)
            {
                unsupportedSyntax(Span, "spliced lambda parameter");
                return Err;
            }
            if (Normal->IsPack)
            {
                if (Normal->Type == nullptr)
                {
                    return errorExpr<core::DiagnosticKind::SemaLambdaTypeInferenceFailed>(Normal->Name.Span, "lambda parameter pack requires an explicit pack type pattern");
                }
                const PackLengthMap KnownPacks = PackExpander::buildPackLengthMap(Session, CurrentScope, &Active->ValuePacks);
                std::vector<core::Name> PackNames;
                std::size_t PackLen = 0U;
                if (!PackExpander(Session).collectParticipatingPacks(Params[I], KnownPacks, PackNames, PackLen, Active->Source, Normal->Name.Span))
                {
                    ParamFailed = true;
                    continue;
                }
                const core::Name PackParamName = Normal->Name.isIdentifier() ? Normal->Name.identifier() : core::NAME_None;
                for (std::size_t E = 0U; E < PackLen; ++E)
                {
                    const ScopeId ElemScope = Session.nameResolver().createScope(CurrentScope, Active->OwnerModule, ScopeKind::TemplateParams);
                    for (const core::Name PN : PackNames)
                    {
                        for (ScopeId Cur = CurrentScope; Cur.valid(); Cur = Session.nameResolver().scope(Cur).Parent)
                        {
                            const auto& Bound = Session.nameResolver().scope(Cur).BoundTemplateArgs;
                            if (const auto It = Bound.find(PN); It != Bound.end() && It->second.isPack())
                            {
                                Session.nameResolver().scope(ElemScope).BoundTemplateArgs[PN] = It->second.packElements()[E];
                                break;
                            }
                        }
                    }
                    hir::TypeId ElemTy = Types.resolveTypeNode(Normal->Type, ElemScope, {}, TypePositionKind::ValueParam, Active->InstanceKey, Expr.IsComptime || Active->IsComptimeOnly);
                    if (ElemTy == Err.Type || !ElemTy.valid() || Table.get(ElemTy).Kind == hir::SemTypeKind::Void)
                    {
                        ParamFailed = true;
                        continue;
                    }
                    if (Normal->Modifier != frontend::ast::RefModifierKind::None && Table.get(ElemTy).Kind != hir::SemTypeKind::Reference)
                    {
                        ElemTy = Table.internReference(ElemTy, Normal->Modifier == frontend::ast::RefModifierKind::Ref ? hir::Qualifier::Mut : hir::Qualifier::Const);
                    }
                    if (!Expr.IsComptime && Table.requiresTargetLayout(ElemTy) && !Layouts.computeLayout(ElemTy, Active->Source, Normal->Name.Span))
                    {
                        ParamFailed = true;
                        continue;
                    }
                    SemParamDetail PDetail;
                    PDetail.Name = PackParamName;
                    PDetail.Type = ElemTy;
                    PDetail.IsAnonymous = true;
                    PDetail.IsPack = true;
                    PDetail.TypeSyntax = Normal->Type;
                    PDetail.DefinitionScope = ElemScope;
                    PDetail.Span = Normal->Name.Span;
                    ParamDetails.push_back(PDetail);
                    CanonicalParams.push_back({ElemTy});
                }
                continue;
            }
            const bool IsAnon = Normal->Name.isDiscard();
            const core::Name PName = Normal->Name.isIdentifier() ? Normal->Name.identifier() : core::NAME_None;
            if (!IsAnon)
            {
                if (SeenCaptureNames.contains(PName))
                {
                    Session.diagEmitter().reportError<core::DiagnosticKind::SemaLambdaCaptureInvalid>(Active->Source, Normal->Name.Span, std::string(core::NamePool::instance().text(PName)), "lambda parameter collides with capture name");
                    ParamFailed = true;
                }
                else if (!SeenParamNames.insert(PName).second)
                {
                    Session.diagEmitter().reportError<core::DiagnosticKind::SemaDuplicateDeclaration>(Active->Source, Normal->Name.Span, std::string(core::NamePool::instance().text(PName)));
                    ParamFailed = true;
                }
            }
            const std::size_t ArgIndex = I < IifeBinding.ParamToArgIndex.size() ? IifeBinding.ParamToArgIndex[I] : I;
            hir::TypeId ParamTy;
            if (Normal->Type != nullptr)
            {
                ParamTy = Types.resolveTypeNode(Normal->Type, CurrentScope, {}, TypePositionKind::ValueParam, Active->InstanceKey, Expr.IsComptime || Active->IsComptimeOnly);
                if (ParamTy == Err.Type)
                {
                    ParamFailed = true;
                    continue;
                }
                if (Normal->Modifier != frontend::ast::RefModifierKind::None && Table.get(ParamTy).Kind != hir::SemTypeKind::Reference)
                {
                    ParamTy = Table.internReference(ParamTy, Normal->Modifier == frontend::ast::RefModifierKind::Ref ? hir::Qualifier::Mut : hir::Qualifier::Const);
                }
            }
            else if (ExpectedSig != nullptr && I < ExpectedSig->Params.size())
            {
                const hir::TypeId ExpParamTy = ExpectedSig->Params[I].Type;
                if (!sameRefModifier(Normal->Modifier, Table.get(ExpParamTy)))
                {
                    Session.diagEmitter().reportError<core::DiagnosticKind::SemaLambdaTypeInferenceFailed>(Active->Source, Normal->Name.Span, "reference modifier does not match expected parameter type '" + formatTypeName(Session, ExpParamTy) + "'");
                    ParamFailed = true;
                    continue;
                }
                ParamTy = ExpParamTy;
            }
            else if (ArgIndex < IifeArgs.size() && !IifeArgs[ArgIndex].isError())
            {
                auto ArgVal = IifeArgs[ArgIndex];
                const auto ArgSpan = IifeSyntax[ArgIndex].Span;
                if (Normal->DefaultValue != nullptr)
                {
                    auto DefVal = ProbeDefault(Normal->DefaultValue);
                    if (DefVal.isError())
                    {
                        ParamFailed = true;
                        continue;
                    }
                    const std::array<CheckedExprResult, 2> Both{ArgVal, DefVal};
                    const hir::TypeId Unified = unifyBranchArmTypes(Both, Normal->Name.Span, nullptr);
                    if (!Unified.valid() || Unified == Err.Type)
                    {
                        Session.diagEmitter().reportError<core::DiagnosticKind::SemaLambdaTypeInferenceFailed>(Active->Source, Normal->Name.Span, "cannot unify immediate call argument with parameter default");
                        ParamFailed = true;
                        continue;
                    }
                    ParamTy = Unified;
                }
                else
                {
                    ArgVal = landUntypedToDefault(std::move(ArgVal), ArgSpan);
                    if (ArgVal.isError())
                    {
                        ParamFailed = true;
                        continue;
                    }
                    ParamTy = ArgVal.Type;
                }
                if (Normal->Modifier != frontend::ast::RefModifierKind::None)
                {
                    ParamTy = Table.internReference(ParamTy, Normal->Modifier == frontend::ast::RefModifierKind::Ref ? hir::Qualifier::Mut : hir::Qualifier::Const);
                }
            }
            else if (Normal->DefaultValue != nullptr)
            {
                auto DefVal = ProbeDefault(Normal->DefaultValue);
                DefVal = landUntypedToDefault(std::move(DefVal), Normal->DefaultValue->getSourceRange());
                if (DefVal.isError())
                {
                    ParamFailed = true;
                    continue;
                }
                ParamTy = DefVal.Type;
                if (Normal->Modifier != frontend::ast::RefModifierKind::None)
                {
                    ParamTy = Table.internReference(ParamTy, Normal->Modifier == frontend::ast::RefModifierKind::Ref ? hir::Qualifier::Mut : hir::Qualifier::Const);
                }
            }
            else
            {
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaLambdaTypeInferenceFailed>(Active->Source, Normal->Name.Span, "omitted parameter type requires expected function type, immediate call argument, or default value");
                ParamFailed = true;
                continue;
            }

            if (!ParamTy.valid() || ParamTy == Err.Type || Table.get(ParamTy).Kind == hir::SemTypeKind::Void)
            {
                ParamFailed = true;
                continue;
            }
            if (!Expr.IsComptime && Table.requiresTargetLayout(ParamTy) && !Layouts.computeLayout(ParamTy, Active->Source, Normal->Name.Span))
            {
                ParamFailed = true;
                continue;
            }
            SemParamDetail PDetail;
            PDetail.Name = PName;
            PDetail.Type = ParamTy;
            PDetail.IsAnonymous = IsAnon;
            PDetail.TypeSyntax = Normal->Type;
            PDetail.DefaultAst = Normal->DefaultValue;
            PDetail.DefinitionScope = CaptureScope;
            PDetail.Span = Normal->Name.Span;
            ParamFailed |= !Types.checkParameterDefault(PDetail, Active->Source, PDetail.Span);
            ParamDetails.push_back(PDetail);
            CanonicalParams.push_back({ParamTy});
        }
        INK_RETURN_IF(ParamFailed, Err);

        // 3. Determine explicit vs inferred return type.
        std::optional<hir::TypeId> ExplicitOrExpectedRet;
        if (Expr.ReturnType != nullptr)
        {
            const hir::TypeId ResolvedRet = Types.resolveTypeNode(Expr.ReturnType, CurrentScope, {}, TypePositionKind::ReturnType, Active->InstanceKey, Expr.IsComptime || Active->IsComptimeOnly);
            INK_RETURN_IF(ResolvedRet == Err.Type, Err);
            ExplicitOrExpectedRet = ResolvedRet;
        }
        else if (AttrSummary.IsNoReturn)
        {
            ExplicitOrExpectedRet = Table.builtinVoid();
        }
        else if (ExpectedRetType.has_value())
        {
            ExplicitOrExpectedRet = *ExpectedRetType;
        }

        std::vector<hir::FieldMeta> CaptureMetas;
        CaptureMetas.reserve(Captures.size());
        for (auto& Cap : Captures)
        {
            CaptureMetas.push_back(Cap.Field);
        }

        const hir::AbiKind LambdaAbi = AttrSummary.HasExplicitAbi ? AttrSummary.ExplicitAbi : hir::AbiKind::Ink;

        // Helper to lower the lambda body given a concrete or to-be-inferred return type.
        const auto PrepareBodyScope = [&](ScopeId BodyScope, hir::HirBuilder& BodyBuilder, ActiveFuncState& BodyState, hir::TypeId ClosureTy) -> bool
        {
            // Slot 0: hidden ClosureEnv parameter.
            BodyState.ClosureEnvType = ClosureTy;
            BodyState.ClosureFields = CaptureMetas;
            BodyState.EnclosingLambda = Draft;
            BodyState.ClosureEnvSlot = BodyBuilder.allocateSlot(hir::HirSlotDesc{.Kind = hir::LocalSlotKind::ClosureEnv, .Name = core::NamePool::instance().intern("$env"), .Type = ClosureTy, .Mutability = hir::Qualifier::Const, .BindingKind = hir::SlotBindingKind::Value, .Span = Span, .DeclarationScope = BodyState.CurrentCleanup});
            if (BodyState.Coroutine.has_value() && !hir::hasTypeFlag(Table.get(ClosureTy).Flags, hir::TypeFlags::HasTrivialDrop))
            {
                const auto EnvFlag = BodyBuilder.allocateDropFlagForSlot(BodyState.ClosureEnvSlot);
                BodyBuilder.registerCleanupAction(BodyState.CurrentCleanup, {.Kind = hir::CleanupActionKind::DropSlotIfFlagged, .TargetSlot = BodyState.ClosureEnvSlot, .ConditionFlag = EnvFlag, .Source = Active->Source, .Span = Span, .Origin = BodyBuilder.currentOrigin()});
            }

            for (const auto Name : CapturePacks)
            {
                auto& Pack = BodyState.ValuePacks[Name];
                Pack.DeclaringScope = BodyScope;
                Pack.PackName = Name;
            }
            // Bind captured variables into BodyScope pointing to ClosureEnv fields.
            for (std::uint32_t I = 0U; I < Captures.size(); ++I)
            {
                const auto& Cap = Captures[I];
                if (Cap.IsSelf)
                {
                    BodyState.ClosureSelfCaptureIndex = I;
                    BodyState.ReceiverType = Cap.Field.FieldType;
                    continue;
                }
                if (CapturePacks.contains(Cap.Name))
                {
                    BodyState.ValuePacks[Cap.Name].Elements.push_back({BodyState.ClosureEnvSlot, Cap.Field.FieldType, I, std::nullopt});
                    continue;
                }
                const auto CapDef = CaptureDefs[I];
                BodyState.ClosureCaptureFieldByDef[CapDef] = I;
            }

            // Bind lambda parameters into BodyScope (and record any expanded parameter packs in BodyState.ValuePacks).
            for (const auto& P : ParamDetails)
            {
                const auto& PTypeInfo = Table.get(P.Type);
                const bool IsRef = PTypeInfo.Kind == hir::SemTypeKind::Reference;
                const hir::LocalSlotId Slot = BodyBuilder.allocateSlot(hir::HirSlotDesc{.Kind = hir::LocalSlotKind::Param, .Name = P.IsAnonymous ? core::NAME_None : P.Name, .Type = P.Type, .Mutability = IsRef ? hir::Qualifier::Const : hir::Qualifier::Mut, .BindingKind = IsRef ? hir::SlotBindingKind::Reference : hir::SlotBindingKind::Value, .Span = P.Span});
                if (!IsRef && !hir::hasTypeFlag(PTypeInfo.Flags, hir::TypeFlags::HasTrivialDrop))
                {
                    const auto Flag = BodyBuilder.allocateDropFlagForSlot(Slot);
                    BodyBuilder.registerCleanupAction(BodyState.CurrentCleanup, {.Kind = hir::CleanupActionKind::DropSlotIfFlagged, .TargetSlot = Slot, .ConditionFlag = Flag, .Source = Active->Source, .Span = P.Span, .Origin = BodyBuilder.currentOrigin()});
                }
                if (P.IsPack && P.Name != core::NAME_None)
                {
                    auto& PackBinding = BodyState.ValuePacks[P.Name];
                    PackBinding.PackName = P.Name;
                    PackBinding.Elements.push_back(ValuePackElement{.RootSlot = Slot, .SlotType = P.Type, .Mode = std::nullopt});
                }
                else if (!P.IsAnonymous && P.Name != core::NAME_None)
                {
                    SemDeclHeader PHdr;
                    PHdr.OwnerDef = ClosureDef;
                    PHdr.LexicalScope = BodyScope;
                    PHdr.Kind = SemDeclKind::Param;
                    PHdr.Name = P.Name;
                    PHdr.Origin.Source = Active->Source;
                    PHdr.Origin.Span = P.Span;
                    const hir::DefId PDef = Session.allocateDefId(Active->OwnerModule, std::move(PHdr));
                    SemVarDetail PVar;
                    PVar.Type = P.Type;
                    PVar.Mutability = IsRef ? frontend::ast::MutabilityKind::Const : frontend::ast::MutabilityKind::Var;
                    PVar.HasInitializer = true;
                    Session.storeVarDetail(PDef, std::move(PVar));
                    ScopeBindingEntry PEntry;
                    PEntry.Def = PDef;
                    PEntry.VisibleFromOrder = 0U;
                    PEntry.IsValueBinding = true;
                    if (!Session.nameResolver().declareSymbol(BodyScope, P.Name, PEntry, Active->Source, P.Span))
                    {
                        return false;
                    }
                    BodyState.LocalSlotsByDef[PDef] = Slot;
                    if (!IsRef)
                    {
                        BodyState.LocalBorrowOrigins.emplace(Slot, P.Span);
                    }
                }
            }
            return true;
        };

        // 4. Infer return type if omitted and not dictated by ExpectedRetType.
        hir::TypeId FinalRetType;
        if (ExplicitOrExpectedRet.has_value())
        {
            FinalRetType = *ExplicitOrExpectedRet;
        }
        else if (Expr.exprBody() || Expr.blockBody())
        {
            // A scratch tuple supplies only storage for captures. The anonymous
            // closure itself is interned once, after its result is known.
            std::vector<hir::TypeId> Fields;
            for (const auto& Field : CaptureMetas)
            {
                Fields.push_back(Field.FieldType);
            }
            hir::SemFuncSig ProbeSig{.Abi = LambdaAbi, .Spelling = frontend::ast::FuncTypeSpelling::Func, .Params = CanonicalParams, .ReturnType = Table.builtinVoid()};
            const hir::TypeId ProbeClosureTy = Table.internTuple(Fields);
            hir::HirArena ScratchArena;
            hir::HirBuilder ScratchBuilder(ScratchArena, Table);
            const auto ProbeScope = Session.nameResolver().createScope(CaptureScope, Active->OwnerModule, ScopeKind::LexicalBlock, ClosureDef);
            const std::optional<hir::HirCoroutineInfo> ProbeCoroutine = Expr.IsAsync ? std::optional<hir::HirCoroutineInfo>(hir::HirCoroutineInfo{.Kind = hir::CoroutineKind::Async, .BodyResultType = Table.builtinVoid()}) : std::nullopt;
            auto ProbeState = ActiveFuncState::beginFunction(ScratchBuilder, {.OwnerDef = ClosureDef, .InstanceKey = Host, .Signature = ProbeSig, .IsComptimeOnly = Expr.IsComptime || Active->IsComptimeOnly, .IsNoReturn = AttrSummary.IsNoReturn, .HasClosureEnvParam = true, .Source = Active->Source, .Span = Span}, ProbeCoroutine);
            ProbeState.CurrentHygiene = Active->CurrentHygiene;
            ProbeState.CurrentCallSiteHygiene = Active->CurrentCallSiteHygiene;
            ProbeState.IsSpeculative = true;
            INK_RETURN_IF(!PrepareBodyScope(ProbeScope, ScratchBuilder, ProbeState, ProbeClosureTy), Err);
            if (const auto* ArrowExpr = Expr.exprBody())
            {
                CheckedExprResult ProbeVal;
                {
                    const ScopedValue Guard(Active, &ProbeState);
                    ProbeVal = checkExpr(ArrowExpr, ProbeScope, std::nullopt);
                    ProbeVal = landUntypedToDefault(std::move(ProbeVal), ArrowExpr->getSourceRange());
                }
                INK_RETURN_IF(ProbeVal.isError(), Err);
                FinalRetType = ProbeVal.IsDivergent ? Table.builtinVoid() : ProbeVal.Type;
            }
            else
            {
                const auto* BlockBody = Expr.blockBody();
                LambdaReturnCollector Collector;
                ProbeState.InferReturnCollector = &Collector;
                const std::uint64_t ErrorsBeforeProbe = Session.diagEmitter().hardErrorCount();
                {
                    const ScopedValue Guard(Active, &ProbeState);
                    static_cast<void>(checkBlockStmt(BlockBody, ProbeScope, ProbeState.CurrentCleanup, false));
                }
                INK_RETURN_IF(Session.diagEmitter().hardErrorCount() > ErrorsBeforeProbe, Err);
                if (Collector.HasVoidReturn && !Collector.NonVoidReturns.empty())
                {
                    return errorExpr<core::DiagnosticKind::SemaLambdaTypeInferenceFailed>(Span, "cannot mix void and non-void return statements in lambda body");
                }
                if (Collector.NonVoidReturns.empty())
                {
                    FinalRetType = Table.builtinVoid();
                }
                else
                {
                    const hir::TypeId Unified = unifyBranchArmTypes(Collector.NonVoidReturns, Span, nullptr);
                    if (!Unified.valid() || Unified == Err.Type)
                    {
                        return errorExpr<core::DiagnosticKind::SemaLambdaTypeInferenceFailed>(Span, "return expressions in lambda body do not unify to a single type");
                    }
                    FinalRetType = Unified;
                }
            }
        }
        else
        {
            return Err;
        }

        if (Expr.IsAsync && !ExplicitOrExpectedRet.has_value())
        {
            const auto TaskDef = Session.wellKnownItems().tryGet(WellKnownItemKind::TaskType);
            if (!TaskDef.has_value())
            {
                return errorExpr<core::DiagnosticKind::SemaLambdaTypeInferenceFailed>(Span, "cannot infer async lambda return type because std.task.Task is unavailable");
            }
            const hir::GenericArg ItemArg = hir::GenericArg::makeType(FinalRetType);
            const auto* TaskKey = Session.internMonomorphKey({.TemplateDef = *TaskDef, .CanonicalArgs = {&ItemArg, 1U}});
            if (Instantiator != nullptr)
            {
                const auto Inst = Instantiator->instantiateNominalType(*TaskDef, *TaskKey, Active->OwnerModule, Active->Source, Span, Session.diagEmitter().inSfinaeTrap());
                INK_RETURN_IF(!Inst.has_value(), Err);
                FinalRetType = *Inst;
            }
            else
            {
                const auto* TaskHdr = Session.findLoadedDeclHeader(*TaskDef);
                const hir::TypeFlags TaskFlags = TaskHdr && TaskHdr->IsOpaqueFfi ? hir::TypeFlags::IsOpaqueFfi : hir::TypeFlags::None;
                FinalRetType = Table.internNominalInstance(*TaskDef, *TaskKey, TaskFlags);
            }
        }

        if (!Expr.IsComptime && FinalRetType != Table.builtinVoid() && Table.requiresTargetLayout(FinalRetType) && !Layouts.computeLayout(FinalRetType, Active->Source, Span))
        {
            return Err;
        }

        // 5. Finalize ClosureType and SemFunctionDetail.
        hir::SemFuncSig FinalSig;
        FinalSig.Abi = LambdaAbi;
        FinalSig.Spelling = frontend::ast::FuncTypeSpelling::Func;
        FinalSig.Params = CanonicalParams;
        FinalSig.ReturnType = FinalRetType;

        const hir::TypeId ClosureType = Table.internClosure(ClosureDef, Host, CaptureMetas, FinalSig, Expr.IsComptime);
        const bool ComptimeOnly = hir::hasTypeFlag(Table.get(ClosureType).Flags, hir::TypeFlags::IsComptimeOnly);
        if (Expr.IsAsync && ComptimeOnly)
        {
            return errorExpr<core::DiagnosticKind::SemaInvalidAsyncDeclaration>(Span, "async lambda cannot capture or return compile-time-only types");
        }
        if (ComptimeOnly && !Active->IsComptimeOnly)
        {
            return errorExpr<core::DiagnosticKind::SemaLambdaCaptureInvalid>(Span, "lambda", "compile-time closure requires a compile-time context");
        }
        Session.getMutableDeclHeader(ClosureDef)->IsComptime = ComptimeOnly;
        if (!ComptimeOnly && Table.requiresTargetLayout(ClosureType) && !Layouts.computeLayout(ClosureType, Active->Source, Span))
        {
            return Err;
        }

        SemFunctionDetail FnDetail;
        FnDetail.Signature.CanonicalSig = *Table.get(ClosureType).FuncSig;
        FnDetail.Signature.Params = ParamDetails;
        FnDetail.HasBody = true;
        FnDetail.IsComptimeOnly = ComptimeOnly;
        FnDetail.IsNoReturn = AttrSummary.IsNoReturn;
        Session.storeFunctionDetail(ClosureDef, FnDetail, Host);

        // 6. Lower the actual lambda body (with full FlowAnalyzer checks) when non-speculative.
        if (!Active->IsSpeculative)
        {
            std::optional<hir::HirCoroutineInfo> Coroutine;
            hir::ResolvedMethodRef HandleCtor;
            if (Expr.IsAsync)
            {
                if (!Table.isTaskInstance(FinalRetType))
                {
                    return errorExpr<core::DiagnosticKind::SemaInvalidAsyncReturnType>(Span, formatTypeName(Session, FinalRetType));
                }
                const auto* Key = Table.get(FinalRetType).InstanceKey;
                INK_RETURN_IF(!Key || Key->CanonicalArgs.size() != 1U || !Key->CanonicalArgs.front().isType(), Err);
                const auto Item = Key->CanonicalArgs.front().typeArg();
                const auto Ctor = Session.wellKnownItems().tryGet(WellKnownItemKind::TaskCtor);
                if (!Ctor)
                {
                    Session.diagEmitter().reportError<core::DiagnosticKind::SemaBootstrapItemMissing>(Active->Source, Span, protocolName(ProtocolMethod::Construct), core::TaskModulePath);
                    return Err;
                }
                HandleCtor = {*Ctor, Key};
                const auto* FinalHdr = Session.findLoadedDeclHeader(ClosureDef);
                INK_RETURN_IF(!ensureCoroutineConstructor(HandleCtor, FinalRetType, *FinalHdr), Err);
                Coroutine = hir::HirCoroutineInfo{.Kind = hir::CoroutineKind::Async, .BodyResultType = Item};
            }

            const auto* FinalHdr = Session.findLoadedDeclHeader(ClosureDef);
            const auto OriginId = registerDeclOrigin(*FinalHdr);
            hir::HirBuilder BodyBuilder(Session.hirArena(), Table, originRegistrar(Session));
            const auto BodyScope = Session.nameResolver().createScope(CaptureScope, Active->OwnerModule, ScopeKind::LexicalBlock, ClosureDef);
            auto BodyState = ActiveFuncState::beginFunction(BodyBuilder, {.OwnerDef = ClosureDef, .InstanceKey = Host, .Signature = *Table.get(ClosureType).FuncSig, .IsComptimeOnly = ComptimeOnly, .IsNoReturn = AttrSummary.IsNoReturn, .HasClosureEnvParam = true, .InheritedAllowLintMask = Session.lintScopes().currentEffectiveMask(), .Source = Active->Source, .Span = Span, .Origin = OriginId, .InlineHint = AttrSummary.InlineHint, .IsCold = AttrSummary.IsCold}, Coroutine);
            BodyState.CurrentHygiene = Active->CurrentHygiene;
            BodyState.CurrentCallSiteHygiene = Active->CurrentCallSiteHygiene;
            if (Coroutine)
            {
                BodyBuilder.setHandleCtor(HandleCtor);
            }
            INK_RETURN_IF(!PrepareBodyScope(BodyScope, BodyBuilder, BodyState, ClosureType), Err);

            const std::uint64_t ErrorsBeforeBody = Session.diagEmitter().hardErrorCount();
            const hir::HirBlockStmt* RootBlock = nullptr;
            {
                const ScopedValue Guard(Active, &BodyState);
                if (const auto* BlockBody = Expr.blockBody())
                {
                    RootBlock = checkBlockStmt(BlockBody, BodyScope, BodyState.CurrentCleanup, false);
                }
                else if (const auto* ArrowExpr = Expr.exprBody())
                {
                    const auto ArrowScope = BodyBuilder.pushCleanupScope(BodyState.CurrentCleanup);
                    const ScopedValue CleanupGuard(Active->CurrentCleanup, ArrowScope);
                    std::vector<const hir::HirStmt*> Stmts;
                    const hir::TypeId BodyRetTy = BodyState.ReturnType;
                    if (BodyRetTy == Table.builtinVoid())
                    {
                        auto Val = checkExpr(ArrowExpr, BodyScope, std::nullopt);
                        if (!Val.isError())
                        {
                            if (!Val.IsDivergent && Val.Type != Table.builtinVoid())
                            {
                                Session.diagEmitter().reportError<core::DiagnosticKind::SemaTypeMismatch>(Active->Source, ArrowExpr->getSourceRange(), "void", formatTypeName(Session, Val.Type));
                            }
                            else if (Val.expression() != nullptr)
                            {
                                Stmts.push_back(BodyBuilder.buildReturn(ArrowScope, Val.expression(), statementTemporaries(Val.expression()), ArrowExpr->getSourceRange()));
                            }
                        }
                    }
                    else
                    {
                        const auto& RetInfo = Table.get(BodyRetTy);
                        if (RetInfo.Kind == hir::SemTypeKind::Reference)
                        {
                            auto Val = checkExpr(ArrowExpr, BodyScope, RetInfo.ElementType);
                            if (const auto* Ref = bindReference(std::move(Val), BodyRetTy, ReferenceUse::Return, ArrowExpr->getSourceRange()))
                            {
                                Stmts.push_back(BodyBuilder.buildReturn(ArrowScope, Ref, statementTemporaries(Ref), ArrowExpr->getSourceRange()));
                            }
                        }
                        else
                        {
                            auto Val = checkExpr(ArrowExpr, BodyScope, BodyRetTy);
                            Val = finalizeUntypedOrConvert(std::move(Val), BodyRetTy, ArrowExpr->getSourceRange());
                            if (!Val.isError() && Val.expression() != nullptr && checkSliceLifetime(Val.expression(), true))
                            {
                                const bool DirectSlot = Val.expression()->kind() == hir::HirExprKind::SlotRef;
                                if (const auto* Owned = DirectSlot ? Val.expression() : initializeOwnedValue(Val, ArrowExpr->getSourceRange()))
                                {
                                    Stmts.push_back(BodyBuilder.buildReturn(ArrowScope, Owned, statementTemporaries(Owned), ArrowExpr->getSourceRange()));
                                }
                            }
                        }
                    }
                    RootBlock = BodyBuilder.buildBlock(ArrowScope, Stmts, ArrowExpr->getSourceRange());
                }
            }
            if (RootBlock == nullptr || Session.diagEmitter().hardErrorCount() > ErrorsBeforeBody)
            {
                BodyBuilder.abandonDraft();
                return Err;
            }
            const auto Lookup = [this, Owner = Active->OwnerModule](ProtocolOpKind Op, hir::TypeId Type, core::SourceId Source, core::SourceRange QuerySpan)
            {
                return queryProtocol(Op, Type, Owner, {}, Source, QuerySpan);
            };
            const auto ReadBody = [this](hir::ResolvedMethodRef Method, core::SourceId Source, core::SourceRange QuerySpan) -> const hir::HirFuncBody*
            {
                const auto Key = QueryKey::makeBody({Method.MethodDef, Method.InstanceKey});
                INK_RETURN_IF(Session.queryEngine().isActiveOnStack(Key), nullptr);
                if (!Session.findLoweredBody(Key.Body) && !Method.InstanceKey)
                {
                    checkAndLowerFunctionBody(Method.MethodDef, nullptr, Source, QuerySpan);
                }
                return Session.readFunctionBody(Method, Source, QuerySpan);
            };
            FlowAnalyzer Flow(Session, Lookup, ReadBody);
            if (Coroutine)
            {
                Flow.prepareCoroutine(BodyBuilder, *RootBlock);
            }
            hir::MutableHirFuncBody MutableBody = BodyBuilder.sealBeforeFlow(RootBlock);
            INK_RETURN_IF(!Flow.analyzeFunction(MutableBody) || Session.diagEmitter().hardErrorCount() > ErrorsBeforeBody, Err);
            const hir::HirFuncBody* LoweredBody = BodyBuilder.finalizeAfterFlow(std::move(MutableBody));
            if (!EvalAttrs.empty() && LoweredBody != nullptr)
            {
                AttrResolver.recordAllowScopes(LoweredBody, EvalAttrs);
            }
            Session.registerLoweredBody({ClosureDef, Host, 0U, hir::SynthLifecycleTag::None}, LoweredBody);
            Session.recordClosureBody(Active->OwnerModule, LoweredBody);
        }

        // 7. Build HirMakeClosureExpr in the enclosing function.
        CheckedExprResult Out;
        Out.Type = ClosureType;
        Out.Category = hir::PlaceCategory::Rvalue;
        const auto* ClosureExpr = Active->Builder->buildMakeClosure(ClosureType, hir::HirDestination::none(), CaptureInits, Span);
        if (!EvalAttrs.empty() && ClosureExpr != nullptr)
        {
            AttrResolver.recordAllowScopes(ClosureExpr, EvalAttrs);
        }
        Out.Payload = ClosureExpr;
        if (Captures.empty() && !ComptimeOnly)
        {
            Out.ConstValue = Session.constValPool().intern(ComptimeValue::makeAggregate(ClosureType, {}));
        }
        return Out;
    }
} // namespace ink::sema
