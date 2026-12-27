#include "ink/sema/check/type_checker.h"

#include "ink/core/diagnostic/diagnostic.h"
#include "ink/core/name/name_pool.h"
#include "ink/core/numeric/integer_bits.h"
#include "ink/core/support/macro_utils.h"
#include "ink/hir/hir_builder.h"
#include "ink/sema/comptime/comptime_evaluator.h"
#include "ink/sema/comptime/comptime_value.h"
#include "ink/sema/diagnostics/lint_registry.h"
#include "ink/sema/diagnostics/sema_diag_emitter.h"
#include "ink/sema/expand/attribute_resolver.h"
#include "ink/sema/expand/quote_splice_engine.h"
#include "ink/sema/flow/flow_analyzer.h"
#include "ink/sema/query/query_engine.h"
#include "ink/sema/resolve/hygiene_table.h"
#include "ink/sema/resolve/name_resolver.h"
#include "ink/sema/session/module_interface.h"
#include "ink/sema/session/sem_decl.h"
#include "ink/sema/session/sema_context.h"
#include "ink/sema/session/sema_session.h"
#include "ink/sema/session/type_display.h"
#include "ink/sema/types/type_resolver.h"
#include "iteration_methods.h"
#include "scalar_constant_folder.h"

#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace ink::sema
{
    namespace
    {
        std::optional<hir::GenericArg> lookupBoundPackInScopeChain(const SemaSession& Session, ScopeId Scope, core::Name Name) noexcept
        {
            for (ScopeId Cur = Scope; Cur.valid(); Cur = Session.nameResolver().scope(Cur).Parent)
            {
                const auto& Bound = Session.nameResolver().scope(Cur).BoundTemplateArgs;
                if (const auto It = Bound.find(Name); It != Bound.end())
                {
                    return It->second;
                }
            }
            return std::nullopt;
        }
    } // namespace

    std::optional<hir::ConstValId> TypeChecker::evalExpansionConstant(const frontend::ast::Expr* Expr, std::optional<hir::TypeId> ExpectedType, ScopeId Scope, std::string_view ContextDesc)
    {
        INK_RETURN_IF(Expr == nullptr, std::nullopt);
        hir::HirArena ScratchArena;
        hir::HirBuilder ScratchBuilder(ScratchArena, Session.typeTable(), originRegistrar(Session));
        const auto ParamScope = ScratchBuilder.beginFunction(hir::HirFunctionHeader{.OwnerDef = Active ? Active->OwnerDef : hir::DefId{}, .InstanceKey = Active ? Active->InstanceKey : nullptr, .Signature = hir::SemFuncSig{.ReturnType = Session.typeTable().builtinVoid()}, .IsComptimeOnly = true, .Source = Active->Source, .Span = Expr->getSourceRange()});
        const auto ScratchScope = ScratchBuilder.pushCleanupScope(ParamScope);

        ActiveFuncState State{.OwnerDef = Active->OwnerDef, .InstanceKey = Active->InstanceKey, .OwnerModule = Active->OwnerModule, .Source = Active->Source, .CurrentHygiene = Active->CurrentHygiene, .CurrentCallSiteHygiene = Active->CurrentCallSiteHygiene, .IsComptimeOnly = true, .IsExpansionConstant = true, .ExpansionConstantContext = ContextDesc, .IsScratchComptimeBuilder = true, .ComptimeLocals = Active->ComptimeLocals, .CurrentCleanup = ScratchScope, .Builder = &ScratchBuilder};
        State.ValuePacks = Active->ValuePacks;
        State.ForwardParamModes = Active->ForwardParamModes;
        State.ReceiverSlot = Active->ReceiverSlot;
        State.ReceiverType = Active->ReceiverType;
        State.LocalSlotsByDef = Active->LocalSlotsByDef;

        const ScopedValue ActiveGuard(Active, &State);
        return evaluateConstantValue(Expr, Scope, ExpectedType, true);
    }

    std::optional<ComptimeValue> TypeChecker::resolveSpliceConstant(const frontend::ast::SpliceExpr& Splice, ScopeId CurrentScope)
    {
        if (Splice.Substitution.isBound())
        {
            if (const CodeSubstitutionSlot* Slot = QuoteSpliceEngine(Session).lookupSubstitution(Splice.Substitution.Owner, Splice.Substitution.Index))
            {
                if (Slot->CapturedPayload.valid())
                {
                    return Session.constValPool().get(Slot->CapturedPayload);
                }
            }
            Session.diagEmitter().reportError<core::DiagnosticKind::SemaSpliceInvalidFragment>(Active->Source, Splice.getSourceRange(), "splice", "substitution payload not found");
            return std::nullopt;
        }
        const auto ValId = evalExpansionConstant(Splice.Inner, std::nullopt, CurrentScope, "splice expression");
        INK_RETURN_IF(!ValId, std::nullopt);
        return Session.constValPool().get(*ValId);
    }

    std::optional<ResolvedDynamicIdent> TypeChecker::resolveDynamicIdent(const frontend::ast::DynamicIdentExpr& Dyn, bool AllowReflectionInfo, ScopeId CurrentScope)
    {
        std::optional<ComptimeValue> Val;
        if (Dyn.Substitution.isBound())
        {
            if (const CodeSubstitutionSlot* Slot = QuoteSpliceEngine(Session).lookupSubstitution(Dyn.Substitution.Owner, Dyn.Substitution.Index))
            {
                if (Slot->CapturedPayload.valid())
                {
                    Val = Session.constValPool().get(Slot->CapturedPayload);
                }
            }
        }
        else
        {
            const auto ValId = evalExpansionConstant(Dyn.NameExpr, std::nullopt, CurrentScope, "dynamic identifier");
            if (ValId)
            {
                Val = Session.constValPool().get(*ValId);
            }
        }
        INK_RETURN_IF(!Val, std::nullopt);
        const HygieneId CallSiteHyg = Active->CurrentHygiene.valid() ? Active->CurrentHygiene : Session.hygieneTable().rootHygieneForModule(Active->OwnerModule);
        auto Res = QuoteSpliceEngine(Session).resolveDynamicIdentValue(*Val, AllowReflectionInfo, CallSiteHyg, Active->Source, Dyn.getSourceRange());
        if (!Res)
        {
            Session.diagEmitter().emitErrorDiagnostic(std::move(Res.error()));
            return std::nullopt;
        }
        return std::move(*Res);
    }

    TypeChecker::StmtOutcome TypeChecker::appendSpliceStmtItem(const frontend::ast::SpliceExpr& Splice, bool IsPackExpansion, ScopeId CurrentScope, hir::CleanupScopeId CurrentCleanup, std::vector<const hir::HirStmt*>& Output, core::SourceRange Span)
    {
        const auto Val = resolveSpliceConstant(Splice, CurrentScope);
        INK_RETURN_IF(!Val, StmtOutcome::Failed);
        const HygieneId CallSiteHyg = Active->CurrentHygiene.valid() ? Active->CurrentHygiene : Session.hygieneTable().rootHygieneForModule(Active->OwnerModule);
        QuoteSpliceEngine Engine(Session);

        if (IsPackExpansion)
        {
            // $(xs)...; requires a sequence of Code[Stmt] (forbids single fragment and forbids Code[Expr] sequence).
            auto SplicedList = Engine.spliceSequence(*Val, frontend::ast::CodeSlotKind::Stmt, CallSiteHyg, Active->OwnerModule, Splice.DollarTokenOrdinal, Active->Source, Span);
            if (!SplicedList)
            {
                Session.diagEmitter().emitErrorDiagnostic(std::move(SplicedList.error()));
                return StmtOutcome::Failed;
            }
            const std::size_t Before = Output.size();
            bool Failed = false;
            for (const SplicedCodeSlot& Item : *SplicedList)
            {
                const ScopedValue CallSiteGuard(Active->CurrentCallSiteHygiene, CallSiteHyg);
                const ScopedValue HygGuard(Active->CurrentHygiene, Item.AppliedHygiene);
                for (const frontend::ast::Stmt* Child : Item.Slot.Statements)
                {
                    if (Active->PendingComptimeJump.has_value())
                    {
                        break;
                    }
                    if (appendStmt(Child, CurrentScope, CurrentCleanup, Output) == StmtOutcome::Failed)
                    {
                        Failed = true;
                    }
                }
            }
            if (Failed)
            {
                return StmtOutcome::Failed;
            }
            return Output.size() == Before ? StmtOutcome::NoRuntimeEffect : StmtOutcome::Emitted;
        }

        // Single $(x); in statement position: accepts Code[Stmt], single Code[Expr], or ordinary value expr.
        if (Val->Kind == ComptimeValueKind::CodeFragment)
        {
            const CodeFragmentId FragId{Val->BlobOrFragmentId};
            const CodeFragmentRecord* Frag = Engine.getFragment(FragId);
            if (Frag == nullptr)
            {
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaSpliceInvalidFragment>(Active->Source, Span, "Stmt", "code fragment not found");
                return StmtOutcome::Failed;
            }
            if (Frag->SpecialKind != SpecialFragmentKind::Normal)
            {
                auto Special = checkExpr(&Splice, CurrentScope, std::nullopt);
                INK_RETURN_IF(Special.isError() || Special.expression() == nullptr, StmtOutcome::Failed);
                Output.push_back(Active->Builder->buildExprStmt(Special.expression(), statementTemporaries(Special.expression()), Span));
                return StmtOutcome::Emitted;
            }
            if (Frag->SlotKind == frontend::ast::CodeSlotKind::Stmt)
            {
                auto Spliced = Engine.spliceFragment(FragId, frontend::ast::CodeSlotKind::Stmt, CallSiteHyg, Active->OwnerModule, Splice.DollarTokenOrdinal, Active->Source, Span);
                if (!Spliced)
                {
                    Session.diagEmitter().emitErrorDiagnostic(std::move(Spliced.error()));
                    return StmtOutcome::Failed;
                }
                const std::size_t Before = Output.size();
                bool Failed = false;
                const ScopedValue CallSiteGuard(Active->CurrentCallSiteHygiene, CallSiteHyg);
                const ScopedValue HygGuard(Active->CurrentHygiene, Spliced->AppliedHygiene);
                for (const frontend::ast::Stmt* Child : Spliced->Slot.Statements)
                {
                    if (Active->PendingComptimeJump.has_value())
                    {
                        break;
                    }
                    if (appendStmt(Child, CurrentScope, CurrentCleanup, Output) == StmtOutcome::Failed)
                    {
                        Failed = true;
                    }
                }
                if (Failed)
                {
                    return StmtOutcome::Failed;
                }
                return Output.size() == Before ? StmtOutcome::NoRuntimeEffect : StmtOutcome::Emitted;
            }
            if (Frag->SlotKind == frontend::ast::CodeSlotKind::Expr)
            {
                auto Spliced = Engine.spliceFragment(FragId, frontend::ast::CodeSlotKind::Expr, CallSiteHyg, Active->OwnerModule, Splice.DollarTokenOrdinal, Active->Source, Span);
                if (!Spliced || Spliced->Slot.Expression == nullptr)
                {
                    if (!Spliced)
                    {
                        Session.diagEmitter().emitErrorDiagnostic(std::move(Spliced.error()));
                    }
                    return StmtOutcome::Failed;
                }
                const ScopedValue CallSiteGuard(Active->CurrentCallSiteHygiene, CallSiteHyg);
                const ScopedValue HygGuard(Active->CurrentHygiene, Spliced->AppliedHygiene);
                const auto* SynthExprStmt = Session.syntheticAstContext().make<frontend::ast::ExprStmt>(Spliced->Slot.Expression, Span);
                return appendStmt(SynthExprStmt, CurrentScope, CurrentCleanup, Output);
            }
            Session.diagEmitter().reportError<core::DiagnosticKind::SemaSpliceKindMismatch>(Active->Source, Span, "Stmt", std::string(frontend::ast::codeSlotKindName(Frag->SlotKind)));
            return StmtOutcome::Failed;
        }

        const auto& ValTy = Session.typeTable().get(Val->Type);
        if (ValTy.Kind == hir::SemTypeKind::Array || ValTy.Kind == hir::SemTypeKind::Slice)
        {
            const auto& ElemTy = Session.typeTable().get(ValTy.ElementType);
            if (ElemTy.Kind == hir::SemTypeKind::CodeFragment)
            {
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaSpliceKindMismatch>(Active->Source, Span, "Stmt", formatTypeName(Session, Val->Type));
                return StmtOutcome::Failed;
            }
        }

        // Ordinary value spliced as an expression statement.
        auto Checked = readComptimeValue(Session.constValPool().intern(*Val), Span, MaterializeTargetKind::ReadonlyShared);
        INK_RETURN_IF(Checked.isError() || Checked.expression() == nullptr, StmtOutcome::Failed);
        Output.push_back(Active->Builder->buildExprStmt(Checked.expression(), statementTemporaries(Checked.expression()), Span));
        return StmtOutcome::Emitted;
    }

    CheckedExprResult TypeChecker::checkQuoteExpr(const frontend::ast::QuoteExpr& Expr, ScopeId CurrentScope, std::optional<hir::TypeId> ExpectedType)
    {
        const auto Err = CheckedExprResult::error(Session.typeTable().builtinError());
        std::optional<frontend::ast::CodeSlotKind> SlotKind;
        if (Expr.KindExpr != nullptr)
        {
            const auto CodeKindDef = Session.wellKnownItems().tryGet(WellKnownItemKind::CodeKindEnum);
            if (!CodeKindDef)
            {
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaUndefinedSymbol>(Active->Source, Expr.KindExpr->getSourceRange(), "CodeKind");
                return Err;
            }
            const hir::TypeId CodeKindTy = Session.typeTable().internNominal(*CodeKindDef, hir::TypeFlags::None);
            const auto Val = evalConstantExpr(Expr.KindExpr, CodeKindTy, CurrentScope, Active->Source, true);
            INK_RETURN_IF(!Val, Err);
            const auto Disc = Session.constValPool().get(*Val).intValue().tryGetUInt64();
            if (!Disc || *Disc >= frontend::ast::CodeSlotKindCount)
            {
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaQuoteMissingKind>(Active->Source, Expr.getSourceRange());
                return Err;
            }
            SlotKind = static_cast<frontend::ast::CodeSlotKind>(*Disc);
        }
        else if (ExpectedType.has_value())
        {
            const auto& ExpTy = Session.typeTable().get(*ExpectedType);
            if (ExpTy.Kind == hir::SemTypeKind::CodeFragment)
            {
                SlotKind = ExpTy.CodeKind;
            }
        }

        if (!SlotKind.has_value())
        {
            Session.diagEmitter().reportError<core::DiagnosticKind::SemaQuoteMissingKind>(Active->Source, Expr.getSourceRange());
            return Err;
        }

        const HygieneId DefHygiene = Active->CurrentHygiene.valid() ? Active->CurrentHygiene : Session.hygieneTable().rootHygieneForModule(Active->OwnerModule);
        QuoteTemplateRecord TemplateRec;
        TemplateRec.OriginModule = Active->OwnerModule;
        TemplateRec.Source = Active->Source;
        TemplateRec.Span = Expr.getSourceRange();
        TemplateRec.SlotKind = *SlotKind;
        TemplateRec.DefinitionHygiene = DefHygiene;
        TemplateRec.Tokens.assign(Expr.Tokens.begin(), Expr.Tokens.end());
        const std::uint32_t TemplateId = Session.registerQuoteTemplate(std::move(TemplateRec));

        // Walk quote tokens in exact TokenCursor::appendQuoteTokens left-to-right DFS order and type-check every interpolation!
        std::vector<hir::HirQuoteArg> OrderedArgs;
        bool ArgsOk = true;
        auto CollectAndCheckArgs = [&](auto&& Self, std::span<const frontend::ast::QuoteToken> Slice) -> void
        {
            for (const frontend::ast::QuoteToken& Item : Slice)
            {
                switch (Item.kind())
                {
                case frontend::ast::QuoteTokenKind::Splice:
                case frontend::ast::QuoteTokenKind::DynamicIdent:
                    {
                        const auto* Info = Item.placeholder();
                        if (Info == nullptr || Info->Inner == nullptr)
                        {
                            ArgsOk = false;
                            break;
                        }
                        auto Checked = checkExpr(Info->Inner, CurrentScope, std::nullopt, ExprUse::Value);
                        if (Checked.isError() || Checked.expression() == nullptr)
                        {
                            ArgsOk = false;
                            break;
                        }
                        OrderedArgs.push_back(hir::HirQuoteArg{Item.kind() == frontend::ast::QuoteTokenKind::DynamicIdent, Checked.expression()});
                        break;
                    }
                case frontend::ast::QuoteTokenKind::SpliceBraceGroup:
                case frontend::ast::QuoteTokenKind::EscapedSpliceGroup:
                case frontend::ast::QuoteTokenKind::DelimitedGroup:
                    if (const auto* Group = Item.group())
                    {
                        Self(Self, Group->Children);
                    }
                    break;
                case frontend::ast::QuoteTokenKind::RawToken:
                case frontend::ast::QuoteTokenKind::Substitution:
                    break;
                }
            }
        };
        CollectAndCheckArgs(CollectAndCheckArgs, Expr.Tokens);
        INK_RETURN_IF(!ArgsOk, Err);

        const hir::TypeId FragType = Session.typeTable().builtinCodeFragment(*SlotKind);
        const hir::HirExpr* QuoteHir = Active->Builder->buildEvalQuote(*SlotKind, TemplateId, OrderedArgs, FragType, Expr.getSourceRange());
        CheckedExprResult Out;
        Out.Type = FragType;
        Out.Category = hir::PlaceCategory::Rvalue;
        Out.Payload = QuoteHir;
        return Out;
    }

    TypeChecker::StmtOutcome TypeChecker::appendComptimeIfStmt(const frontend::ast::ComptimeIfStmt& Stmt, ScopeId CurrentScope, hir::CleanupScopeId CurrentCleanup, std::vector<const hir::HirStmt*>& Output)
    {
        const hir::TypeId BoolTy = Session.typeTable().builtinBool();
        const auto EvalCond = [&](const frontend::ast::Expr* CondExpr) -> std::optional<bool>
        {
            const auto Val = evalExpansionConstant(CondExpr, BoolTy, CurrentScope, "'comptime if' condition");
            INK_RETURN_IF(!Val, std::nullopt);
            const auto& CV = Session.constValPool().get(*Val);
            INK_RETURN_IF(CV.Kind != ComptimeValueKind::Bool, std::nullopt);
            return CV.boolValue();
        };

        const auto EmitBranch = [&](const frontend::ast::ComptimeStmtBranch& Branch) -> StmtOutcome
        {
            if (const auto* Block = Branch.block())
            {
                const auto* Lowered = checkBlockStmt(Block, CurrentScope, CurrentCleanup, true);
                INK_RETURN_IF(Lowered == nullptr, StmtOutcome::Failed);
                Output.push_back(Lowered);
                return StmtOutcome::Emitted;
            }
            if (const auto* Splice = Branch.spliceBlock())
            {
                const std::size_t Before = Output.size();
                bool Failed = false;
                for (const frontend::ast::Stmt* Child : Splice->Statements)
                {
                    if (Active->PendingComptimeJump.has_value())
                    {
                        break;
                    }
                    if (appendStmt(Child, CurrentScope, CurrentCleanup, Output) == StmtOutcome::Failed)
                    {
                        Failed = true;
                    }
                }
                if (Failed)
                {
                    return StmtOutcome::Failed;
                }
                return Output.size() == Before ? StmtOutcome::NoRuntimeEffect : StmtOutcome::Emitted;
            }
            if (const auto* SpliceDeclNode = Branch.spliceDecl())
            {
                if (SpliceDeclNode->Splice == nullptr)
                {
                    return StmtOutcome::Failed;
                }
                return appendSpliceStmtItem(*SpliceDeclNode->Splice, SpliceDeclNode->IsPackExpansion, CurrentScope, CurrentCleanup, Output, SpliceDeclNode->getSourceRange());
            }
            unsupportedSyntax(Branch.Span, "splice declaration in comptime if");
            return StmtOutcome::Failed;
        };

        const auto FirstCond = EvalCond(Stmt.Condition);
        INK_RETURN_IF(!FirstCond, StmtOutcome::Failed);
        if (*FirstCond)
        {
            return EmitBranch(Stmt.ThenBranch);
        }
        for (const auto& Elif : Stmt.ElifBranches)
        {
            const auto NextCond = EvalCond(Elif.Condition);
            INK_RETURN_IF(!NextCond, StmtOutcome::Failed);
            if (*NextCond)
            {
                return EmitBranch(Elif.Branch);
            }
        }
        if (Stmt.ElseBranch.has_value())
        {
            return EmitBranch(*Stmt.ElseBranch);
        }
        return StmtOutcome::NoRuntimeEffect;
    }

    TypeChecker::StmtOutcome TypeChecker::appendComptimeJumpStmt(const frontend::ast::Stmt& Stmt, bool IsContinue, const frontend::ast::DeclName& Label)
    {
        const core::Name OptLabel = Label.isIdentifier() ? Label.identifier() : core::NAME_None;
        const auto Target = Session.diagEmitter().unwrapOrEmitError(Active->Labels.resolveBreakOrContinue(true, IsContinue, OptLabel, {}, Active->Source, Stmt.getSourceRange(), Session.hygieneTable()));
        INK_RETURN_IF(!Target, StmtOutcome::Failed);
        Active->PendingComptimeJump = ComptimeJumpSignal{IsContinue, (*Target)->LoopOrSwitchId};
        return StmtOutcome::NoRuntimeEffect;
    }

    TypeChecker::StmtOutcome TypeChecker::appendComptimeBlockStmt(const frontend::ast::ComptimeBlockStmt& Stmt, ScopeId CurrentScope, hir::CleanupScopeId CurrentCleanup)
    {
        static_cast<void>(CurrentCleanup);
        std::uint64_t AllowMask = 0U;
        if (!Stmt.Attributes.empty())
        {
            const std::uint64_t ErrorsBefore = Session.diagEmitter().hardErrorCount();
            const auto EvalAttrs = AttrResolver.evalSyntaxNodeAttributes({}, CurrentScope, Stmt.Attributes, MetaTargetBit::ControlSyntax, AttributeScope::Local, false);
            INK_RETURN_IF(Session.diagEmitter().hardErrorCount() > ErrorsBefore, StmtOutcome::Failed);
            AllowMask = AttrResolver.collectAllowLintMask(EvalAttrs);
        }
        const AllowScopeGuard LintGuard(Session.lintScopes(), AllowMask);
        INK_RETURN_IF(Stmt.Body == nullptr, StmtOutcome::NoRuntimeEffect);

        hir::HirArena ScratchArena;
        hir::HirBuilder ScratchBuilder(ScratchArena, Session.typeTable(), originRegistrar(Session));
        const hir::HirFunctionHeader Header{.OwnerDef = Active->OwnerDef, .InstanceKey = Active->InstanceKey, .Signature = hir::SemFuncSig{.ReturnType = Session.typeTable().builtinVoid()}, .IsComptimeOnly = true, .InheritedAllowLintMask = Session.lintScopes().currentEffectiveMask(), .Source = Active->Source, .Span = Stmt.getSourceRange()};
        auto State = ActiveFuncState::beginFunction(ScratchBuilder, Header);
        State.OwnerModule = Active->OwnerModule;
        State.CurrentHygiene = Active->CurrentHygiene;
        State.CurrentCallSiteHygiene = Active->CurrentCallSiteHygiene;
        State.IsComptimeOnly = true;
        State.IsScratchComptimeBuilder = true;
        State.ComptimeLocals = Active->ComptimeLocals;
        State.ControlDepth = Active->ControlDepth;
        State.ValuePacks = Active->ValuePacks;
        State.ForwardParamModes = Active->ForwardParamModes;

        const std::uint64_t ErrorsBefore = Session.diagEmitter().hardErrorCount();
        const hir::HirBlockStmt* RootBlock = nullptr;
        {
            const ScopedValue ActiveGuard(Active, &State);
            RootBlock = checkBlockStmt(Stmt.Body, CurrentScope, State.CurrentCleanup, true);
        }
        INK_RETURN_IF(State.StatementFailed || State.Unsupported || Session.diagEmitter().hardErrorCount() > ErrorsBefore, StmtOutcome::Failed);

        // Sync outer comptime var mutations performed at the same control depth directly through tryAssignComptimeLocal.
        for (auto& [Def, Local] : Active->ComptimeLocals)
        {
            if (Local.ControlDepth == Active->ControlDepth)
            {
                if (const auto It = State.ComptimeLocals.find(Def); It != State.ComptimeLocals.end())
                {
                    Local.Value = It->second.Value;
                }
            }
        }

        const auto Lookup = [this, Owner = Active->OwnerModule](ProtocolOpKind Op, hir::TypeId Type, core::SourceId Site, core::SourceRange Range)
        {
            return queryProtocol(Op, Type, Owner, {}, Site, Range);
        };
        const auto ReadBody = [this](hir::ResolvedMethodRef Method, core::SourceId Source, core::SourceRange Span) -> const hir::HirFuncBody*
        {
            const auto Key = QueryKey::makeBody({Method.MethodDef, Method.InstanceKey});
            INK_RETURN_IF(Session.queryEngine().isActiveOnStack(Key), nullptr);
            if (!Session.findLoweredBody(Key.Body))
            {
                static_cast<void>(checkAndLowerFunctionBody(Method.MethodDef, Method.InstanceKey, Source, Span));
            }
            return Session.readFunctionBody(Method, Source, Span);
        };
        FlowAnalyzer Flow(Session, Lookup, ReadBody);
        hir::MutableHirFuncBody MutableBody = ScratchBuilder.sealBeforeFlow(RootBlock);
        INK_RETURN_IF(!Flow.analyzeFunction(MutableBody) || Session.diagEmitter().hardErrorCount() > ErrorsBefore, StmtOutcome::Failed);
        const hir::HirFuncBody* FinalBody = ScratchBuilder.finalizeAfterFlow(std::move(MutableBody));
        INK_RETURN_IF(Evaluator == nullptr, StmtOutcome::Failed);
        return Evaluator->executeExpansionComptimeBlock(FinalBody, FinalBody->RootBlock, Active->Source, Stmt.getSourceRange()) ? StmtOutcome::NoRuntimeEffect : StmtOutcome::Failed;
    }

    TypeChecker::StmtOutcome TypeChecker::appendComptimeForStmt(const frontend::ast::ComptimeForStmt& Stmt, ScopeId CurrentScope, hir::CleanupScopeId CurrentCleanup, std::vector<const hir::HirStmt*>& Output, const frontend::ast::DeclName* Label)
    {
        const bool IsBlockBody = Stmt.Body.block() != nullptr;
        const bool IsSpliceBody = Stmt.Body.spliceBlock() != nullptr;
        const auto* SpliceDeclBody = Stmt.Body.spliceDecl();
        if (!IsBlockBody && !IsSpliceBody && SpliceDeclBody == nullptr)
        {
            unsupportedSyntax(Stmt.Body.Span, "splice declaration in comptime for");
            return StmtOutcome::Failed;
        }
        const std::span<const frontend::ast::Stmt* const> BodyStmts = IsBlockBody ? Stmt.Body.block()->Statements : (IsSpliceBody ? Stmt.Body.spliceBlock()->Statements : std::span<const frontend::ast::Stmt* const>{});
        const std::uint32_t OuterBreakId = Active->NextTargetId++;
        const hir::CleanupScopeId OuterCleanup = IsBlockBody ? Active->Builder->pushCleanupScope(CurrentCleanup) : CurrentCleanup;
        std::vector<const hir::HirStmt*> OuterStmts;
        std::vector<const hir::HirStmt*>& TargetList = IsBlockBody ? OuterStmts : Output;
        const std::size_t OutputBefore = Output.size();
        const auto Span = Stmt.getSourceRange();
        const auto MaxSteps = Session.context().limits().ComptimeMaxSteps;
        std::uint64_t LocalSteps = 0U;

        const auto ConsumeStep = [&]() -> bool
        {
            if (Evaluator != nullptr)
            {
                if (auto Err = Evaluator->consumeExpansionStep(Active->Source, Span))
                {
                    Session.diagEmitter().emitErrorDiagnostic(std::move(*Err));
                    return false;
                }
                return true;
            }
            if (++LocalSteps > MaxSteps)
            {
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaComptimeStepLimitExceeded>(Active->Source, Span, MaxSteps);
                return false;
            }
            return true;
        };

        auto RunIteration = [&](ScopeId IterScope, bool& OutBreakLoop, bool& OutFailed) -> void
        {
            OutBreakLoop = false;
            if (!ConsumeStep())
            {
                OutFailed = true;
                return;
            }
            const std::uint32_t IterContinueId = IsBlockBody ? Active->NextTargetId++ : 0U;
            const hir::CleanupScopeId IterCleanup = IsBlockBody ? Active->Builder->pushCleanupScope(OuterCleanup) : OuterCleanup;
            const LabelTargetKind TargetKind = IsBlockBody ? LabelTargetKind::ComptimeForBlock : LabelTargetKind::ComptimeForSplice;
            if (!pushLabelTarget(TargetKind, OuterBreakId, OuterCleanup, IterContinueId, IterCleanup, Label, Span))
            {
                OutFailed = true;
                return;
            }
            const ScopedLabelFrame LabelGuard(Active->Labels);
            std::vector<const hir::HirStmt*> IterStmts;
            std::vector<const hir::HirStmt*>& DestStmts = IsBlockBody ? IterStmts : TargetList;
            if (SpliceDeclBody != nullptr && SpliceDeclBody->Splice != nullptr)
            {
                if (appendSpliceStmtItem(*SpliceDeclBody->Splice, SpliceDeclBody->IsPackExpansion, IterScope, IterCleanup, DestStmts, SpliceDeclBody->getSourceRange()) == StmtOutcome::Failed)
                {
                    OutFailed = true;
                }
            }
            for (const frontend::ast::Stmt* Child : BodyStmts)
            {
                if (Active->PendingComptimeJump.has_value())
                {
                    break;
                }
                if (appendStmt(Child, IterScope, IterCleanup, DestStmts) == StmtOutcome::Failed)
                {
                    OutFailed = true;
                }
            }
            if (IsBlockBody)
            {
                TargetList.push_back(Active->Builder->buildBlock(IterCleanup, IterStmts, Stmt.Body.Span, IterContinueId));
            }
            if (Active->PendingComptimeJump.has_value())
            {
                const auto Jump = *Active->PendingComptimeJump;
                if (Jump.TargetLoopId == OuterBreakId)
                {
                    Active->PendingComptimeJump.reset();
                    if (!Jump.IsContinue)
                    {
                        OutBreakLoop = true;
                    }
                }
                else
                {
                    OutBreakLoop = true;
                }
            }
        };

        const auto BindComptimeValue = [&](ScopeId IterScope, const frontend::ast::BindingTarget* Target, const ComptimeValue& Val, frontend::ast::ForInBindingMode Mode, core::SourceRange BindSpan) -> bool
        {
            if (Target == nullptr)
            {
                return false;
            }
            if (Target->isTuple())
            {
                const auto& ValTy = Session.typeTable().get(Val.Type);
                if (ValTy.Kind != hir::SemTypeKind::Tuple || Val.Kind != ComptimeValueKind::Aggregate)
                {
                    Session.diagEmitter().reportError<core::DiagnosticKind::SemaComptimeForInvalidHeaderOrSource>(Active->Source, BindSpan, "tuple binding requires a tuple element");
                    return false;
                }
                const auto Items = Target->elements();
                if (Items.size() != Val.Elements.size())
                {
                    Session.diagEmitter().reportError<core::DiagnosticKind::SemaComptimeForInvalidHeaderOrSource>(Active->Source, BindSpan, "tuple binding arity mismatch");
                    return false;
                }
                for (std::size_t I = 0U; I < Items.size(); ++I)
                {
                    if (Items[I].isRest() || Items[I].subTarget() == nullptr)
                    {
                        Session.diagEmitter().reportError<core::DiagnosticKind::SemaComptimeForInvalidHeaderOrSource>(Active->Source, Items[I].Span, "unsupported rest binding in comptime for");
                        return false;
                    }
                    const auto* SubName = Items[I].subTarget()->name();
                    if (!SubName || SubName->isDiscard())
                    {
                        continue;
                    }
                    if (!SubName->isIdentifier())
                    {
                        return false;
                    }
                    const core::Name Name = SubName->identifier();
                    const hir::ConstValId ConstId = Session.constValPool().intern(Val.Elements[I]);
                    SemDeclHeader VH;
                    VH.OwnerDef = Active->OwnerDef;
                    VH.LexicalScope = IterScope;
                    VH.Kind = SemDeclKind::LocalVar;
                    VH.Name = Name;
                    VH.IsComptime = true;
                    VH.Origin.Source = Active->Source;
                    VH.Origin.Span = Items[I].Span;
                    const hir::DefId VDef = Session.allocateDefId(Active->OwnerModule, std::move(VH));
                    SemVarDetail VD;
                    VD.Type = Val.Elements[I].Type;
                    VD.Mutability = Mode == frontend::ast::ForInBindingMode::Var ? frontend::ast::MutabilityKind::Var : frontend::ast::MutabilityKind::Const;
                    VD.HasInitializer = true;
                    Session.storeVarDetail(VDef, std::move(VD));
                    ScopeBindingEntry Entry;
                    Entry.Def = VDef;
                    Entry.IsValueBinding = true;
                    Entry.IsComptimeConst = Mode != frontend::ast::ForInBindingMode::Var;
                    Entry.IsComptimeVar = Mode == frontend::ast::ForInBindingMode::Var;
                    if (!Session.nameResolver().declareSymbol(IterScope, Name, Entry, Active->Source, SubName->Span))
                    {
                        return false;
                    }
                    Active->ComptimeLocals.emplace(VDef, ComptimeLocal{ConstId, Active->ControlDepth});
                    if (Val.Elements[I].Kind == ComptimeValueKind::MetaType)
                    {
                        Session.nameResolver().scope(IterScope).BoundTemplateArgs[Name] = hir::GenericArg::makeType(Val.Elements[I].metaTypeValue());
                    }
                }
                return true;
            }
            const auto* BName = Target->name();
            if (!BName || BName->isDiscard())
            {
                return true;
            }
            if (!BName->isIdentifier())
            {
                return false;
            }
            const core::Name Name = BName->identifier();
            if (Val.Kind == ComptimeValueKind::MetaType)
            {
                Session.nameResolver().scope(IterScope).BoundTemplateArgs[Name] = hir::GenericArg::makeType(Val.metaTypeValue());
            }
            const hir::ConstValId ConstId = Session.constValPool().intern(Val);
            SemDeclHeader VH;
            VH.OwnerDef = Active->OwnerDef;
            VH.LexicalScope = IterScope;
            VH.Kind = SemDeclKind::LocalVar;
            VH.Name = Name;
            VH.IsComptime = true;
            VH.Origin.Source = Active->Source;
            VH.Origin.Span = BindSpan;
            const hir::DefId VDef = Session.allocateDefId(Active->OwnerModule, std::move(VH));
            SemVarDetail VD;
            VD.Type = Val.Type;
            VD.Mutability = Mode == frontend::ast::ForInBindingMode::Var ? frontend::ast::MutabilityKind::Var : frontend::ast::MutabilityKind::Const;
            VD.HasInitializer = true;
            Session.storeVarDetail(VDef, std::move(VD));
            ScopeBindingEntry Entry;
            Entry.Def = VDef;
            Entry.IsValueBinding = true;
            Entry.IsComptimeConst = Mode != frontend::ast::ForInBindingMode::Var;
            Entry.IsComptimeVar = Mode == frontend::ast::ForInBindingMode::Var;
            if (!Session.nameResolver().declareSymbol(IterScope, Name, Entry, Active->Source, BName->Span))
            {
                return false;
            }
            Active->ComptimeLocals.emplace(VDef, ComptimeLocal{ConstId, Active->ControlDepth});
            return true;
        };

        bool Failed = false;
        if (const auto* Classic = Stmt.Header.classic())
        {
            const ScopeId HeaderScope = Session.nameResolver().createScope(CurrentScope, Active->OwnerModule, ScopeKind::HeaderInit, Active->OwnerDef);
            std::vector<hir::DefId> HeaderVarDefs;
            if (const auto* InitDecl = Classic->Init.decl())
            {
                if (InitDecl->getKind() != frontend::ast::DeclKind::Var)
                {
                    Session.diagEmitter().reportError<core::DiagnosticKind::SemaComptimeForInvalidHeaderOrSource>(Active->Source, InitDecl->getSourceRange(), "classic comptime for init must be a variable declaration");
                    return StmtOutcome::Failed;
                }
                const auto* Var = frontend::ast::cast<frontend::ast::VarDecl>(InitDecl);
                for (const auto& B : Var->Bindings)
                {
                    const auto* BN = B.Target ? B.Target->name() : nullptr;
                    if (!BN || !BN->isIdentifier() || !B.Init)
                    {
                        Session.diagEmitter().reportError<core::DiagnosticKind::SemaComptimeForInvalidHeaderOrSource>(Active->Source, B.Span, "classic comptime for init requires an initialized identifier");
                        return StmtOutcome::Failed;
                    }
                    std::optional<hir::TypeId> ExplicitTy;
                    if (B.Type != nullptr)
                    {
                        ExplicitTy = Types.resolveTypeNode(B.Type, HeaderScope, {}, TypePositionKind::LocalVar, Active->InstanceKey, true);
                        INK_RETURN_IF(*ExplicitTy == Session.typeTable().builtinError(), StmtOutcome::Failed);
                    }
                    const auto ValId = evalExpansionConstant(B.Init, ExplicitTy, HeaderScope, "'comptime for' initializer");
                    INK_RETURN_IF(!ValId, StmtOutcome::Failed);
                    const core::Name VarName = BN->identifier();
                    SemDeclHeader VH;
                    VH.OwnerDef = Active->OwnerDef;
                    VH.LexicalScope = HeaderScope;
                    VH.Kind = SemDeclKind::LocalVar;
                    VH.Name = VarName;
                    VH.IsComptime = true;
                    VH.Origin.Source = Active->Source;
                    VH.Origin.Span = B.Span;
                    const hir::DefId VDef = Session.allocateDefId(Active->OwnerModule, std::move(VH));
                    SemVarDetail VD;
                    VD.Type = ExplicitTy.value_or(Session.constValPool().get(*ValId).Type);
                    VD.Mutability = Var->Mutability;
                    VD.HasInitializer = true;
                    Session.storeVarDetail(VDef, std::move(VD));
                    ScopeBindingEntry Entry;
                    Entry.Def = VDef;
                    Entry.IsValueBinding = true;
                    Entry.IsComptimeConst = Var->Mutability == frontend::ast::MutabilityKind::Const;
                    Entry.IsComptimeVar = Var->Mutability == frontend::ast::MutabilityKind::Var;
                    if (!Session.nameResolver().declareSymbol(HeaderScope, VarName, Entry, Active->Source, BN->Span))
                    {
                        return StmtOutcome::Failed;
                    }
                    Active->ComptimeLocals.emplace(VDef, ComptimeLocal{*ValId, Active->ControlDepth});
                    HeaderVarDefs.push_back(VDef);
                }
            }
            else if (!Classic->Init.stmts().empty())
            {
                for (const auto* InitS : Classic->Init.stmts())
                {
                    if (const auto* Assign = frontend::ast::dynCast<frontend::ast::AssignStmt>(InitS))
                    {
                        const auto Res = tryAssignComptimeLocal(*Assign, HeaderScope);
                        if (!Res || *Res == StmtOutcome::Failed)
                        {
                            Session.diagEmitter().reportError<core::DiagnosticKind::SemaComptimeForInvalidHeaderOrSource>(Active->Source, InitS->getSourceRange(), "invalid init statement in classic comptime for");
                            return StmtOutcome::Failed;
                        }
                    }
                    else
                    {
                        Session.diagEmitter().reportError<core::DiagnosticKind::SemaComptimeForInvalidHeaderOrSource>(Active->Source, InitS->getSourceRange(), "invalid init statement in classic comptime for");
                        return StmtOutcome::Failed;
                    }
                }
            }

            while (!Failed)
            {
                if (Classic->Condition != nullptr)
                {
                    const auto CondVal = evalExpansionConstant(Classic->Condition, Session.typeTable().builtinBool(), HeaderScope, "'comptime for' condition");
                    if (!CondVal)
                    {
                        Failed = true;
                        break;
                    }
                    if (!Session.constValPool().get(*CondVal).boolValue())
                    {
                        break;
                    }
                }
                const ScopeId IterScope = Session.nameResolver().createScope(HeaderScope, Active->OwnerModule, ScopeKind::LexicalBlock, Active->OwnerDef);
                bool BreakLoop = false;
                RunIteration(IterScope, BreakLoop, Failed);
                if (Failed || BreakLoop)
                {
                    break;
                }
                for (const auto* StepS : Classic->StepStmts)
                {
                    const auto* Assign = frontend::ast::dynCast<frontend::ast::AssignStmt>(StepS);
                    if (!Assign)
                    {
                        Session.diagEmitter().reportError<core::DiagnosticKind::SemaComptimeForInvalidHeaderOrSource>(Active->Source, StepS ? StepS->getSourceRange() : Classic->Span, "invalid step statement in classic comptime for");
                        Failed = true;
                        break;
                    }
                    const auto Res = tryAssignComptimeLocal(*Assign, HeaderScope);
                    if (!Res || *Res == StmtOutcome::Failed)
                    {
                        Failed = true;
                        break;
                    }
                }
            }
            for (const hir::DefId HDef : HeaderVarDefs)
            {
                Active->ComptimeLocals.erase(HDef);
            }
        }
        else if (const auto* ForIn = Stmt.Header.forIn())
        {
            const auto Mode = ForIn->BindingMode;
            std::optional<hir::TypeId> ExplicitElemType;
            if (ForIn->Type != nullptr)
            {
                ExplicitElemType = Types.resolveTypeNode(ForIn->Type, CurrentScope, {}, TypePositionKind::ForInBinding, Active->InstanceKey, true);
                INK_RETURN_IF(*ExplicitElemType == Session.typeTable().builtinError(), StmtOutcome::Failed);
            }

            // 1. Check Path A: Template pack identifier (Ts / Ns).
            bool Handled = false;
            if (const auto* IterId = frontend::ast::dynCast<frontend::ast::IdentifierExpr>(ForIn->Iterable))
            {
                if (const auto BoundPack = lookupBoundPackInScopeChain(Session, CurrentScope, IterId->Name); BoundPack && BoundPack->isPack())
                {
                    Handled = true;
                    if (Mode == frontend::ast::ForInBindingMode::Ref)
                    {
                        Session.diagEmitter().reportError<core::DiagnosticKind::SemaComptimeForInvalidHeaderOrSource>(Active->Source, ForIn->Span, "cannot bind mutable reference to template pack element");
                        return StmtOutcome::Failed;
                    }
                    for (const auto& Elem : BoundPack->packElements())
                    {
                        const ComptimeValue Val = Elem.isType() ? ComptimeValue::makeMetaType(Session.typeTable().builtinMetaType(), Elem.typeArg()) : Session.constValPool().get(Elem.valueArg());
                        if (ExplicitElemType && Val.Type != *ExplicitElemType)
                        {
                            Session.diagEmitter().reportError<core::DiagnosticKind::SemaTypeMismatch>(Active->Source, ForIn->Span, formatTypeName(Session, *ExplicitElemType), formatTypeName(Session, Val.Type));
                            Failed = true;
                            break;
                        }
                        const ScopeId IterScope = Session.nameResolver().createScope(CurrentScope, Active->OwnerModule, ScopeKind::LexicalBlock, Active->OwnerDef);
                        if (!BindComptimeValue(IterScope, ForIn->Target, Val, Mode, ForIn->Span))
                        {
                            Failed = true;
                            break;
                        }
                        bool BreakLoop = false;
                        RunIteration(IterScope, BreakLoop, Failed);
                        if (Failed || BreakLoop)
                        {
                            break;
                        }
                    }
                }
                else if (const auto VIt = Active->ValuePacks.find(IterId->Name); VIt != Active->ValuePacks.end())
                {
                    // Path B1: Runtime value parameter pack (`args`).
                    Handled = true;
                    const auto Elements = VIt->second.Elements;
                    for (const auto& Elem : Elements)
                    {
                        const ScopeId IterScope = Session.nameResolver().createScope(CurrentScope, Active->OwnerModule, ScopeKind::LexicalBlock, Active->OwnerDef);
                        const hir::CleanupScopeId BindCleanup = IsBlockBody ? OuterCleanup : CurrentCleanup;
                        const auto& SlotTyInfo = Session.typeTable().get(Elem.SlotType);
                        const bool IsRefSlot = SlotTyInfo.Kind == hir::SemTypeKind::Reference;
                        const hir::TypeId ElemValTy = IsRefSlot ? SlotTyInfo.ElementType : Elem.SlotType;
                        const hir::PlaceCategory ElemCat = IsRefSlot ? (SlotTyInfo.IsConstQual ? hir::PlaceCategory::ConstPlace : hir::PlaceCategory::MutablePlace) : (Elem.Mode == hir::ForwardMode::OwnedRvalue ? hir::PlaceCategory::ConstPlace : hir::PlaceCategory::MutablePlace);
                        if (Mode == frontend::ast::ForInBindingMode::Ref && ElemCat != hir::PlaceCategory::MutablePlace)
                        {
                            Session.diagEmitter().reportError<core::DiagnosticKind::SemaInvalidPlaceWriteOrMutBorrow>(Active->Source, ForIn->Span, "cannot bind mutable reference to immutable pack element");
                            Failed = true;
                            break;
                        }
                        if (ExplicitElemType && ElemValTy != *ExplicitElemType)
                        {
                            Session.diagEmitter().reportError<core::DiagnosticKind::SemaTypeMismatch>(Active->Source, ForIn->Span, formatTypeName(Session, *ExplicitElemType), formatTypeName(Session, ElemValTy));
                            Failed = true;
                            break;
                        }
                        const auto* BName = ForIn->Target ? ForIn->Target->name() : nullptr;
                        if (BName && BName->isIdentifier())
                        {
                            const core::Name Name = BName->identifier();
                            const auto* SlotRef = Active->Builder->buildSlotRef(Elem.RootSlot, Elem.SlotType, IsRefSlot ? hir::PlaceCategory::ConstPlace : ElemCat, ForIn->Span);
                            const hir::HirExpr* ElemPlace = IsRefSlot ? Active->Builder->buildDeref(SlotRef, ElemValTy, ElemCat, ForIn->Span) : SlotRef;
                            CheckedExprResult ElemRes;
                            ElemRes.Type = ElemValTy;
                            ElemRes.Category = ElemCat;
                            ElemRes.Payload = ElemPlace;

                            const bool BindAsRef = Mode == frontend::ast::ForInBindingMode::Ref || Mode == frontend::ast::ForInBindingMode::ConstRef;
                            const hir::TypeId LocalTy = BindAsRef ? Session.typeTable().internReference(ElemValTy, Mode == frontend::ast::ForInBindingMode::ConstRef ? hir::Qualifier::Const : hir::Qualifier::Mut) : ElemValTy;
                            const hir::HirExpr* InitHir = BindAsRef ? bindReference(ElemRes, LocalTy, ReferenceUse::Local, ForIn->Span) : initializeOwnedValue(ElemRes, ForIn->Span);
                            if (InitHir == nullptr)
                            {
                                Failed = true;
                                break;
                            }
                            SemDeclHeader LH;
                            LH.OwnerDef = Active->OwnerDef;
                            LH.LexicalScope = IterScope;
                            LH.Kind = SemDeclKind::LocalVar;
                            LH.Name = Name;
                            LH.Origin.Source = Active->Source;
                            LH.Origin.Span = ForIn->Span;
                            const hir::DefId LDef = Session.allocateDefId(Active->OwnerModule, std::move(LH));
                            SemVarDetail LD;
                            LD.Type = LocalTy;
                            LD.Mutability = Mode == frontend::ast::ForInBindingMode::Var ? frontend::ast::MutabilityKind::Var : frontend::ast::MutabilityKind::Const;
                            LD.HasInitializer = true;
                            Session.storeVarDetail(LDef, std::move(LD));
                            ScopeBindingEntry Entry;
                            Entry.Def = LDef;
                            Entry.IsValueBinding = true;
                            if (!Session.nameResolver().declareSymbol(IterScope, Name, Entry, Active->Source, BName->Span))
                            {
                                Failed = true;
                                break;
                            }
                            const hir::LocalSlotId LocalSlot = Active->Builder->allocateSlot(hir::HirSlotDesc{.Kind = hir::LocalSlotKind::LocalVar, .Name = Name, .Type = LocalTy, .Mutability = LD.Mutability == frontend::ast::MutabilityKind::Var ? hir::Qualifier::Mut : hir::Qualifier::Const, .BindingKind = BindAsRef ? hir::SlotBindingKind::Reference : hir::SlotBindingKind::Value, .Span = ForIn->Span, .DeclarationScope = BindCleanup});
                            if (!BindAsRef)
                            {
                                registerSlotDrop(LocalSlot, LocalTy, BindCleanup, ForIn->Span);
                                Active->LocalBorrowOrigins.emplace(LocalSlot, ForIn->Span);
                            }
                            Active->LocalSlotsByDef[LDef] = LocalSlot;
                            TargetList.push_back(Active->Builder->buildSlotInit(LocalSlot, InitHir, statementTemporaries(InitHir), ForIn->Span));
                        }
                        bool BreakLoop = false;
                        RunIteration(IterScope, BreakLoop, Failed);
                        if (Failed || BreakLoop)
                        {
                            break;
                        }
                    }
                }
            }

            if (!Handled)
            {
                const auto IterateSliceValue = [&](const ComptimeValue& CV) -> bool
                {
                    std::vector<ComptimeValue> SliceElems;
                    bool ReadOk = false;
                    if (CV.Kind == ComptimeValueKind::StaticGlobalSlice)
                    {
                        const auto GSlice = CV.globalSliceValue();
                        ReadOk = GSlice.Length == 0U;
                        if (GSlice.Length > 0U && GSlice.GlobalDef.valid())
                        {
                            if (const auto Mat = Session.findMaterializedGlobalInit(GSlice.GlobalDef, GSlice.HostInstance))
                            {
                                const auto& MatVal = Session.constValPool().get(*Mat);
                                if (MatVal.Kind == ComptimeValueKind::Aggregate && MatVal.Elements.size() >= GSlice.Length)
                                {
                                    SliceElems.assign(MatVal.Elements.begin(), MatVal.Elements.begin() + static_cast<std::ptrdiff_t>(GSlice.Length));
                                    ReadOk = true;
                                }
                            }
                        }
                    }
                    else if (CV.Kind == ComptimeValueKind::SliceView)
                    {
                        if (CV.SliceLen == 0U)
                        {
                            ReadOk = true;
                        }
                        else if (CV.PtrPayload.Origin == PtrOriginKind::ReadonlySequence || CV.PtrPayload.Origin == PtrOriginKind::ComptimeReadonlyCopy)
                        {
                            const auto& Slot = Session.constValPool().getReadonlySlot(CV.PtrPayload.AllocOrBlobId);
                            const std::size_t Start = static_cast<std::size_t>(CV.PtrPayload.Position.SlotIndex);
                            const std::size_t Count = static_cast<std::size_t>(CV.SliceLen);
                            if (Start + Count <= Slot.Elements.size())
                            {
                                SliceElems.assign(Slot.Elements.begin() + static_cast<std::ptrdiff_t>(Start), Slot.Elements.begin() + static_cast<std::ptrdiff_t>(Start + Count));
                                ReadOk = true;
                            }
                        }
                    }
                    else if (CV.Kind == ComptimeValueKind::Aggregate)
                    {
                        SliceElems = CV.Elements;
                        ReadOk = true;
                    }
                    INK_RETURN_IF(!ReadOk, false);
                    for (const auto& Elem : SliceElems)
                    {
                        if (ExplicitElemType && Elem.Type != *ExplicitElemType)
                        {
                            Session.diagEmitter().reportError<core::DiagnosticKind::SemaTypeMismatch>(Active->Source, ForIn->Span, formatTypeName(Session, *ExplicitElemType), formatTypeName(Session, Elem.Type));
                            Failed = true;
                            break;
                        }
                        const ScopeId IterScope = Session.nameResolver().createScope(CurrentScope, Active->OwnerModule, ScopeKind::LexicalBlock, Active->OwnerDef);
                        if (!BindComptimeValue(IterScope, ForIn->Target, Elem, Mode, ForIn->Span))
                        {
                            Failed = true;
                            break;
                        }
                        bool BreakLoop = false;
                        RunIteration(IterScope, BreakLoop, Failed);
                        if (Failed || BreakLoop)
                        {
                            break;
                        }
                    }
                    return true;
                };

                // Probe iterable expression: Path A if constant tuple/array/slice or comptime iterable (__iter__/__next__), Path B if runtime tuple/array!
                const ScopedValue CleanupGuard(Active->CurrentCleanup, OuterCleanup);
                std::optional<hir::TypeId> ExpectedIter;
                if (ExplicitElemType.has_value() && Mode != frontend::ast::ForInBindingMode::Ref && Mode != frontend::ast::ForInBindingMode::ConstRef)
                {
                    ExpectedIter = expectedRangeTypeForElement(ForIn->Iterable, *ExplicitElemType, CurrentScope);
                }

                // In runtime functions, a comptime-for iterable may legally invoke comptime-only reflection/helpers
                // (e.g. `comptime for (f in typeInfo(Self).fields)`). Probe comptime evaluation first; if it evaluates
                // cleanly to a compile-time slice/tuple/array, iterate directly without rejecting comptime calls!
                if (!Active->IsComptimeOnly && Mode != frontend::ast::ForInBindingMode::Ref && Evaluator != nullptr)
                {
                    AttemptDiagnostics ProbeAttempt;
                    AttemptScopeGuard ProbeGuard(Session.diagEmitter(), ProbeAttempt);
                    std::optional<hir::ConstValId> ProbedConst = evalConstantExpr(ForIn->Iterable, ExpectedIter, CurrentScope, Active->Source, false);
                    if (ProbedConst.has_value() && ProbeAttempt.HardErrors == 0U && ProbeAttempt.DeniedWarnings == 0U)
                    {
                        const auto& ProbedVal = Session.constValPool().get(*ProbedConst);
                        const auto& ProbedTy = Session.typeTable().get(ProbedVal.Type);
                        if (ProbedTy.Kind == hir::SemTypeKind::Slice || ProbedTy.Kind == hir::SemTypeKind::Tuple || ProbedTy.Kind == hir::SemTypeKind::Array)
                        {
                            ProbeGuard.finish(AttemptDisposition::Commit);
                            Handled = IterateSliceValue(ProbedVal);
                        }
                        else
                        {
                            ProbeGuard.finish(AttemptDisposition::Discard);
                        }
                    }
                    else
                    {
                        ProbeGuard.finish(AttemptDisposition::Discard);
                    }
                }

                if (!Handled)
                {
                    CheckedExprResult SourceExpr = checkExpr(ForIn->Iterable, CurrentScope, ExpectedIter);
                    SourceExpr = landUntypedToDefault(std::move(SourceExpr), ForIn->Iterable ? ForIn->Iterable->getSourceRange() : ForIn->Span);
                    INK_RETURN_IF(SourceExpr.isError() || SourceExpr.expression() == nullptr, StmtOutcome::Failed);

                    const auto& SrcTyInfo = Session.typeTable().get(SourceExpr.Type);
                    const bool IsTuple = SrcTyInfo.Kind == hir::SemTypeKind::Tuple;
                    const bool IsArray = SrcTyInfo.Kind == hir::SemTypeKind::Array;
                    const bool IsSlice = SrcTyInfo.Kind == hir::SemTypeKind::Slice;

                    // Path A2: Constant aggregate (tuple/array) or constant slice when comptime-only or comptime constant value available!
                    if (SourceExpr.ConstValue.has_value() && (IsTuple || IsArray) && Mode != frontend::ast::ForInBindingMode::Ref)
                    {
                        const auto& CV = Session.constValPool().get(*SourceExpr.ConstValue);
                        if (CV.Kind == ComptimeValueKind::Aggregate)
                        {
                            Handled = IterateSliceValue(CV);
                        }
                    }

                    // Path A3: Constant slice evaluated via ComptimeEvaluator (for comptime slice arrays/globals/reflection slices).
                    if (!Handled && IsSlice && Evaluator != nullptr)
                    {
                        const auto EvalSlice = evalExpansionConstant(ForIn->Iterable, SourceExpr.Type, CurrentScope, "'comptime for' slice source");
                        if (EvalSlice.has_value())
                        {
                            Handled = IterateSliceValue(Session.constValPool().get(*EvalSlice));
                        }
                    }

                    // Path A4: Comptime iterable protocol (__iter__ + __next__ returning optional[Elem], e.g. Range[i32], RangeInclusive, slice[T], array[T, N], user iterables).
                    if (!Handled && Evaluator != nullptr && Mode != frontend::ast::ForInBindingMode::Ref)
                    {
                        const auto SourceSpan = ForIn->Iterable ? ForIn->Iterable->getSourceRange() : ForIn->Span;
                        const core::Name IterName = core::NamePool::instance().intern("__iter__");
                        std::unordered_map<hir::DefId, const hir::MonomorphKey*, hir::DefIdHash> IterHosts;
                        CheckedExprResult ProbeObj;
                        ProbeObj.Type = SourceExpr.Type;
                        ProbeObj.Category = hir::PlaceCategory::ConstPlace;
                        ProbeObj.Payload = SourceExpr.expression();
                        auto IterCands = lookupInstanceMethods(ProbeObj, IterName, SourceSpan, nullptr, nullptr, &IterHosts);
                        auto IterExtLayers = lookupExtendMethodLayers(SourceExpr.Type, hir::PlaceCategory::ConstPlace, IterName, SourceSpan, false, nullptr, &IterHosts);
                        if (IterCands.empty() && !IterExtLayers.empty())
                        {
                            IterCands = std::move(IterExtLayers.front());
                            IterExtLayers.erase(IterExtLayers.begin());
                        }
                        if (!IterCands.empty() || !IterExtLayers.empty())
                        {
                            std::vector<std::vector<hir::DefId>> IterLayers;
                            if (!IterCands.empty())
                            {
                                IterLayers.push_back(std::move(IterCands));
                            }
                            for (auto& L : IterExtLayers)
                            {
                                IterLayers.push_back(std::move(L));
                            }
                            const GenericCallContext IterCtx{.CallScope = CurrentScope, .DefaultHostInstance = Session.typeTable().get(SourceExpr.Type).InstanceKey, .HostInstances = &IterHosts};
                            CandidateDiagnostics IterTrial;
                            std::optional<DirectCallPlan> IterPlan;
                            {
                                CandidateEffectScope Effect(Session.diagEmitter(), IterTrial);
                                SfinaeDiagTrap Trap(Session.diagEmitter());
                                IterPlan = Overloads.resolveLayeredCall("__iter__", IterLayers, {}, {}, true, Active->Source, SourceSpan, true, SourceExpr.expression(), {}, {}, &IterCtx);
                            }
                            if (IterPlan.has_value())
                            {
                                const hir::TypeId IterType = IterPlan->Detail->Signature.CanonicalSig.ReturnType;
                                const core::Name NextName = core::NamePool::instance().intern("__next__");
                                std::unordered_map<hir::DefId, const hir::MonomorphKey*, hir::DefIdHash> NextHosts;
                                CheckedExprResult IterProbe;
                                IterProbe.Type = IterType;
                                IterProbe.Category = hir::PlaceCategory::MutablePlace;
                                IterProbe.Payload = SourceExpr.expression();
                                auto NextCands = lookupInstanceMethods(IterProbe, NextName, SourceSpan, nullptr, nullptr, &NextHosts);
                                auto NextExtLayers = lookupExtendMethodLayers(IterType, hir::PlaceCategory::MutablePlace, NextName, SourceSpan, false, nullptr, &NextHosts);
                                if (!NextCands.empty() || !NextExtLayers.empty())
                                {
                                    std::vector<std::vector<hir::DefId>> NextLayers;
                                    if (!NextCands.empty())
                                    {
                                        NextLayers.push_back(std::move(NextCands));
                                    }
                                    for (auto& L : NextExtLayers)
                                    {
                                        NextLayers.push_back(std::move(L));
                                    }
                                    const GenericCallContext NextCtx{.CallScope = CurrentScope, .DefaultHostInstance = Session.typeTable().get(IterType).InstanceKey, .HostInstances = &NextHosts};
                                    CandidateDiagnostics NextTrial;
                                    std::optional<DirectCallPlan> NextPlan;
                                    {
                                        CandidateEffectScope Effect(Session.diagEmitter(), NextTrial);
                                        SfinaeDiagTrap Trap(Session.diagEmitter());
                                        NextPlan = Overloads.resolveLayeredCall("__next__", NextLayers, {}, {}, true, Active->Source, SourceSpan, true, SourceExpr.expression(), {}, {}, &NextCtx);
                                    }
                                    if (NextPlan.has_value())
                                    {
                                        const hir::TypeId OptType = NextPlan->Detail->Signature.CanonicalSig.ReturnType;
                                        const auto OptMethods = findIterationMethods(Session, OptType, Active->Source, SourceSpan);
                                        if (OptMethods.HasValue.valid() && OptMethods.Take.valid())
                                        {
                                            const hir::TypeId ElemTy = Session.typeTable().get(OptType).InstanceKey->CanonicalArgs.front().typeArg();
                                            hir::HirArena ScratchArena;
                                            hir::HirBuilder ScratchBuilder(ScratchArena, Session.typeTable(), originRegistrar(Session));
                                            const hir::HirFunctionHeader ScratchHeader{.OwnerDef = Active->OwnerDef, .InstanceKey = Active->InstanceKey, .Signature = hir::SemFuncSig{.ReturnType = Session.typeTable().builtinVoid()}, .IsComptimeOnly = true, .Source = Active->Source, .Span = SourceSpan};
                                            auto ScratchState = ActiveFuncState::beginFunction(ScratchBuilder, ScratchHeader);
                                            ScratchState.OwnerModule = Active->OwnerModule;
                                            ScratchState.CurrentHygiene = Active->CurrentHygiene;
                                            ScratchState.CurrentCallSiteHygiene = Active->CurrentCallSiteHygiene;
                                            ScratchState.IsComptimeOnly = true;
                                            ScratchState.IsScratchComptimeBuilder = true;
                                            ScratchState.ComptimeLocals = Active->ComptimeLocals;
                                            ScratchState.ControlDepth = Active->ControlDepth;
                                            CheckedExprResult EvalSrc;
                                            {
                                                const ScopedValue Guard(Active, &ScratchState);
                                                EvalSrc = checkExpr(ForIn->Iterable, CurrentScope, ExpectedIter);
                                                EvalSrc = landUntypedToDefault(std::move(EvalSrc), SourceSpan);
                                            }
                                            if (!EvalSrc.isError() && EvalSrc.expression() != nullptr)
                                            {
                                                const hir::CleanupScopeId RootCleanup = ScratchBuilder.pushCleanupScope(ScratchState.CurrentCleanup);
                                                const hir::HirBlockStmt* EmptyRoot = ScratchBuilder.buildBlock(RootCleanup, {}, SourceSpan);
                                                auto MutableScratch = ScratchBuilder.sealBeforeFlow(EmptyRoot);
                                                const hir::HirFuncBody* FinalScratch = ScratchBuilder.finalizeAfterFlow(std::move(MutableScratch));
                                                const hir::ResolvedMethodRef IterRef{IterPlan->Header->Def, IterPlan->InstanceKey};
                                                const hir::ResolvedMethodRef NextRef{NextPlan->Header->Def, NextPlan->InstanceKey};
                                                auto Collected = Evaluator->evaluateIterableElements(FinalScratch, EvalSrc.expression(), IterRef, IterType, NextRef, OptType, OptMethods.HasValue, OptMethods.Take, ElemTy, Active->Source, SourceSpan);
                                                if (Collected.has_value())
                                                {
                                                    Handled = true;
                                                    for (const auto& Elem : *Collected)
                                                    {
                                                        if (ExplicitElemType && Elem.Type != *ExplicitElemType)
                                                        {
                                                            Session.diagEmitter().reportError<core::DiagnosticKind::SemaTypeMismatch>(Active->Source, ForIn->Span, formatTypeName(Session, *ExplicitElemType), formatTypeName(Session, Elem.Type));
                                                            Failed = true;
                                                            break;
                                                        }
                                                        const ScopeId IterScope = Session.nameResolver().createScope(CurrentScope, Active->OwnerModule, ScopeKind::LexicalBlock, Active->OwnerDef);
                                                        if (!BindComptimeValue(IterScope, ForIn->Target, Elem, Mode, ForIn->Span))
                                                        {
                                                            Failed = true;
                                                            break;
                                                        }
                                                        bool BreakLoop = false;
                                                        RunIteration(IterScope, BreakLoop, Failed);
                                                        if (Failed || BreakLoop)
                                                        {
                                                            break;
                                                        }
                                                    }
                                                }
                                                else if (!IsTuple && !IsArray)
                                                {
                                                    if (auto* Diag = std::get_if<core::Diagnostic>(&Collected.error()))
                                                    {
                                                        static_cast<void>(Session.diagEmitter().emitErrorDiagnostic(std::move(*Diag)));
                                                    }
                                                    return StmtOutcome::Failed;
                                                }
                                            }
                                        }
                                    }
                                }
                            }
                        }
                    }

                    // Path B2: Runtime tuple or runtime fixed array!
                    if (!Handled && (IsTuple || IsArray))
                    {
                        Handled = true;
                        const std::size_t Count = IsTuple ? SrcTyInfo.TupleElements.size() : static_cast<std::size_t>(SrcTyInfo.ArrayCount);
                        if (Mode == frontend::ast::ForInBindingMode::Ref && SourceExpr.Category == hir::PlaceCategory::ConstPlace)
                        {
                            Session.diagEmitter().reportError<core::DiagnosticKind::SemaInvalidPlaceWriteOrMutBorrow>(Active->Source, ForIn->Span, "cannot bind mutable reference to immutable source");
                            return StmtOutcome::Failed;
                        }
                        // Evaluate runtime source ONCE into a ScopeTemporary (for rvalue) or borrow reference (for place) in OuterCleanup!
                        const bool IsRvalueSrc = SourceExpr.Category == hir::PlaceCategory::Rvalue;
                        const hir::PlaceCategory BaseCat = IsRvalueSrc ? hir::PlaceCategory::MutablePlace : SourceExpr.Category;
                        const hir::TypeId HolderTy = IsRvalueSrc ? SourceExpr.Type : Session.typeTable().internReference(SourceExpr.Type, BaseCat == hir::PlaceCategory::MutablePlace ? hir::Qualifier::Mut : hir::Qualifier::Const);
                        const hir::LocalSlotId SrcSlot = Active->Builder->allocateSlot(hir::HirSlotDesc{.Kind = hir::LocalSlotKind::ScopeTemporary, .Type = HolderTy, .Mutability = BaseCat == hir::PlaceCategory::MutablePlace ? hir::Qualifier::Mut : hir::Qualifier::Const, .BindingKind = IsRvalueSrc ? hir::SlotBindingKind::Value : hir::SlotBindingKind::Reference, .Span = ForIn->Iterable->getSourceRange(), .DeclarationScope = OuterCleanup});
                        if (IsRvalueSrc)
                        {
                            registerSlotDrop(SrcSlot, SourceExpr.Type, OuterCleanup, ForIn->Iterable->getSourceRange());
                            const auto* OwnedSrc = initializeOwnedValue(SourceExpr, ForIn->Iterable->getSourceRange());
                            INK_RETURN_IF(!OwnedSrc, StmtOutcome::Failed);
                            TargetList.push_back(Active->Builder->buildSlotInit(SrcSlot, OwnedSrc, statementTemporaries(OwnedSrc), ForIn->Iterable->getSourceRange()));
                        }
                        else
                        {
                            const auto* RefSrc = bindReference(SourceExpr, HolderTy, ReferenceUse::Local, ForIn->Iterable->getSourceRange());
                            INK_RETURN_IF(!RefSrc, StmtOutcome::Failed);
                            TargetList.push_back(Active->Builder->buildSlotInit(SrcSlot, RefSrc, statementTemporaries(RefSrc), ForIn->Iterable->getSourceRange()));
                        }

                        const auto USizeTy = Session.typeTable().builtinSizeInt(hir::Signedness::Unsigned);
                        const auto USizeBits = static_cast<std::uint32_t>(Session.target().pointerWidth());
                        for (std::size_t Idx = 0U; Idx < Count; ++Idx)
                        {
                            const hir::TypeId ElemTy = IsTuple ? SrcTyInfo.TupleElements[Idx] : SrcTyInfo.ElementType;
                            if (ExplicitElemType && ElemTy != *ExplicitElemType)
                            {
                                Session.diagEmitter().reportError<core::DiagnosticKind::SemaTypeMismatch>(Active->Source, ForIn->Span, formatTypeName(Session, *ExplicitElemType), formatTypeName(Session, ElemTy));
                                Failed = true;
                                break;
                            }
                            const ScopeId IterScope = Session.nameResolver().createScope(CurrentScope, Active->OwnerModule, ScopeKind::LexicalBlock, Active->OwnerDef);
                            const hir::HirExpr* SlotRef = Active->Builder->buildSlotRef(SrcSlot, HolderTy, IsRvalueSrc ? BaseCat : hir::PlaceCategory::ConstPlace, ForIn->Span);
                            const hir::HirExpr* BasePlace = IsRvalueSrc ? SlotRef : Active->Builder->buildDeref(SlotRef, SourceExpr.Type, BaseCat, ForIn->Span);
                            const hir::HirExpr* ElemPlace = nullptr;
                            if (IsTuple)
                            {
                                ElemPlace = Active->Builder->buildTupleElement(BasePlace, static_cast<std::uint32_t>(Idx), ElemTy, BaseCat, hir::PackedAccess::Aligned, ForIn->Span);
                            }
                            else
                            {
                                const auto IdxBits = core::IntegerBits::fromUnsigned(USizeBits, Idx);
                                const hir::ConstValId IdxVal = Session.constValPool().intern(ComptimeValue::makeUnsignedInt(USizeTy, *IdxBits));
                                const hir::HirExpr* IdxExpr = Active->Builder->buildConstVal(IdxVal, USizeTy, hir::PlaceCategory::Rvalue, ForIn->Span);
                                ElemPlace = Active->Builder->buildArrayOrSliceIndex(BasePlace, IdxExpr, ElemTy, BaseCat, hir::BoundsCheckMode::Unchecked, hir::PackedAccess::Aligned, ForIn->Span);
                            }
                            const auto* BName = ForIn->Target ? ForIn->Target->name() : nullptr;
                            if (BName && BName->isIdentifier())
                            {
                                const core::Name Name = BName->identifier();
                                CheckedExprResult ElemRes;
                                ElemRes.Type = ElemTy;
                                ElemRes.Category = BaseCat;
                                ElemRes.Payload = ElemPlace;
                                const bool BindAsRef = Mode == frontend::ast::ForInBindingMode::Ref || Mode == frontend::ast::ForInBindingMode::ConstRef;
                                const hir::TypeId LocalTy = BindAsRef ? Session.typeTable().internReference(ElemTy, Mode == frontend::ast::ForInBindingMode::ConstRef ? hir::Qualifier::Const : hir::Qualifier::Mut) : ElemTy;
                                const hir::HirExpr* InitHir = BindAsRef ? bindReference(ElemRes, LocalTy, ReferenceUse::Local, ForIn->Span) : initializeOwnedValue(ElemRes, ForIn->Span);
                                if (InitHir == nullptr)
                                {
                                    Failed = true;
                                    break;
                                }
                                SemDeclHeader LH;
                                LH.OwnerDef = Active->OwnerDef;
                                LH.LexicalScope = IterScope;
                                LH.Kind = SemDeclKind::LocalVar;
                                LH.Name = Name;
                                LH.Origin.Source = Active->Source;
                                LH.Origin.Span = ForIn->Span;
                                const hir::DefId LDef = Session.allocateDefId(Active->OwnerModule, std::move(LH));
                                SemVarDetail LD;
                                LD.Type = LocalTy;
                                LD.Mutability = Mode == frontend::ast::ForInBindingMode::Var ? frontend::ast::MutabilityKind::Var : frontend::ast::MutabilityKind::Const;
                                LD.HasInitializer = true;
                                Session.storeVarDetail(LDef, std::move(LD));
                                ScopeBindingEntry Entry;
                                Entry.Def = LDef;
                                Entry.IsValueBinding = true;
                                if (!Session.nameResolver().declareSymbol(IterScope, Name, Entry, Active->Source, BName->Span))
                                {
                                    Failed = true;
                                    break;
                                }
                                const hir::CleanupScopeId ElemCleanup = IsBlockBody ? OuterCleanup : CurrentCleanup;
                                const hir::LocalSlotId LocalSlot = Active->Builder->allocateSlot(hir::HirSlotDesc{.Kind = hir::LocalSlotKind::LocalVar, .Name = Name, .Type = LocalTy, .Mutability = LD.Mutability == frontend::ast::MutabilityKind::Var ? hir::Qualifier::Mut : hir::Qualifier::Const, .BindingKind = BindAsRef ? hir::SlotBindingKind::Reference : hir::SlotBindingKind::Value, .Span = ForIn->Span, .DeclarationScope = ElemCleanup});
                                if (!BindAsRef)
                                {
                                    registerSlotDrop(LocalSlot, LocalTy, ElemCleanup, ForIn->Span);
                                    Active->LocalBorrowOrigins.emplace(LocalSlot, ForIn->Span);
                                }
                                Active->LocalSlotsByDef[LDef] = LocalSlot;
                                TargetList.push_back(Active->Builder->buildSlotInit(LocalSlot, InitHir, statementTemporaries(InitHir), ForIn->Span));
                            }
                            bool BreakLoop = false;
                            RunIteration(IterScope, BreakLoop, Failed);
                            if (Failed || BreakLoop)
                            {
                                break;
                            }
                        }
                    }
                }

                if (!Handled)
                {
                    Session.diagEmitter().reportError<core::DiagnosticKind::SemaComptimeForInvalidHeaderOrSource>(Active->Source, ForIn->Iterable ? ForIn->Iterable->getSourceRange() : ForIn->Span, "iteration source is not a pack, tuple, array, slice, or iterable");
                    return StmtOutcome::Failed;
                }
            }
        }

        if (Failed)
        {
            return StmtOutcome::Failed;
        }
        if (IsBlockBody)
        {
            Output.push_back(Active->Builder->buildBlock(OuterCleanup, OuterStmts, Span, OuterBreakId));
            return StmtOutcome::Emitted;
        }
        return Output.size() == OutputBefore ? StmtOutcome::NoRuntimeEffect : StmtOutcome::Emitted;
    }

    bool TypeChecker::executeComptimeBlockDecl(const StaticValidationItem& Item, const hir::MonomorphKey* InstanceKey)
    {
        INK_RETURN_IF(Item.BlockAst == nullptr || Item.BlockAst->Body == nullptr, true);
        const ModuleId OwnerMod = Session.nameResolver().scope(Item.LexicalScope).OwnerModule;
        core::SourceId Source;
        if (const SourceModuleProvider* SrcMod = Session.getSourceModule(OwnerMod))
        {
            Source = SrcMod->sourceId();
        }
        const LintSnapshotGuard LintGuard(Session.lintScopes(), Item.InheritedAllowLintMask);
        hir::HirArena ScratchArena;
        hir::HirBuilder ScratchBuilder(ScratchArena, Session.typeTable(), originRegistrar(Session));
        const hir::HirFunctionHeader Header{.OwnerDef = Item.TargetDeclDef, .InstanceKey = InstanceKey, .Signature = hir::SemFuncSig{.ReturnType = Session.typeTable().builtinVoid()}, .IsComptimeOnly = true, .InheritedAllowLintMask = Item.InheritedAllowLintMask, .Source = Source, .Span = Item.BlockAst->getSourceRange()};
        auto State = ActiveFuncState::beginFunction(ScratchBuilder, Header);
        State.OwnerModule = OwnerMod;
        State.IsComptimeOnly = true;
        State.IsScratchComptimeBuilder = true;

        const std::uint64_t ErrorsBefore = Session.diagEmitter().hardErrorCount();
        const hir::HirBlockStmt* RootBlock = nullptr;
        {
            const ScopedValue ActiveGuard(Active, &State);
            RootBlock = checkBlockStmt(Item.BlockAst->Body, Item.LexicalScope, State.CurrentCleanup, true);
        }
        INK_RETURN_IF(State.StatementFailed || State.Unsupported || Session.diagEmitter().hardErrorCount() > ErrorsBefore, false);

        const auto Lookup = [this, Owner = OwnerMod](ProtocolOpKind Op, hir::TypeId Type, core::SourceId Site, core::SourceRange Range)
        {
            return queryProtocol(Op, Type, Owner, {}, Site, Range);
        };
        const auto ReadBody = [this](hir::ResolvedMethodRef Method, core::SourceId Src, core::SourceRange Spn) -> const hir::HirFuncBody*
        {
            const auto Key = QueryKey::makeBody({Method.MethodDef, Method.InstanceKey});
            INK_RETURN_IF(Session.queryEngine().isActiveOnStack(Key), nullptr);
            if (!Session.findLoweredBody(Key.Body))
            {
                static_cast<void>(checkAndLowerFunctionBody(Method.MethodDef, Method.InstanceKey, Src, Spn));
            }
            return Session.readFunctionBody(Method, Src, Spn);
        };
        FlowAnalyzer Flow(Session, Lookup, ReadBody);
        hir::MutableHirFuncBody MutableBody = ScratchBuilder.sealBeforeFlow(RootBlock);
        INK_RETURN_IF(!Flow.analyzeFunction(MutableBody) || Session.diagEmitter().hardErrorCount() > ErrorsBefore, false);
        const hir::HirFuncBody* FinalBody = ScratchBuilder.finalizeAfterFlow(std::move(MutableBody));
        INK_RETURN_IF(Evaluator == nullptr, false);
        return Evaluator->executeExpansionComptimeBlock(FinalBody, FinalBody->RootBlock, Source, Item.BlockAst->getSourceRange());
    }
} // namespace ink::sema
