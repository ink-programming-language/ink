#include "ink/sema/expand/decl_expander.h"

#include "ink/core/diagnostic/diagnostic.h"
#include "ink/core/name/module_names.h"
#include "ink/core/name/name_pool.h"
#include "ink/core/support/core_define.h"
#include "ink/core/support/macro_utils.h"
#include "ink/frontend/ast/ast_expr.h"
#include "ink/frontend/ast/ast_stmt.h"
#include "ink/sema/session/sema_services.h"
#include "ink/sema/comptime/comptime_value.h"
#include "ink/sema/diagnostics/lint_registry.h"
#include "ink/sema/diagnostics/sema_diag_emitter.h"
#include "ink/sema/diagnostics/sfinae_trap.h"
#include "ink/sema/expand/attribute_resolver.h"
#include "ink/sema/expand/quote_splice_engine.h"
#include "ink/sema/query/query_engine.h"
#include "ink/sema/resolve/builtin_names.h"
#include "ink/sema/resolve/extend_registry.h"
#include "ink/sema/resolve/hygiene_table.h"
#include "ink/sema/resolve/label_scope_stack.h"
#include "ink/sema/resolve/name_resolver.h"
#include "ink/sema/resolve/operator_protocol.h"
#include "ink/sema/resolve/qualified_path_util.h"
#include "ink/sema/session/module_interface.h"
#include "ink/sema/session/sem_decl.h"
#include "ink/sema/session/sema_context.h"
#include "ink/sema/session/sema_session.h"
#include "ink/sema/session/type_display.h"
#include "ink/sema/session/well_known_items.h"

#include <array>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace ink::sema
{
    struct ComptimeForResumeState
    {
            std::size_t NextIterationIndex = 0;
            std::uint64_t RetainedPrefixSteps = 0;
            AttemptDiagnostics RetainedPrefixDiags;
            bool TrackPrefixSegments = false;
    };

    bool expandSingleBaseType(SemaSession& Session, ExpansionBudget& Evaluator, const SemaServices* Services, ExpandedContainer& Record, ScopeId EvalScope, const frontend::ast::BaseType& Base, HygieneId BaseHygiene, std::span<const ExpansionPoint> Chain, core::SourceId Source)
    {
        const auto* Named = Base.Type != nullptr ? frontend::ast::dynCast<frontend::ast::NamedType>(Base.Type) : nullptr;
        const frontend::ast::SpliceExpr* Splice = (Named != nullptr && Named->Segments.size() == 1U) ? Named->Segments[0].splice() : nullptr;
        if (Splice == nullptr)
        {
            Record.ExpandedBases.push_back({&Base, BaseHygiene, Chain});
            return true;
        }
        std::optional<ComptimeValue> Val;
        QuoteSpliceEngine Engine(Session, &Evaluator);
        if (Splice->Substitution.isBound())
        {
            Val = Session.findBoundSpliceValue(Splice->Substitution, false);
        }
        else if (Services != nullptr && Splice->Inner != nullptr)
        {
            if (const auto ValId = Services->evaluateConstant(Splice->Inner, hir::TypeId{}, EvalScope, Source))
            {
                Val = Session.constValPool().get(*ValId);
            }
        }
        INK_RETURN_IF(!Val.has_value(), false);
        const ModuleId OwnerMod = Session.nameResolver().scope(Record.ContainerScope).OwnerModule;
        const auto AppendOneBaseValue = [&](const ComptimeValue& Elem, core::SourceRange Spn) -> bool
        {
            if (Elem.Kind == ComptimeValueKind::CodeFragment)
            {
                const CodeFragmentId FragId{Elem.BlobOrFragmentId};
                const CodeFragmentRecord* Frag = Engine.getFragment(FragId);
                if (Frag == nullptr)
                {
                    Session.diagEmitter().reportError<core::DiagnosticKind::SemaSpliceInvalidFragment>(Source, Spn, "Base", "code fragment not found");
                    return false;
                }
                if (Frag->SlotKind == frontend::ast::CodeSlotKind::Base)
                {
                    auto Spliced = Engine.spliceFragment(FragId, frontend::ast::CodeSlotKind::Base, BaseHygiene, OwnerMod, Splice->DollarTokenOrdinal, Source, Spn);
                    if (!Spliced)
                    {
                        Session.diagEmitter().emitErrorDiagnostic(std::move(Spliced.error()));
                        return false;
                    }
                    for (const auto& SubBaseItem : Spliced->Slot.BaseItems)
                    {
                        if (const auto* SubBase = SubBaseItem.base())
                        {
                            const auto* Stored = Session.syntheticAstContext().make<frontend::ast::BaseType>(*SubBase);
                            Record.ExpandedBases.push_back({Stored, Spliced->AppliedHygiene, Chain});
                        }
                    }
                    return true;
                }
                if (Frag->SlotKind == frontend::ast::CodeSlotKind::Type)
                {
                    auto Spliced = Engine.spliceFragment(FragId, frontend::ast::CodeSlotKind::Type, BaseHygiene, OwnerMod, Splice->DollarTokenOrdinal, Source, Spn);
                    if (!Spliced)
                    {
                        Session.diagEmitter().emitErrorDiagnostic(std::move(Spliced.error()));
                        return false;
                    }
                    const auto* Stored = Session.syntheticAstContext().make<frontend::ast::BaseType>(frontend::ast::BaseType{Spliced->Slot.Type, false, frontend::tokenizer::Token::InvalidPrePruneOrdinal, Spn});
                    Record.ExpandedBases.push_back({Stored, Spliced->AppliedHygiene, Chain});
                    return true;
                }
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaSpliceKindMismatch>(Source, Spn, "Base", std::string(frontend::ast::codeSlotKindName(Frag->SlotKind)));
                return false;
            }
            if (Elem.Kind == ComptimeValueKind::MetaType)
            {
                const CodeFragmentId SynthFrag = Session.reserveCodeFragment(std::nullopt);
                CodeFragmentRecord SynthRec;
                SynthRec.Id = SynthFrag;
                SynthRec.SlotKind = frontend::ast::CodeSlotKind::Type;
                SynthRec.PrimarySubstitutionOwner = Session.substitutionOwner(SynthFrag);
                SynthRec.OriginModule = OwnerMod;
                SynthRec.Source = Source;
                SynthRec.Span = Spn;
                SynthRec.DefinitionHygiene = BaseHygiene;
                SynthRec.Substitutions.push_back(CodeSubstitutionSlot{0U, false, false, Elem.Type, Session.constValPool().intern(Elem)});
                static_cast<void>(Session.finishCodeFragment(SynthFrag, std::move(SynthRec)));
                const auto* BoundSplice = Session.syntheticAstContext().make<frontend::ast::SpliceExpr>(nullptr, Spn, Splice->DollarTokenOrdinal, frontend::ast::QuoteSubstitution{Session.substitutionOwner(SynthFrag), 0U, &Session.syntheticAstContext()});
                const frontend::ast::TypeSegment Seg{BoundSplice, {}, Spn};
                const auto* NamedTy = Session.syntheticAstContext().make<frontend::ast::NamedType>(Session.syntheticAstContext().copySpan(std::span(&Seg, 1U)), Spn);
                const auto* Stored = Session.syntheticAstContext().make<frontend::ast::BaseType>(frontend::ast::BaseType{NamedTy, false, frontend::tokenizer::Token::InvalidPrePruneOrdinal, Spn});
                Record.ExpandedBases.push_back({Stored, BaseHygiene, Chain});
                return true;
            }
            Session.diagEmitter().reportError<core::DiagnosticKind::SemaSpliceKindMismatch>(Source, Spn, "Base", formatTypeName(Session, Elem.Type));
            return false;
        };

        if (Base.IsPackExpansion)
        {
            const auto& SeqTy = Session.typeTable().get(Val->Type);
            if ((SeqTy.Kind != hir::SemTypeKind::Array && SeqTy.Kind != hir::SemTypeKind::Slice && SeqTy.Kind != hir::SemTypeKind::Tuple) || Val->Kind != ComptimeValueKind::Aggregate)
            {
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaSpliceKindMismatch>(Source, Base.Span, "sequence of Base or type", formatTypeName(Session, Val->Type));
                return false;
            }
            bool AllOk = true;
            for (const ComptimeValue& Elem : Val->Elements)
            {
                AllOk &= AppendOneBaseValue(Elem, Base.Span);
            }
            return AllOk;
        }
        const auto& SingleTy = Session.typeTable().get(Val->Type);
        if (SingleTy.Kind == hir::SemTypeKind::Array || SingleTy.Kind == hir::SemTypeKind::Slice)
        {
            Session.diagEmitter().reportError<core::DiagnosticKind::SemaSpliceKindMismatch>(Source, Base.Span, "Base", formatTypeName(Session, Val->Type));
            return false;
        }
        return AppendOneBaseValue(*Val, Base.Span);
    }

    bool DeclExpander::expandBaseItems(ExpandedContainer& Record, ScopeId EvalScope, std::span<const frontend::ast::BaseItem> RawBases, HygieneId BaseHygiene, std::span<const ExpansionPoint> Chain, core::SourceId Source)
    {
        bool Ok = true;
        for (const auto& Item : RawBases)
        {
            if (Item.base() != nullptr)
            {
                Ok &= expandSingleBaseType(Session, Evaluator, Services, Record, EvalScope, *Item.base(), BaseHygiene, Chain, Source);
                continue;
            }
            const auto* CIf = Item.comptimeIf();
            if (CIf == nullptr)
            {
                continue;
            }
            if (Services == nullptr)
            {
                Ok = false;
                continue;
            }
            const auto EvalCond = [&](const frontend::ast::Expr* CondExpr) -> std::optional<bool>
            {
                const auto Val = Services->evaluateConstant(CondExpr, Session.typeTable().builtinBool(), EvalScope, Source);
                INK_RETURN_IF(!Val, std::nullopt);
                const auto& CV = Session.constValPool().get(*Val);
                INK_RETURN_IF(CV.Kind != ComptimeValueKind::Bool, std::nullopt);
                return CV.boolValue();
            };
            const auto ExpandBranch = [&](const frontend::ast::ComptimeBaseBranch& Branch)
            {
                if (Branch.isSpliceBlock())
                {
                    return expandBaseItems(Record, EvalScope, Branch.items(), BaseHygiene, Chain, Source);
                }
                if (const auto* Single = Branch.singleBase())
                {
                    return expandSingleBaseType(Session, Evaluator, Services, Record, EvalScope, *Single, BaseHygiene, Chain, Source);
                }
                return true;
            };
            const auto First = EvalCond(CIf->Condition);
            if (!First)
            {
                Ok = false;
                continue;
            }
            if (*First)
            {
                Ok &= ExpandBranch(CIf->ThenBranch);
                continue;
            }
            bool Matched = false;
            for (const auto& Elif : CIf->ElifBranches)
            {
                const auto Next = EvalCond(Elif.Condition);
                if (!Next)
                {
                    Ok = false;
                    Matched = true;
                    break;
                }
                if (*Next)
                {
                    Ok &= ExpandBranch(Elif.Branch);
                    Matched = true;
                    break;
                }
            }
            if (!Matched && CIf->ElseBranch.has_value())
            {
                Ok &= ExpandBranch(*CIf->ElseBranch);
            }
        }
        return Ok;
    }

    ExpandDeclControlResult DeclExpander::expandDeclList(ExpandedContainer& Record, ScopeId EvalScope, std::span<const frontend::ast::Decl* const> RawDecls, HygieneId BaseHygiene, std::span<const ExpansionPoint> Chain, bool InsideTemplateDef, LabelScopeStack& LocalLabels, std::uint32_t& NextLoopId, HygieneId CallSiteHygiene, ComptimeForResumeState* ForResume)
    {
        const ModuleId OwnerMod = Session.nameResolver().scope(Record.ContainerScope).OwnerModule;
        core::SourceId Source;
        if (const SourceModuleProvider* SrcMod = Session.getSourceModule(OwnerMod))
        {
            Source = SrcMod->sourceId();
        }
        else if (const SemDeclHeader* OwnerHdr = Session.findLoadedDeclHeader(Record.ContainerDef))
        {
            Source = OwnerHdr->Origin.Source;
        }
        const bool SelectTests = Record.Kind == DeclContainerKind::ModuleTopLevel && !Session.options().IsUnitTestBuild;
        const auto Aliases = SelectTests ? Imports.builtinAliases(OwnerMod) : BuiltinImportAliases{};

        const auto ResolveDynamicDeclName = [&](const frontend::ast::DynamicIdentExpr* DynExpr) -> std::optional<core::Name>
        {
            INK_RETURN_IF(DynExpr == nullptr, std::nullopt);
            QuoteSpliceEngine Engine(Session, &Evaluator);
            std::optional<ComptimeValue> Val;
            if (DynExpr->Substitution.isBound())
            {
                Val = Session.findBoundSpliceValue(DynExpr->Substitution, true);
            }
            else if (Services != nullptr && DynExpr->NameExpr != nullptr)
            {
                if (const auto ValId = Services->evaluateConstant(DynExpr->NameExpr, Session.typeTable().builtinString(), EvalScope, Source))
                {
                    Val = Session.constValPool().get(*ValId);
                }
            }
            INK_RETURN_IF(!Val.has_value(), std::nullopt);
            auto Res = Engine.resolveDynamicIdentValue(*Val, false, CallSiteHygiene.valid() ? CallSiteHygiene : BaseHygiene, Source, DynExpr->getSourceRange());
            if (!Res)
            {
                Session.diagEmitter().emitErrorDiagnostic(std::move(Res.error()));
                return std::nullopt;
            }
            return Res->Name;
        };

        const OrdinaryDeclRegistrationContext RegCtx{
            .Record = Record,
            .OwnerMod = OwnerMod,
            .Source = Source,
            .EvalScope = EvalScope,
            .BaseHygiene = BaseHygiene,
            .CallSiteHygiene = CallSiteHygiene,
            .Chain = Chain,
            .SelectTests = SelectTests,
            .Aliases = &Aliases,
            .DeferDynamicNames = false,
            .ResolveDynamicName = ResolveDynamicDeclName,
        };

        bool AnyError = false;
        for (const frontend::ast::Decl* DeclNode : RawDecls)
        {
            if (DeclNode == nullptr)
            {
                continue;
            }
            INK_RETURN_IF(Session.options().Cancel.isCancelled(), ExpandDeclControlResult{ExpandControlFlow::Error});

            if (InsideTemplateDef)
            {
                if (DeclNode->getKind() == frontend::ast::DeclKind::ComptimeIf || DeclNode->getKind() == frontend::ast::DeclKind::ComptimeFor || DeclNode->getKind() == frontend::ast::DeclKind::ComptimeBlock || DeclNode->getKind() == frontend::ast::DeclKind::Splice)
                {
                    Record.DeferredPendingDecls.push_back({DeclNode, Record.OrderedDecls.size()});
                }
                continue;
            }

            if (DeclNode->getKind() == frontend::ast::DeclKind::ComptimeIf)
            {
                const auto* CIf = frontend::ast::cast<frontend::ast::ComptimeDeclIf>(DeclNode);
                std::uint64_t AllowMask = 0U;
                ExtensionAllowState AllowExt;
                if (!CIf->Attributes.empty())
                {
                    const auto AttrSc = Record.Kind == DeclContainerKind::ModuleTopLevel ? AttributeScope::TopLevel : (Record.Kind == DeclContainerKind::LocalBlock ? AttributeScope::Local : AttributeScope::Member);
                    const auto EvalAttrs = AttrResolver.evalSyntaxNodeAttributes({}, EvalScope, CIf->Attributes, MetaTargetBit::ControlSyntax, AttrSc, false);
                    AllowMask = AttrResolver.collectAllowLintMask(EvalAttrs);
                    AllowExt = AttrResolver.collectExtensionAllows(EvalAttrs);
                }
                const AllowScopeGuard LintGuard(Session.lintScopes(), AllowMask, AllowExt);
                if (Services == nullptr)
                {
                    AnyError = true;
                    continue;
                }
                const auto EvalCond = [&](const frontend::ast::Expr* CondExpr) -> std::optional<bool>
                {
                    if (auto Error = Evaluator.consumeExpansionStep(Source, CondExpr->getSourceRange()))
                    {
                        Session.diagEmitter().emitErrorDiagnostic(std::move(*Error));
                        return std::nullopt;
                    }
                    const auto Val = Services->evaluateConstant(CondExpr, Session.typeTable().builtinBool(), EvalScope, Source);
                    INK_RETURN_IF(!Val, std::nullopt);
                    const auto& CV = Session.constValPool().get(*Val);
                    INK_RETURN_IF(CV.Kind != ComptimeValueKind::Bool, std::nullopt);
                    return CV.boolValue();
                };
                const auto RunBranch = [&](const frontend::ast::DeclSpliceBranch& Branch) -> ExpandDeclControlResult
                {
                    if (Branch.isSpliceDecl())
                    {
                        const frontend::ast::Decl* SplicePtr = Branch.spliceDecl();
                        return expandDeclList(Record, EvalScope, std::span(&SplicePtr, 1U), BaseHygiene, Chain, false, LocalLabels, NextLoopId, CallSiteHygiene);
                    }
                    return expandDeclList(Record, EvalScope, Branch.decls(), BaseHygiene, Chain, false, LocalLabels, NextLoopId, CallSiteHygiene);
                };
                const auto FirstCond = EvalCond(CIf->Condition);
                if (Session.queryEngine().hasPendingExpansionWait())
                {
                    return {ExpandControlFlow::Deferred};
                }
                if (!FirstCond)
                {
                    AnyError = true;
                    continue;
                }
                if (*FirstCond)
                {
                    const auto Ctrl = RunBranch(CIf->ThenBranch);
                    if (Ctrl.Flow == ExpandControlFlow::Break || Ctrl.Flow == ExpandControlFlow::Continue || Ctrl.Flow == ExpandControlFlow::Deferred)
                    {
                        return Ctrl;
                    }
                    AnyError |= Ctrl.Flow == ExpandControlFlow::Error;
                    continue;
                }
                bool Matched = false;
                for (const auto& Elif : CIf->ElifBranches)
                {
                    const auto NextCond = EvalCond(Elif.Condition);
                    if (Session.queryEngine().hasPendingExpansionWait())
                    {
                        return {ExpandControlFlow::Deferred};
                    }
                    if (!NextCond)
                    {
                        AnyError = true;
                        Matched = true;
                        break;
                    }
                    if (*NextCond)
                    {
                        Matched = true;
                        const auto Ctrl = RunBranch(Elif.Branch);
                        if (Ctrl.Flow == ExpandControlFlow::Break || Ctrl.Flow == ExpandControlFlow::Continue || Ctrl.Flow == ExpandControlFlow::Deferred)
                        {
                            return Ctrl;
                        }
                        AnyError |= Ctrl.Flow == ExpandControlFlow::Error;
                        break;
                    }
                }
                if (!Matched && CIf->ElseBranch.has_value())
                {
                    const auto Ctrl = RunBranch(*CIf->ElseBranch);
                    if (Ctrl.Flow == ExpandControlFlow::Break || Ctrl.Flow == ExpandControlFlow::Continue || Ctrl.Flow == ExpandControlFlow::Deferred)
                    {
                        return Ctrl;
                    }
                    AnyError |= Ctrl.Flow == ExpandControlFlow::Error;
                }
                continue;
            }

            if (DeclNode->getKind() == frontend::ast::DeclKind::Splice)
            {
                const auto* Splice = frontend::ast::cast<frontend::ast::SpliceDecl>(DeclNode);
                std::uint64_t AllowMask = 0U;
                ExtensionAllowState AllowExt;
                if (!Splice->Attributes.empty())
                {
                    const auto AttrSc = Record.Kind == DeclContainerKind::ModuleTopLevel ? AttributeScope::TopLevel : (Record.Kind == DeclContainerKind::LocalBlock ? AttributeScope::Local : AttributeScope::Member);
                    const auto EvalAttrs = AttrResolver.evalSyntaxNodeAttributes({}, EvalScope, Splice->Attributes, MetaTargetBit::ControlSyntax, AttrSc, false);
                    AllowMask = AttrResolver.collectAllowLintMask(EvalAttrs);
                    AllowExt = AttrResolver.collectExtensionAllows(EvalAttrs);
                }
                const AllowScopeGuard LintGuard(Session.lintScopes(), AllowMask, AllowExt);
                if (Services == nullptr || Splice->Splice == nullptr || Splice->Splice->Inner == nullptr)
                {
                    AnyError = true;
                    continue;
                }
                const frontend::ast::CodeSlotKind ExpectedSlot = Record.Kind == DeclContainerKind::InterfaceBody ? frontend::ast::CodeSlotKind::InterfaceMember : ((Record.Kind == DeclContainerKind::ModuleTopLevel || Record.Kind == DeclContainerKind::LocalBlock) ? frontend::ast::CodeSlotKind::Decl : frontend::ast::CodeSlotKind::TypeMember);
                QuoteSpliceEngine SpliceEngine(Session, &Evaluator);
                std::optional<ComptimeValue> SpliceVal;
                if (Splice->Splice->Substitution.isBound())
                {
                    SpliceVal = Session.findBoundSpliceValue(Splice->Splice->Substitution, false);
                    if (!SpliceVal.has_value())
                    {
                        Session.diagEmitter().reportError<core::DiagnosticKind::SemaSpliceInvalidFragment>(Source, Splice->getSourceRange(), frontend::ast::codeSlotKindName(ExpectedSlot), "substitution payload not found");
                        AnyError = true;
                        continue;
                    }
                }
                else
                {
                    const hir::TypeId ExpectedTy = Splice->IsPackExpansion ? hir::TypeId{} : Session.typeTable().builtinCodeFragment(ExpectedSlot);
                    const auto ValId = Services->evaluateConstant(Splice->Splice->Inner, ExpectedTy, EvalScope, Source);
                    if (Session.queryEngine().hasPendingExpansionWait())
                    {
                        return {ExpandControlFlow::Deferred};
                    }
                    if (!ValId)
                    {
                        AnyError = true;
                        continue;
                    }
                    SpliceVal = Session.constValPool().get(*ValId);
                }
                std::vector<CodeFragmentId> Frags;
                if (!Splice->IsPackExpansion)
                {
                    if (SpliceVal->Kind != ComptimeValueKind::CodeFragment)
                    {
                        Session.diagEmitter().reportError<core::DiagnosticKind::SemaSpliceKindMismatch>(Source, Splice->getSourceRange(), frontend::ast::codeSlotKindName(ExpectedSlot), formatTypeName(Session, SpliceVal->Type));
                        AnyError = true;
                        continue;
                    }
                    Frags.push_back(CodeFragmentId{SpliceVal->BlobOrFragmentId});
                }
                else
                {
                    const auto& SeqTy = Session.typeTable().get(SpliceVal->Type);
                    if ((SeqTy.Kind != hir::SemTypeKind::Array && SeqTy.Kind != hir::SemTypeKind::Slice && SeqTy.Kind != hir::SemTypeKind::Tuple) || SpliceVal->Kind != ComptimeValueKind::Aggregate)
                    {
                        Session.diagEmitter().reportError<core::DiagnosticKind::SemaSpliceKindMismatch>(Source, Splice->getSourceRange(), std::string("sequence of Code[") + std::string(frontend::ast::codeSlotKindName(ExpectedSlot)) + "]", formatTypeName(Session, SpliceVal->Type));
                        AnyError = true;
                        continue;
                    }
                    if (SpliceVal->IsArrayRepeat)
                    {
                        if (SeqTy.ArrayCount > 0U && !SpliceVal->Elements.empty())
                        {
                            const auto& Elem = SpliceVal->Elements.front();
                            if (Elem.Kind != ComptimeValueKind::CodeFragment)
                            {
                                Session.diagEmitter().reportError<core::DiagnosticKind::SemaSpliceKindMismatch>(Source, Splice->getSourceRange(), frontend::ast::codeSlotKindName(ExpectedSlot), formatTypeName(Session, Elem.Type));
                                AnyError = true;
                            }
                            else
                            {
                                Frags.assign(static_cast<std::size_t>(SeqTy.ArrayCount), CodeFragmentId{Elem.BlobOrFragmentId});
                            }
                        }
                    }
                    else
                    {
                        for (const auto& Elem : SpliceVal->Elements)
                        {
                            if (Elem.Kind != ComptimeValueKind::CodeFragment)
                            {
                                Session.diagEmitter().reportError<core::DiagnosticKind::SemaSpliceKindMismatch>(Source, Splice->getSourceRange(), frontend::ast::codeSlotKindName(ExpectedSlot), formatTypeName(Session, Elem.Type));
                                AnyError = true;
                                break;
                            }
                            Frags.push_back(CodeFragmentId{Elem.BlobOrFragmentId});
                        }
                    }
                }
                const std::uint32_t SpliceTokOrdinal = Splice->Splice->DollarTokenOrdinal;
                for (std::size_t FragIdx = 0U; FragIdx < Frags.size(); ++FragIdx)
                {
                    auto Spliced = SpliceEngine.spliceFragment(Frags[FragIdx], ExpectedSlot, BaseHygiene, OwnerMod, SpliceTokOrdinal, Source, Splice->getSourceRange());
                    if (!Spliced)
                    {
                        Session.diagEmitter().emitErrorDiagnostic(std::move(Spliced.error()));
                        AnyError = true;
                        continue;
                    }
                    std::vector<ExpansionPoint> SpliceChainVec(Chain.begin(), Chain.end());
                    SpliceChainVec.push_back(ExpansionPoint{ExpansionPointKind::Splice, OwnerMod, SpliceTokOrdinal, static_cast<std::uint32_t>(FragIdx)});
                    const auto SpliceChain = Session.hirArena().copySlice<ExpansionPoint>(SpliceChainVec);
                    const auto Ctrl = expandDeclList(Record, EvalScope, Spliced->Slot.Decls, Spliced->AppliedHygiene, SpliceChain, false, LocalLabels, NextLoopId, Spliced->CallSiteHygiene);
                    if (Ctrl.Flow == ExpandControlFlow::Break || Ctrl.Flow == ExpandControlFlow::Continue || Ctrl.Flow == ExpandControlFlow::Deferred)
                    {
                        return Ctrl;
                    }
                    AnyError |= Ctrl.Flow == ExpandControlFlow::Error;
                }
                continue;
            }

            if (DeclNode->getKind() == frontend::ast::DeclKind::ComptimeFor)
            {
                const auto* CFor = frontend::ast::cast<frontend::ast::ComptimeDeclFor>(DeclNode);
                std::uint64_t AllowMask = 0U;
                ExtensionAllowState AllowExt;
                if (!CFor->Attributes.empty())
                {
                    const auto AttrSc = Record.Kind == DeclContainerKind::ModuleTopLevel ? AttributeScope::TopLevel : (Record.Kind == DeclContainerKind::LocalBlock ? AttributeScope::Local : AttributeScope::Member);
                    const auto EvalAttrs = AttrResolver.evalSyntaxNodeAttributes({}, EvalScope, CFor->Attributes, MetaTargetBit::ControlSyntax, AttrSc, false);
                    AllowMask = AttrResolver.collectAllowLintMask(EvalAttrs);
                    AllowExt = AttrResolver.collectExtensionAllows(EvalAttrs);
                }
                const AllowScopeGuard LintGuard(Session.lintScopes(), AllowMask, AllowExt);
                if (Services == nullptr)
                {
                    AnyError = true;
                    continue;
                }
                const auto RunLoopBody = [&](ScopeId IterScope, std::span<const ExpansionPoint> IterChain) -> ExpandDeclControlResult
                {
                    if (CFor->Body.isSpliceDecl())
                    {
                        const frontend::ast::Decl* SplicePtr = CFor->Body.spliceDecl();
                        return expandDeclList(Record, IterScope, std::span(&SplicePtr, 1U), BaseHygiene, IterChain, false, LocalLabels, NextLoopId, CallSiteHygiene);
                    }
                    return expandDeclList(Record, IterScope, CFor->Body.decls(), BaseHygiene, IterChain, false, LocalLabels, NextLoopId, CallSiteHygiene);
                };
                const auto RunLoopBodyWithPrefixTracking = [&](std::size_t IterIdxVal, ScopeId IterScope, std::span<const ExpansionPoint> IterChain) -> ExpandDeclControlResult
                {
                    if (ForResume && IterIdxVal < ForResume->NextIterationIndex)
                    {
                        // Replaying the iterator rebuilds its state, but the
                        // skipped bodies and rebuilt header count exactly once.
                        if (IterIdxVal + 1U == ForResume->NextIterationIndex)
                        {
                            auto Checkpoint = Evaluator.saveBudget();
                            Checkpoint.ExpansionSteps = ForResume->RetainedPrefixSteps;
                            Evaluator.restoreBudget(Checkpoint);
                        }
                        return {ExpandControlFlow::Normal};
                    }
                    if (ForResume == nullptr || !ForResume->TrackPrefixSegments)
                    {
                        return RunLoopBody(IterScope, IterChain);
                    }
                    const std::size_t PrevDecls = Record.OrderedDecls.size();
                    const std::size_t PrevPositions = Record.DeclarationPositions.size();
                    const std::size_t PrevValidations = Record.ValidationItems.size();
                    const std::size_t PrevBases = Record.ExpandedBases.size();
                    const std::size_t PrevHeaders = Session.declHeaderCount(OwnerMod);
                    const std::size_t PrevExtends = Session.extendRegistry().ownedExtensionsOf(OwnerMod).size();

                    AttemptDiagnostics IterDiags;
                    AttemptScopeGuard IterGuard(Session.diagEmitter(), IterDiags);
                    const auto Ctrl = RunLoopBody(IterScope, IterChain);
                    if (Ctrl.Flow == ExpandControlFlow::Deferred || Session.queryEngine().hasPendingExpansionWait())
                    {
                        IterGuard.finish(AttemptDisposition::Discard);
                        for (std::size_t I = PrevDecls; I < Record.OrderedDecls.size(); ++I)
                        {
                            Session.nameResolver().removeDeclFromScope(Record.ContainerScope, Record.OrderedDecls[I]);
                        }
                        Record.OrderedDecls.resize(PrevDecls);
                        Record.DeclarationPositions.resize(PrevPositions);
                        Record.ValidationItems.resize(PrevValidations);
                        Record.ExpandedBases.resize(PrevBases);
                        Session.extendRegistry().rollbackOwnedExtensions(OwnerMod, PrevExtends);
                        Session.rollbackDeclHeaders(OwnerMod, PrevHeaders);
                        return {ExpandControlFlow::Deferred};
                    }
                    IterGuard.finish(AttemptDisposition::Retain);
                    ForResume->RetainedPrefixDiags.HardErrors += IterDiags.HardErrors;
                    ForResume->RetainedPrefixDiags.DeniedWarnings += IterDiags.DeniedWarnings;
                    for (core::Diagnostic& Entry : IterDiags.Entries)
                    {
                        ForResume->RetainedPrefixDiags.Entries.push_back(std::move(Entry));
                    }
                    if (Ctrl.Flow != ExpandControlFlow::Error)
                    {
                        ForResume->NextIterationIndex = IterIdxVal + 1U;
                        ForResume->RetainedPrefixSteps = Evaluator.saveBudget().ExpansionSteps;
                    }
                    return Ctrl;
                };

                ActiveLabelFrame Frame;
                Frame.Kind = LabelTargetKind::ComptimeForSplice;
                Frame.Label = CFor->Label.isIdentifier() ? CFor->Label.identifier() : core::NAME_None;
                Frame.LabelHygiene = BaseHygiene;
                if (CFor->Label.isDynamicIdent())
                {
                    const auto Label = ResolveDynamicDeclName(CFor->Label.dynamicIdent());
                    INK_RETURN_IF(!Label, ExpandDeclControlResult{ExpandControlFlow::Error});
                    Frame.Label = *Label;
                    Frame.LabelHygiene = CallSiteHygiene.valid() ? CallSiteHygiene : BaseHygiene;
                }
                Frame.LoopOrSwitchId = ++NextLoopId;
                Frame.Source = Source;
                Frame.Span = CFor->Label.valid() ? CFor->Label.Span : CFor->getSourceRange();
                if (!LocalLabels.pushTarget(Frame, Session.diagEmitter(), Session.hygieneTable()))
                {
                    AnyError = true;
                    continue;
                }
                ExpandDeclControlResult Exit;
                std::uint32_t Index = 0U;
                const bool Ok = Services->ExpandDeclarationFor(CFor->Header, EvalScope, BaseHygiene, Source, [&](ScopeId IterScope)
                                                               {
                                                                   std::vector<ExpansionPoint> Path(Chain.begin(), Chain.end());
                                                                   const auto Iteration = Index++;
                                                                   Path.push_back({ExpansionPointKind::ComptimeForIter, OwnerMod, CFor->ForTokenOrdinal, Iteration});
                                                                   const auto Ctrl = RunLoopBodyWithPrefixTracking(Iteration, IterScope, Session.hirArena().copySlice<ExpansionPoint>(Path));
                                                                   if ((Ctrl.Flow == ExpandControlFlow::Break || Ctrl.Flow == ExpandControlFlow::Continue) && Ctrl.LoopId == Frame.LoopOrSwitchId)
                                                                   {
                                                                       return Ctrl.Flow == ExpandControlFlow::Continue;
                                                                   }
                                                                   Exit = Ctrl;
                                                                   return Ctrl.Flow == ExpandControlFlow::Normal;
                                                               });
                LocalLabels.pop();
                INK_RETURN_IF(Session.queryEngine().hasPendingExpansionWait(), ExpandDeclControlResult{ExpandControlFlow::Deferred});
                INK_RETURN_IF(Exit.Flow != ExpandControlFlow::Normal, Exit);
                AnyError |= !Ok;
                continue;
            }

            if (DeclNode->getKind() == frontend::ast::DeclKind::ComptimeBreak || DeclNode->getKind() == frontend::ast::DeclKind::ComptimeContinue)
            {
                const bool IsCont = DeclNode->getKind() == frontend::ast::DeclKind::ComptimeContinue;
                const auto& Label = IsCont ? frontend::ast::cast<frontend::ast::ComptimeContinueDecl>(DeclNode)->Label : frontend::ast::cast<frontend::ast::ComptimeBreakDecl>(DeclNode)->Label;
                core::Name OptLabel = Label.isIdentifier() ? Label.identifier() : core::NAME_None;
                HygieneId UseHygiene = BaseHygiene;
                if (Label.isDynamicIdent())
                {
                    const auto Name = ResolveDynamicDeclName(Label.dynamicIdent());
                    INK_RETURN_IF(!Name, ExpandDeclControlResult{ExpandControlFlow::Error});
                    OptLabel = *Name;
                    UseHygiene = CallSiteHygiene.valid() ? CallSiteHygiene : BaseHygiene;
                }
                const auto Resolved = LocalLabels.resolveBreakOrContinue(true, IsCont, OptLabel, UseHygiene, Source, DeclNode->getSourceRange(), Session.hygieneTable());
                if (!Resolved)
                {
                    Session.diagEmitter().emitErrorDiagnostic(Resolved.error());
                    return {ExpandControlFlow::Error};
                }
                return {IsCont ? ExpandControlFlow::Continue : ExpandControlFlow::Break, (*Resolved)->LoopOrSwitchId};
            }

            if (DeclNode->getKind() == frontend::ast::DeclKind::ComptimeBlock)
            {
                const auto* BlockDecl = frontend::ast::cast<frontend::ast::ComptimeBlockDecl>(DeclNode);
                std::uint64_t AllowMask = 0U;
                if (!BlockDecl->Attributes.empty())
                {
                    const auto AttrSc = Record.Kind == DeclContainerKind::ModuleTopLevel ? AttributeScope::TopLevel : (Record.Kind == DeclContainerKind::LocalBlock ? AttributeScope::Local : AttributeScope::Member);
                    const auto EvalAttrs = AttrResolver.evalSyntaxNodeAttributes({}, EvalScope, BlockDecl->Attributes, MetaTargetBit::ControlSyntax, AttrSc, false);
                    AllowMask = AttrResolver.collectAllowLintMask(EvalAttrs);
                }
                const auto* Pos = Session.allocateDeclPosition({nullptr, static_cast<std::uint32_t>(Record.OrderedDecls.size() + Record.ValidationItems.size())});
                StaticValidationItem Item;
                Item.BlockAst = BlockDecl;
                Item.Source = Source;
                Item.TargetDeclDef = Record.ContainerDef;
                Item.Position = Pos;
                Item.LexicalScope = EvalScope;
                Item.Hygiene = BaseHygiene;
                Item.InheritedAllowLintMask = Session.lintScopes().currentEffectiveMask() | AllowMask;
                Item.ExpansionChain = Chain;
                Record.ValidationItems.push_back(Session.allocateValidationItem(std::move(Item)));
                continue;
            }

            // Ordinary declaration produced by comptime if / comptime for / splice / dynamic-name expansion.
            const ExpandControlFlow RegFlow = registerOrdinaryDecl(RegCtx, DeclNode);
            INK_RETURN_IF(RegFlow == ExpandControlFlow::Deferred, ExpandDeclControlResult{ExpandControlFlow::Deferred});
            AnyError |= RegFlow == ExpandControlFlow::Error;
        }
        return {AnyError ? ExpandControlFlow::Error : ExpandControlFlow::Normal};
    }

    namespace
    {
        void collectStaticNamesFromDecls(std::span<const frontend::ast::Decl* const> Decls, PendingExpansionMask& Mask)
        {
            for (const frontend::ast::Decl* D : Decls)
            {
                if (D == nullptr)
                {
                    continue;
                }
                switch (D->getKind())
                {
                case frontend::ast::DeclKind::Func:
                    {
                        const auto* Fn = frontend::ast::cast<frontend::ast::FuncDecl>(D);
                        if (Fn->Name.isIdentifier())
                        {
                            Mask.KnownStaticNames.insert(Fn->Name.identifier());
                        }
                        else if (Fn->Name.isDynamicIdent())
                        {
                            Mask.HasWildcardSpliceOrDynamic = true;
                        }
                        break;
                    }
                case frontend::ast::DeclKind::Var:
                    {
                        const auto* Var = frontend::ast::cast<frontend::ast::VarDecl>(D);
                        for (const auto& B : Var->Bindings)
                        {
                            const auto* BN = B.Target ? B.Target->name() : nullptr;
                            if (BN && BN->isIdentifier())
                            {
                                Mask.KnownStaticNames.insert(BN->identifier());
                            }
                            else if (BN && BN->isDynamicIdent())
                            {
                                Mask.HasWildcardSpliceOrDynamic = true;
                            }
                        }
                        break;
                    }
                case frontend::ast::DeclKind::CompositeType:
                    {
                        const auto* Comp = frontend::ast::cast<frontend::ast::CompositeTypeDecl>(D);
                        if (Comp->Name.isIdentifier())
                        {
                            Mask.KnownStaticNames.insert(Comp->Name.identifier());
                        }
                        else if (Comp->Name.isDynamicIdent())
                        {
                            Mask.HasWildcardSpliceOrDynamic = true;
                        }
                        break;
                    }
                case frontend::ast::DeclKind::Interface:
                    {
                        const auto* Iface = frontend::ast::cast<frontend::ast::InterfaceDecl>(D);
                        if (Iface->Name.isIdentifier())
                        {
                            Mask.KnownStaticNames.insert(Iface->Name.identifier());
                        }
                        else if (Iface->Name.isDynamicIdent())
                        {
                            Mask.HasWildcardSpliceOrDynamic = true;
                        }
                        break;
                    }
                case frontend::ast::DeclKind::TypeAlias:
                    {
                        const auto* Alias = frontend::ast::cast<frontend::ast::TypeAliasDecl>(D);
                        if (Alias->Name.isIdentifier())
                        {
                            Mask.KnownStaticNames.insert(Alias->Name.identifier());
                        }
                        else if (Alias->Name.isDynamicIdent())
                        {
                            Mask.HasWildcardSpliceOrDynamic = true;
                        }
                        break;
                    }
                case frontend::ast::DeclKind::EnumCase:
                    {
                        const auto* Case = frontend::ast::cast<frontend::ast::EnumCaseDecl>(D);
                        for (const auto& V : Case->Variants)
                        {
                            if (V.Name.isIdentifier())
                            {
                                Mask.KnownStaticNames.insert(V.Name.identifier());
                            }
                            else if (V.Name.isDynamicIdent())
                            {
                                Mask.HasWildcardSpliceOrDynamic = true;
                            }
                        }
                        break;
                    }
                case frontend::ast::DeclKind::ComptimeIf:
                    {
                        const auto* CIf = frontend::ast::cast<frontend::ast::ComptimeDeclIf>(D);
                        const auto VisitBranch = [&](const frontend::ast::DeclSpliceBranch& B)
                        {
                            if (B.isSpliceDecl())
                            {
                                Mask.HasWildcardSpliceOrDynamic = true;
                            }
                            else
                            {
                                collectStaticNamesFromDecls(B.decls(), Mask);
                            }
                        };
                        VisitBranch(CIf->ThenBranch);
                        for (const auto& Elif : CIf->ElifBranches)
                        {
                            VisitBranch(Elif.Branch);
                        }
                        if (CIf->ElseBranch.has_value())
                        {
                            VisitBranch(*CIf->ElseBranch);
                        }
                        break;
                    }
                case frontend::ast::DeclKind::ComptimeFor:
                    {
                        const auto* CFor = frontend::ast::cast<frontend::ast::ComptimeDeclFor>(D);
                        if (CFor->Body.isSpliceDecl())
                        {
                            Mask.HasWildcardSpliceOrDynamic = true;
                        }
                        else
                        {
                            collectStaticNamesFromDecls(CFor->Body.decls(), Mask);
                        }
                        break;
                    }
                case frontend::ast::DeclKind::Splice:
                    Mask.HasWildcardSpliceOrDynamic = true;
                    break;
                case frontend::ast::DeclKind::ComptimeBlock:
                    break;
                default:
                    break;
                }
            }
        }
    } // namespace

    bool DeclExpander::expandWorkItemsToFixedPoint(std::span<PendingContainerEntry> Containers, std::span<const ModuleId> SccModules, ExpansionPass Pass)
    {
        const auto Select = [&](const frontend::ast::Decl* Decl, ScopeId Scope)
        {
            using namespace frontend::ast;
            INK_RETURN_IF(Pass == ExpansionPass::All, true);
            INK_RETURN_IF(Pass == ExpansionPass::MetaDeclarations, Decl->getKind() == DeclKind::Attribute || Decl->getKind() == DeclKind::Decorator);
            // Control declarations stay deferred by the two-phase rules. Each
            // queued binding or variant below has a single dynamic name.
            const Expr* ExprToEvaluate = nullptr;
            switch (Decl->getKind())
            {
            case DeclKind::Splice:
                ExprToEvaluate = cast<SpliceDecl>(Decl)->Splice->Inner;
                break;
            case DeclKind::Var:
                ExprToEvaluate = cast<VarDecl>(Decl)->Bindings.front().Target->name()->dynamicIdent()->NameExpr;
                break;
            case DeclKind::EnumCase:
                ExprToEvaluate = cast<EnumCaseDecl>(Decl)->Variants.front().Name.dynamicIdent()->NameExpr;
                break;
            case DeclKind::Func:
                ExprToEvaluate = cast<FuncDecl>(Decl)->Name.dynamicIdent()->NameExpr;
                break;
            case DeclKind::CompositeType:
                ExprToEvaluate = cast<CompositeTypeDecl>(Decl)->Name.dynamicIdent()->NameExpr;
                break;
            case DeclKind::TypeAlias:
                ExprToEvaluate = cast<TypeAliasDecl>(Decl)->Name.dynamicIdent()->NameExpr;
                break;
            case DeclKind::Interface:
                ExprToEvaluate = cast<InterfaceDecl>(Decl)->Name.dynamicIdent()->NameExpr;
                break;
            default:
                return false;
            }
            return !referencesTemplateParameter(Session, ExprToEvaluate, Scope);
        };
        struct WorkItem
        {
                std::uint32_t ProducerIndex = 0;
                std::size_t ContainerIdx = 0;
                const frontend::ast::Decl* AstDecl = nullptr;
                ScopeId ContainerScope;
                core::SourceId Source;
                core::SourceRange Span;
                PendingExpansionMask Mask;
                ComptimeForResumeState Resume;
                ExpansionWaitRecord LastWait;
                std::size_t BeforeStaticIndex = 0;
                std::vector<std::variant<hir::DefId, const StaticValidationItem*>> Output;
                bool Completed = false;
                bool KeepDeferred = false;
                bool Failed = false;
        };

        struct ContainerSnapshot
        {
                std::size_t OrderedDecls = 0;
                std::size_t DeclarationPositions = 0;
                std::size_t ValidationItems = 0;
                std::size_t ExpandedBases = 0;
                std::size_t DeclHeaders = 0;
                std::size_t OwnedExtends = 0;
        };

        std::vector<WorkItem> Items;
        // A mounted decorator may already have appended blocks to the queue's
        // tail before the first pending item runs. Keep their original anchors
        // apart from the blocks emitted by individual pending work items.
        std::vector<std::vector<const StaticValidationItem*>> TailValidations(Containers.size());
        for (std::size_t CIdx = 0U; CIdx < Containers.size(); ++CIdx)
        {
            PendingContainerEntry& Cont = Containers[CIdx];
            if (Cont.Record == nullptr || Cont.Record->DeferredPendingDecls.empty())
            {
                continue;
            }
            const core::SourceId Src = Cont.SrcMod != nullptr ? Cont.SrcMod->sourceId() : core::SourceId{};
            TailValidations[CIdx] = std::move(Cont.Record->ValidationItems);
            Cont.Record->ValidationItems.clear();
            auto Deferred = std::move(Cont.Record->DeferredPendingDecls);
            Cont.Record->DeferredPendingDecls.clear();
            for (const auto& [D, BeforeStaticIndex] : Deferred)
            {
                if (D == nullptr)
                {
                    continue;
                }
                WorkItem Item;
                Item.ProducerIndex = static_cast<std::uint32_t>(Items.size());
                Item.ContainerIdx = CIdx;
                Item.AstDecl = D;
                Item.BeforeStaticIndex = BeforeStaticIndex;
                Item.ContainerScope = Cont.Record->ContainerScope;
                Item.Source = Src;
                Item.Span = D->getSourceRange();
                if (!Select(D, Item.ContainerScope))
                {
                    Item.KeepDeferred = true;
                    Item.Completed = true;
                    Items.push_back(std::move(Item));
                    continue;
                }
                Item.Mask.ProducerIndex = Item.ProducerIndex;
                collectStaticNamesFromDecls(std::span(&D, 1U), Item.Mask);
                if (!Item.Mask.KnownStaticNames.empty() || Item.Mask.HasWildcardSpliceOrDynamic)
                {
                    Session.nameResolver().registerPendingExpansion(Item.ContainerScope, Item.Mask);
                }
                Items.push_back(std::move(Item));
            }
        }
        INK_RETURN_IF(Items.empty(), true);

        const auto SnapshotOf = [&](const PendingContainerEntry& Cont) -> ContainerSnapshot
        {
            return ContainerSnapshot{Cont.Record->OrderedDecls.size(), Cont.Record->DeclarationPositions.size(), Cont.Record->ValidationItems.size(), Cont.Record->ExpandedBases.size(), Session.declHeaderCount(Cont.ModId), Session.extendRegistry().ownedExtensionsOf(Cont.ModId).size()};
        };

        // Retain only committed segments. A suspended loop can resume after a different producer has run.
        const auto RetainOutput = [&](WorkItem& Item, const ContainerSnapshot& Before)
        {
            const auto& Record = *Containers[Item.ContainerIdx].Record;
            std::size_t Decl = Before.OrderedDecls;
            for (std::size_t V = Before.ValidationItems; V < Record.ValidationItems.size(); ++V)
            {
                const auto* Block = Record.ValidationItems[V];
                while (Decl < Record.OrderedDecls.size() && Decl + V < *Block->Position->ExpandedOrder)
                {
                    Item.Output.emplace_back(Record.OrderedDecls[Decl++]);
                }
                Item.Output.emplace_back(Block);
            }
            for (; Decl < Record.OrderedDecls.size(); ++Decl)
            {
                Item.Output.emplace_back(Record.OrderedDecls[Decl]);
            }
        };

        const auto RollbackTo = [&](PendingContainerEntry& Cont, const ContainerSnapshot& Snap)
        {
            for (std::size_t I = Snap.OrderedDecls; I < Cont.Record->OrderedDecls.size(); ++I)
            {
                Session.nameResolver().removeDeclFromScope(Cont.Record->ContainerScope, Cont.Record->OrderedDecls[I]);
            }
            Cont.Record->OrderedDecls.resize(Snap.OrderedDecls);
            Cont.Record->DeclarationPositions.resize(Snap.DeclarationPositions);
            Cont.Record->ValidationItems.resize(Snap.ValidationItems);
            Cont.Record->ExpandedBases.resize(Snap.ExpandedBases);
            Session.extendRegistry().rollbackOwnedExtensions(Cont.ModId, Snap.OwnedExtends);
            Session.rollbackDeclHeaders(Cont.ModId, Snap.DeclHeaders);
        };

        const auto NotifyAdded = [&](PendingContainerEntry& Cont, std::size_t PrevDeclCount) -> bool
        {
            bool Ok = evaluateDeclarationAttributes(*Cont.Record, PrevDeclCount);
            if (Cont.Record->OrderedDecls.size() > PrevDeclCount && Cont.Record->InstanceKey == nullptr)
            {
                if (Cont.Record->Kind == DeclContainerKind::ModuleTopLevel)
                {
                    std::unordered_set<core::Name> AddedNames;
                    for (std::size_t I = PrevDeclCount; I < Cont.Record->OrderedDecls.size(); ++I)
                    {
                        if (const auto* Hdr = Session.findLoadedDeclHeader(Cont.Record->OrderedDecls[I]); Hdr && Hdr->Name != core::NAME_None)
                        {
                            AddedNames.insert(Hdr->Name);
                        }
                    }
                    const auto& Syms = Session.nameResolver().scope(Cont.Record->ContainerScope).Symbols;
                    for (const core::Name Added : AddedNames)
                    {
                        std::vector<hir::DefId> ExistingOverloads;
                        if (const auto It = Syms.find(Added); It != Syms.end())
                        {
                            for (const auto& Entry : It->second)
                            {
                                ExistingOverloads.push_back(Entry.Def);
                            }
                        }
                        Session.queryEngine().invalidateQueriesForAddedName(Cont.ModId, Added, ExistingOverloads);
                    }
                }
                if (!SccModules.empty())
                {
                    static_cast<void>(Imports.rebindModuleSccImports(SccModules, false));
                }
            }
            return Ok;
        };

        const auto RunItemOnce = [&](WorkItem& Item, bool TrackPrefixSegments, ExpandedContainer* Output = nullptr) -> ExpandDeclControlResult
        {
            PendingContainerEntry& Cont = Containers[Item.ContainerIdx];
            LabelScopeStack LocalLabels;
            std::uint32_t NextLoopId = 0U;
            Item.Resume.TrackPrefixSegments = TrackPrefixSegments && Item.AstDecl->getKind() == frontend::ast::DeclKind::ComptimeFor;
            const auto Before = Evaluator.saveBudget();
            const auto FirstOutput = Cont.Record->OrderedDecls.size();
            Evaluator.beginExpansionBudgetScope();
            const auto Control = expandDeclList(Output ? *Output : *Cont.Record, Cont.Record->ContainerScope, std::span(&Item.AstDecl, 1U), Cont.BaseHygiene, Cont.Chain, false, LocalLabels, NextLoopId, {}, &Item.Resume);
            const auto Used = Evaluator.endExpansionBudgetScope();
            if (!TrackPrefixSegments || Control.Flow == ExpandControlFlow::Deferred || Session.queryEngine().hasPendingExpansionWait())
            {
                Evaluator.restoreBudget(Before);
            }
            else
            {
                const auto RetainSteps = [&](hir::DefId Def)
                {
                    const auto* Header = Session.findLoadedDeclHeader(Def);
                    if (Header && !Header->Origin.ExpansionChain.empty())
                    {
                        const auto& Root = Header->Origin.ExpansionChain.front();
                        ChainSteps[{Root.OriginModule.Index, Root.PrePruneTokenOrdinal, Cont.Record->InstanceKey}] = Used;
                    }
                };
                for (const auto& Prefix : Item.Output)
                {
                    if (const auto* Def = std::get_if<hir::DefId>(&Prefix))
                    {
                        RetainSteps(*Def);
                    }
                }
                for (auto I = FirstOutput; I < Cont.Record->OrderedDecls.size(); ++I)
                {
                    RetainSteps(Cont.Record->OrderedDecls[I]);
                }
            }
            return Control;
        };

        if (!SccModules.empty())
        {
            static_cast<void>(Imports.rebindModuleSccImports(SccModules, false));
        }

        bool AllOk = true;
        while (true)
        {
            INK_RETURN_IF(Session.options().Cancel.isCancelled(), false);
            bool MadeProgress = false;
            std::vector<std::size_t> Remaining;
            for (std::size_t I = 0U; I < Items.size(); ++I)
            {
                if (!Items[I].Completed && !Items[I].Failed)
                {
                    Remaining.push_back(I);
                }
            }
            if (Remaining.empty())
            {
                break;
            }

            // Phase A: normal fixed-point progress pass.
            for (const std::size_t Idx : Remaining)
            {
                INK_RETURN_IF(Session.options().Cancel.isCancelled(), false);
                WorkItem& Item = Items[Idx];
                PendingContainerEntry& Cont = Containers[Item.ContainerIdx];
                const ContainerSnapshot Snap = SnapshotOf(Cont);
                const ExpansionQueryScope Active(Cont.Query);
                const std::size_t PrevIterCount = Item.Resume.NextIterationIndex;

                ExpansionDeferTrap DeferTrap(Session.queryEngine());
                AttemptDiagnostics AttemptDiags;
                AttemptScopeGuard DiagGuard(Session.diagEmitter(), AttemptDiags);
                const ExpandDeclControlResult Ctrl = RunItemOnce(Item, true);

                if (Ctrl.Flow == ExpandControlFlow::Deferred || DeferTrap.hasPendingWait())
                {
                    DiagGuard.finish(AttemptDisposition::Discard);
                    if (Item.AstDecl->getKind() != frontend::ast::DeclKind::ComptimeFor || Item.Resume.NextIterationIndex == PrevIterCount)
                    {
                        RollbackTo(Cont, Snap);
                    }
                    else
                    {
                        RetainOutput(Item, Snap);
                    }
                    Item.LastWait = DeferTrap.takeWaitRecord();
                    continue;
                }

                Session.nameResolver().removePendingExpansion(Item.ContainerScope, Item.ProducerIndex);
                DiagGuard.finish(AttemptDisposition::Retain);
                Session.diagEmitter().finishAttempt(Item.Resume.RetainedPrefixDiags, AttemptDisposition::Commit);
                Session.diagEmitter().finishAttempt(AttemptDiags, AttemptDisposition::Commit);
                RetainOutput(Item, Snap);
                const bool AttrOk = NotifyAdded(Cont, Snap.OrderedDecls);
                const bool Ok = Ctrl.Flow != ExpandControlFlow::Error && AttrOk;
                Item.Completed = Ok;
                Item.Failed = !Ok;
                AllOk &= Ok;
                MadeProgress = true;
            }

            if (MadeProgress)
            {
                continue;
            }

            // Phase B: zero-progress round with remaining blocked items -> Speculative Recheck (arch-sema-expansion-recheck).
            struct TrialResult
            {
                    ContainerSnapshot Before;
                    std::vector<SpeculativeLookupObservation> Reads;
            };

            const auto Probe = [&](WorkItem& Work, ExpandedContainer* Output, std::vector<SpeculativeLookupObservation>& Reads)
            {
                SpeculativeTrialGuard TrialGuard(Session.queryEngine());
                SpeculativeLookupObserverGuard Observer(Session.nameResolver(), Reads);
                CandidateDiagnostics Effects;
                CandidateEffectScope Candidate(Session.diagEmitter(), Effects);
                AttemptDiagnostics Attempt;
                AttemptScopeGuard Guard(Session.diagEmitter(), Attempt);
                const auto Ctrl = RunItemOnce(Work, false, Output);
                const bool Ok = Ctrl.Flow != ExpandControlFlow::Error && !Attempt.HardErrors;
                Guard.finish(AttemptDisposition::Discard);
                Session.queryEngine().discardCandidateEffects(Effects);
                return Ok;
            };
            std::unordered_map<std::size_t, std::vector<std::size_t>> AffectedBy;
            std::vector<std::size_t> StableItems;
            std::vector<std::size_t> SucceededItems;
            {
                // Keep provisional symbols visible until *all* producers have
                // reached a fixed point. A blocked producer may itself introduce
                // a better overload once another producer has supplied its input.
                SuspendPendingExpansionsGuard SuspendGuard(Session.nameResolver());
                std::unordered_map<std::size_t, TrialResult> Trials;
                std::unordered_map<hir::DefId, std::size_t, hir::DefIdHash> Producers;
                std::unordered_map<core::Name, std::vector<std::size_t>> ByName;
                std::vector<std::size_t> Extensions;
                const auto Rebind = [&]()
                {
                    if (!SccModules.empty())
                    {
                        static_cast<void>(Imports.rebindModuleSccImports(SccModules, false));
                    }
                };
                while (Trials.size() < Remaining.size() && !Session.options().Cancel.isCancelled())
                {
                    const auto Previous = Trials.size();
                    for (const auto Idx : Remaining)
                    {
                        if (Trials.contains(Idx))
                        {
                            continue;
                        }
                        auto& Item = Items[Idx];
                        auto& Cont = Containers[Item.ContainerIdx];
                        TrialResult Trial;
                        Trial.Before = SnapshotOf(Cont);
                        if (!Probe(Item, nullptr, Trial.Reads))
                        {
                            RollbackTo(Cont, Trial.Before);
                            continue;
                        }
                        for (std::size_t D = Trial.Before.OrderedDecls; D < Cont.Record->OrderedDecls.size(); ++D)
                        {
                            const auto Def = Cont.Record->OrderedDecls[D];
                            Producers.emplace(Def, Idx);
                            if (const auto* Header = Session.findLoadedDeclHeader(Def))
                            {
                                if (Header->Kind == SemDeclKind::Extend)
                                {
                                    Extensions.push_back(Idx);
                                }
                                else if (Header->Name != core::NAME_None)
                                {
                                    ByName[Header->Name].push_back(Idx);
                                }
                            }
                        }
                        Trials.emplace(Idx, std::move(Trial));
                        SucceededItems.push_back(Idx);
                    }
                    if (Trials.size() == Previous)
                    {
                        break;
                    }
                    Rebind();
                }

                for (const auto Idx : SucceededItems)
                {
                    const auto& Reads = Trials.at(Idx).Reads;
                    auto& Edges = AffectedBy[Idx];
                    const auto AddDependency = [&](hir::DefId Def)
                    {
                        if (const auto It = Producers.find(Def); It != Producers.end() && It->second != Idx)
                        {
                            Edges.push_back(It->second);
                        }
                    };
                    bool NeedsReplay = !Extensions.empty();
                    for (const auto& Read : Reads)
                    {
                        NeedsReplay |= ByName.contains(Read.Name);
                        if (Read.Selected.valid())
                        {
                            AddDependency(Read.Selected);
                        }
                        else
                        {
                            for (const auto Def : Read.Decls)
                            {
                                AddDependency(Def);
                            }
                        }
                    }
                    if (NeedsReplay)
                    {
                        // The child isolates the replay's own output while preserving
                        // the original lexical use site and all provisional names.
                        auto& Input = Items[Idx];
                        auto& Cont = Containers[Input.ContainerIdx];
                        ExpandedContainer Output;
                        Output.Kind = Cont.Record->Kind;
                        Output.InstanceKey = Cont.Record->InstanceKey;
                        Output.ContainerDef = Cont.Record->ContainerDef;
                        Output.ContainerScope = Session.nameResolver().createScope(Input.ContainerScope, Cont.ModId, Session.nameResolver().scope(Input.ContainerScope).Kind, Output.ContainerDef);
                        PendingContainerEntry Temp = Cont;
                        Temp.Record = &Output;
                        const auto Before = SnapshotOf(Temp);
                        std::vector<SpeculativeLookupObservation> Replayed;
                        const bool Ok = Probe(Input, &Output, Replayed);
                        RollbackTo(Temp, Before);

                        // Match every occurrence in use order. An unchanged call
                        // of the same name must not hide another call's new winner.
                        auto Next = Replayed.begin();
                        for (const auto& Read : Reads)
                        {
                            const auto Candidates = ByName.find(Read.Name);
                            if (Candidates == ByName.end() && Extensions.empty())
                            {
                                continue;
                            }
                            Next = std::find_if(Next, Replayed.end(), [&](const SpeculativeLookupObservation& Result)
                                                {
                                                    return Result.Name == Read.Name && Result.QualifiedModule == Read.QualifiedModule;
                                                });
                            const bool Same = Next != Replayed.end() && (Read.Selected.valid() ? Read.Selected == Next->Selected && Read.Instance == Next->Instance : Next->Kind == Read.Kind && Next->Decls == Read.Decls);
                            if (Same)
                            {
                                ++Next;
                                continue;
                            }
                            if (Ok && Next != Replayed.end() && Next->Selected.valid() && Producers.contains(Next->Selected))
                            {
                                Edges.push_back(Producers.at(Next->Selected));
                            }
                            else
                            {
                                if (Candidates != ByName.end())
                                {
                                    Edges.insert(Edges.end(), Candidates->second.begin(), Candidates->second.end());
                                }
                                Edges.insert(Edges.end(), Extensions.begin(), Extensions.end());
                            }
                            break;
                        }
                    }
                    if (Edges.empty())
                    {
                        StableItems.push_back(Idx);
                    }
                }
                // Snapshots are nested across both containers and modules.
                for (auto It = SucceededItems.rbegin(); It != SucceededItems.rend(); ++It)
                {
                    RollbackTo(Containers[Items[*It].ContainerIdx], Trials.at(*It).Before);
                }
                Rebind();
            }
            INK_RETURN_IF(Session.options().Cancel.isCancelled(), false);

            // Case 1: Commit stable items (whose lookups are unaffected by any other pending item's products).
            if (!StableItems.empty())
            {
                for (const std::size_t Idx : StableItems)
                {
                    WorkItem& Item = Items[Idx];
                    PendingContainerEntry& Cont = Containers[Item.ContainerIdx];
                    const ContainerSnapshot Snap = SnapshotOf(Cont);
                    const ExpansionQueryScope Active(Cont.Query);
                    AttemptDiagnostics FinalAttempt;
                    {
                        SuspendPendingExpansionsGuard SuspendGuard(Session.nameResolver());
                        AttemptScopeGuard DiagGuard(Session.diagEmitter(), FinalAttempt);
                        const ExpandDeclControlResult Ctrl = RunItemOnce(Item, true);
                        DiagGuard.finish(AttemptDisposition::Retain);
                        Session.nameResolver().removePendingExpansion(Item.ContainerScope, Item.ProducerIndex);
                        Session.diagEmitter().finishAttempt(Item.Resume.RetainedPrefixDiags, AttemptDisposition::Commit);
                        Session.diagEmitter().finishAttempt(FinalAttempt, AttemptDisposition::Commit);
                        RetainOutput(Item, Snap);
                        const bool AttrOk = NotifyAdded(Cont, Snap.OrderedDecls);
                        const bool Ok = Ctrl.Flow != ExpandControlFlow::Error && AttrOk;
                        Item.Completed = Ok;
                        Item.Failed = !Ok;
                        AllOk &= Ok;
                    }
                }
                continue;
            }

            // Case 2a: All succeeded trials mutually affect each other's lookup/overload choices -> real cycle INK-S0152.
            if (!SucceededItems.empty())
            {
                std::vector<std::size_t> Path;
                std::unordered_map<std::size_t, std::size_t> PosInPath;
                std::size_t Cur = SucceededItems.front();
                while (!PosInPath.contains(Cur))
                {
                    PosInPath[Cur] = Path.size();
                    Path.push_back(Cur);
                    Cur = AffectedBy[Cur].front();
                }
                const std::size_t CycleStart = PosInPath[Cur];
                std::vector<core::DiagnosticRelatedInformation> Notes;
                std::string CycleDesc;
                for (std::size_t P = CycleStart; P < Path.size(); ++P)
                {
                    const WorkItem& W = Items[Path[P]];
                    if (!CycleDesc.empty())
                    {
                        CycleDesc.append(" -> ");
                    }
                    const std::string Step = "expansion#" + std::to_string(W.ProducerIndex);
                    CycleDesc.append(Step);
                    Notes.push_back(core::DiagnosticRelatedInformation{core::DiagnosticRelatedKind::CycleEdge, W.Source, W.Span, {core::DiagnosticArgument{core::DiagnosticArgumentName::Description, Step}}});
                    Session.nameResolver().removePendingExpansion(W.ContainerScope, W.ProducerIndex);
                    Items[Path[P]].Failed = true;
                }
                CycleDesc.append(" -> expansion#").append(std::to_string(Items[Cur].ProducerIndex));
                Session.diagEmitter().emitError<core::DiagnosticKind::SemaExpansionOrderCycle>(Items[Cur].Source, Items[Cur].Span, Notes, CycleDesc);
                AllOk = false;
                continue;
            }

            // Case 2b: Zero trials succeeded. Check whether KNOWN static declarations mutually wait on each other (INK-S0152),
            // without treating wildcard masks alone as proof of a cycle!
            std::unordered_map<std::size_t, std::vector<std::size_t>> KnownWaitEdges;
            for (const std::size_t Idx : Remaining)
            {
                const WorkItem& Waiter = Items[Idx];
                for (const ExpansionWaitSite& Site : Waiter.LastWait.Sites)
                {
                    for (const std::uint32_t ProdIdx : Site.Producers)
                    {
                        if (ProdIdx < Items.size() && !Items[ProdIdx].Completed && !Items[ProdIdx].Failed && Items[ProdIdx].Mask.KnownStaticNames.contains(Site.Name))
                        {
                            if (!std::ranges::contains(KnownWaitEdges[Idx], static_cast<std::size_t>(ProdIdx)))
                            {
                                KnownWaitEdges[Idx].push_back(static_cast<std::size_t>(ProdIdx));
                            }
                        }
                    }
                }
            }

            // DFS for a cycle in KnownWaitEdges.
            std::unordered_map<std::size_t, int> Color;
            std::vector<std::size_t> Stack;
            std::vector<std::size_t> FoundCycle;
            const auto DfsCycle = [&](auto& Self, std::size_t U) -> bool
            {
                Color[U] = 1;
                Stack.push_back(U);
                if (const auto It = KnownWaitEdges.find(U); It != KnownWaitEdges.end())
                {
                    for (const std::size_t V : It->second)
                    {
                        if (Color[V] == 1)
                        {
                            const auto Pos = std::ranges::find(Stack, V);
                            FoundCycle.assign(Pos, Stack.end());
                            return true;
                        }
                        if (Color[V] == 0 && Self(Self, V))
                        {
                            return true;
                        }
                    }
                }
                Stack.pop_back();
                Color[U] = 2;
                return false;
            };
            for (const std::size_t Idx : Remaining)
            {
                if (Color[Idx] == 0 && DfsCycle(DfsCycle, Idx))
                {
                    break;
                }
            }

            if (!FoundCycle.empty())
            {
                std::vector<core::DiagnosticRelatedInformation> Notes;
                std::string CycleDesc;
                for (const std::size_t Idx : FoundCycle)
                {
                    const WorkItem& W = Items[Idx];
                    if (!CycleDesc.empty())
                    {
                        CycleDesc.append(" -> ");
                    }
                    const std::string Step = "expansion#" + std::to_string(W.ProducerIndex);
                    CycleDesc.append(Step);
                    Notes.push_back(core::DiagnosticRelatedInformation{core::DiagnosticRelatedKind::CycleEdge, W.Source, W.Span, {core::DiagnosticArgument{core::DiagnosticArgumentName::Description, Step}}});
                    Session.nameResolver().removePendingExpansion(W.ContainerScope, W.ProducerIndex);
                    Items[Idx].Failed = true;
                }
                const WorkItem& First = Items[FoundCycle.front()];
                CycleDesc.append(" -> expansion#").append(std::to_string(First.ProducerIndex));
                Session.diagEmitter().emitError<core::DiagnosticKind::SemaExpansionOrderCycle>(First.Source, First.Span, Notes, CycleDesc);
                AllOk = false;
                continue;
            }

            // No proven cycle: remove remaining wildcard masks and re-run to surface ordinary lookup/resolution errors at original use sites.
            for (const std::size_t Idx : Remaining)
            {
                Session.nameResolver().removePendingExpansion(Items[Idx].ContainerScope, Items[Idx].ProducerIndex);
            }
            for (const std::size_t Idx : Remaining)
            {
                WorkItem& Item = Items[Idx];
                const ExpansionQueryScope Active(Containers[Item.ContainerIdx].Query);
                AttemptDiagnostics FailAttempt;
                AttemptScopeGuard DiagGuard(Session.diagEmitter(), FailAttempt);
                static_cast<void>(RunItemOnce(Item, false));
                DiagGuard.finish(AttemptDisposition::Retain);
                Session.diagEmitter().finishAttempt(Item.Resume.RetainedPrefixDiags, AttemptDisposition::Commit);
                Session.diagEmitter().finishAttempt(FailAttempt, AttemptDisposition::Commit);
                Item.Failed = true;
                AllOk = false;
            }
            break;
        }

        // Items are grouped by container and retain source order. Do not let the fixed-point
        // scheduler's order determine where a generated declaration appears.
        for (const auto& Item : Items)
        {
            Containers[Item.ContainerIdx].Failed |= Item.Failed;
        }
        for (std::size_t First = 0; First < Items.size();)
        {
            const auto Index = Items[First].ContainerIdx;
            if (Containers[Index].Failed)
            {
                ++First;
                continue;
            }
            auto& Record = *Containers[Index].Record;
            auto Decls = std::move(Record.OrderedDecls);
            Record.OrderedDecls.clear();
            Record.OrderedDecls.reserve(Decls.size());
            Record.ValidationItems.clear();
            std::size_t BlockCount = 0;
            std::size_t Next = 0;
            for (; First < Items.size() && Items[First].ContainerIdx == Index; ++First)
            {
                const WorkItem& Item = Items[First];
                while (Next < Item.BeforeStaticIndex)
                {
                    Record.OrderedDecls.push_back(Decls[Next++]);
                }
                if (Item.KeepDeferred)
                {
                    Record.DeferredPendingDecls.push_back({Item.AstDecl, Record.OrderedDecls.size()});
                    continue;
                }
                for (const auto& Product : Item.Output)
                {
                    if (const auto* Def = std::get_if<hir::DefId>(&Product))
                    {
                        Record.OrderedDecls.push_back(*Def);
                    }
                    else
                    {
                        StaticValidationItem Block = *std::get<const StaticValidationItem*>(Product);
                        Block.Position = Session.allocateDeclPosition({nullptr, static_cast<std::uint32_t>(Record.OrderedDecls.size() + BlockCount++)});
                        Record.ValidationItems.push_back(Session.allocateValidationItem(std::move(Block)));
                    }
                }
            }
            // In-place products precede the decorator tail. Its temporary
            // insertion coordinates include mounted validators, which share
            // their declaration's final position instead of consuming one.
            const auto Added = Record.OrderedDecls.size() - Next + BlockCount;
            std::size_t Mounted = 0;
            for (const auto* Item : TailValidations[Index])
            {
                if (Item->BlockAst)
                {
                    auto Copy = *Item;
                    Copy.Position = Session.allocateDeclPosition({nullptr, static_cast<std::uint32_t>(*Item->Position->ExpandedOrder + Added - Mounted)});
                    Record.ValidationItems.push_back(Session.allocateValidationItem(std::move(Copy)));
                }
                else
                {
                    Record.ValidationItems.push_back(Item);
                    ++Mounted;
                }
            }
            const auto Remaining = Decls.size() - Record.OrderedDecls.size();
            Record.OrderedDecls.insert(Record.OrderedDecls.end(), Decls.begin() + Next, Decls.begin() + Next + Remaining);
        }

        // Clean up any leftover masks (defensive).
        for (const WorkItem& Item : Items)
        {
            Session.nameResolver().removePendingExpansion(Item.ContainerScope, Item.ProducerIndex);
        }
        return AllOk;
    }
} // namespace ink::sema
