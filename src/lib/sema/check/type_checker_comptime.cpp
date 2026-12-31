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
#include "ink/sema/diagnostics/sfinae_trap.h"
#include "ink/sema/expand/attribute_resolver.h"
#include "ink/sema/expand/quote_splice_engine.h"
#include "ink/sema/flow/flow_analyzer.h"
#include "ink/sema/query/query_engine.h"
#include "ink/sema/resolve/hygiene_table.h"
#include "ink/sema/resolve/name_resolver.h"
#include "ink/sema/resolve/operator_protocol.h"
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
        bool analyzeExpansionStatements(FlowAnalyzer& Flow, hir::MutableHirFuncBody& Body, const ComptimeEvaluator* Evaluator)
        {
            return Flow.analyzeFunction(Body, [Evaluator](std::uint64_t Key)
                                        {
                                            return Evaluator && Evaluator->persistentBinding(Key).State == PersistentComptimeVarState::Initialized;
                                        });
        }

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

    bool TypeChecker::closeComptimeScope(ScopeId Scope, std::uint32_t Epoch)
    {
        if (Scope.valid())
        {
            std::erase_if(Active->ComptimeLocals, [&](const auto& Entry)
                          {
                              const auto* Var = Session.findVarDetail(Entry.first);
                              return Var && Var->DefinitionScope == Scope;
                          });
        }
        if (auto Error = Evaluator->endLexicalBlockHeapScopeAndVerify(Epoch))
        {
            Session.diagEmitter().emitErrorDiagnostic(std::move(*Error));
            return false;
        }
        return true;
    }

    bool TypeChecker::bindComptimeLocal(hir::DefId Def, hir::TypeId Type, bool Mutable, std::optional<hir::ConstValId> Value, core::SourceRange Span)
    {
        // Each mutable binding has exactly one backing allocation. A scratch body
        // borrows that allocation. A runtime use only sees its current snapshot.
        const bool Persistent = Evaluator && (Mutable || !Value || !hir::hasTypeFlag(Session.typeTable().get(Type).Flags, hir::TypeFlags::HasTrivialDrop));
        if (Persistent)
        {
            Evaluator->registerPersistentComptimeVar(Def.packed(), Active->ControlDepth, Type, !Mutable, Active->Source, Span);
            if (Value)
            {
                if (auto Error = Evaluator->initializePersistent(Def.packed(), Session.constValPool().get(*Value), Active->Source, Span))
                {
                    Session.diagEmitter().emitErrorDiagnostic(std::move(*Error));
                    return false;
                }
            }
            Value.reset();
        }
        Active->ComptimeLocals.insert_or_assign(Def, ComptimeLocal{Value, Active->ControlDepth, Persistent});
        return true;
    }

    CheckedExprResult TypeChecker::readComptimeLocal(hir::DefId Def, core::SourceRange Span, bool BorrowOriginal)
    {
        const auto Local = Active->ComptimeLocals.find(Def)->second;
        const auto* Var = Session.findVarDetail(Def);
        const auto* Header = Session.findLoadedDeclHeader(Def);
        const auto Name = Header->Name;
        const bool IsConst = Var->Mutability == frontend::ast::MutabilityKind::Const;
        auto Snapshot = Local.Value;
        if (Local.BorrowedAddress)
        {
            const auto& Address = Session.constValPool().get(*Local.BorrowedAddress);
            const auto& VarInfo = Session.typeTable().get(Var->Type);
            const bool VarIsRef = VarInfo.Kind == hir::SemTypeKind::Reference;
            const hir::TypeId TargetType = VarIsRef ? VarInfo.ElementType : Var->Type;
            const hir::PlaceCategory PlaceCat = (VarIsRef && !VarInfo.IsConstQual) ? hir::PlaceCategory::MutablePlace : hir::PlaceCategory::ConstPlace;
            if (Active->IsScratchComptimeBuilder || BorrowOriginal || Active->IsComptimeOnly)
            {
                const auto Ptr = buildConstantRvalue(*Local.BorrowedAddress, Span);
                CheckedExprResult Result;
                Result.Type = TargetType;
                Result.Category = PlaceCat;
                Result.Payload = Active->Builder->buildDeref(Ptr.expression(), Result.Type, Result.Category, Span);
                return Result;
            }
            auto Value = Evaluator->mutableAllocTable().readAt(Address.PtrPayload, TargetType, Session.constValPool(), Active->Source, Span);
            if (!Value)
            {
                Session.diagEmitter().emitErrorDiagnostic(std::move(Value.error()));
                return CheckedExprResult::error(Session.typeTable().builtinError());
            }
            Snapshot = Session.constValPool().intern(std::move(*Value));
        }
        else if (Local.Persistent)
        {
            const auto Binding = Evaluator->persistentBinding(Def.packed());
            if (Active->IsScratchComptimeBuilder || BorrowOriginal)
            {
                const bool Writable = Local.ControlDepth == Active->ControlDepth && (!IsConst || Binding.State == PersistentComptimeVarState::Uninitialized);
                const auto [It, Inserted] = Active->OriginalSlots.try_emplace(Def);
                if (Inserted)
                {
                    It->second = Active->Builder->allocateSlot(hir::HirSlotDesc{.Kind = hir::LocalSlotKind::OuterComptimeVar, .Name = Name, .Type = Var->Type, .Mutability = Writable ? hir::Qualifier::Mut : hir::Qualifier::Const, .BindingKind = hir::SlotBindingKind::Value, .Span = Span, .DeclarationScope = Active->CurrentCleanup, .OuterComptimeVarKey = Def.packed()});
                }
                CheckedExprResult Result;
                Result.Type = Var->Type;
                Result.Category = Writable ? hir::PlaceCategory::MutablePlace : hir::PlaceCategory::ConstPlace;
                Result.Payload = Active->Builder->buildSlotRef(It->second, Result.Type, Result.Category, Span);
                return Result;
            }
            if (Binding.State == PersistentComptimeVarState::Initialized)
            {
                auto Read = Evaluator->readPersistentComptimeVarSnapshot(Def.packed(), Active->Source, Span);
                if (!Read)
                {
                    Session.diagEmitter().emitErrorDiagnostic(std::move(Read.error()));
                    return {};
                }
                Snapshot = Session.constValPool().intern(std::move(*Read));
            }
        }
        if (!Snapshot)
        {
            Session.diagEmitter().reportError<core::DiagnosticKind::SemaUseOfUninitializedVar>(Active->Source, Span, core::NamePool::instance().text(Name));
            return CheckedExprResult::error(Session.typeTable().builtinError());
        }
        auto Value = readComptimeValue(*Snapshot, Span, MaterializeTargetKind::ReadonlyShared);
        INK_RETURN_IF(Value.isError() || Active->IsComptimeOnly || !IsConst, Value);
        INK_RETURN_IF(Session.typeTable().requiresTargetLayout(Value.Type) && !Layouts.computeLayout(Value.Type, Active->Source, Span), CheckedExprResult{});
        Value.Category = hir::PlaceCategory::ConstPlace;
        Value.Payload = Active->Builder->buildConstVal(*Value.ConstValue, Value.Type, Value.Category, Span);
        return Value;
    }

    bool TypeChecker::executeComptimeSimple(const frontend::ast::Stmt* Stmt, ScopeId Scope)
    {
        INK_RETURN_IF(!Stmt || !Evaluator, false);
        hir::HirArena Arena;
        hir::HirBuilder Builder(Arena, Session.typeTable(), originRegistrar(Session));
        const hir::HirFunctionHeader Header{.OwnerDef = Active->OwnerDef, .InstanceKey = Active->InstanceKey, .Signature = hir::SemFuncSig{.ReturnType = Session.typeTable().builtinVoid()}, .IsComptimeOnly = true, .Source = Active->Source, .Span = Stmt->getSourceRange()};
        auto State = ActiveFuncState::beginFunction(Builder, Header);
        State.OwnerModule = Active->OwnerModule;
        State.CurrentHygiene = Active->CurrentHygiene;
        State.CurrentCallSiteHygiene = Active->CurrentCallSiteHygiene;
        State.IsScratchComptimeBuilder = true;
        State.IsExpansionConstant = Active->IsExpansionConstant;
        State.ExpansionConstantContext = Active->ExpansionConstantContext;
        State.ComptimeLocals = Active->ComptimeLocals;
        State.ControlDepth = Active->ControlDepth;
        const ScopedValue Guard(Active, &State);
        const auto Cleanup = Builder.pushCleanupScope(State.CurrentCleanup);
        std::vector<const hir::HirStmt*> Statements;
        INK_RETURN_IF(appendStmt(Stmt, Scope, Cleanup, Statements) == StmtOutcome::Failed || State.StatementFailed, false);
        const auto* Root = Builder.buildBlock(Cleanup, Statements, Stmt->getSourceRange());
        auto Body = Builder.sealBeforeFlow(Root);
        FlowAnalyzer Flow(Session, [this](ProtocolOpKind Op, hir::TypeId Type, core::SourceId Site, core::SourceRange Range)
                          {
                              return queryProtocol(Op, Type, Active->OwnerModule, {}, Site, Range);
                          });
        INK_RETURN_IF(!analyzeExpansionStatements(Flow, Body, Evaluator), false);
        const auto* Checked = Builder.finalizeAfterFlow(std::move(Body));
        const auto Previous = Evaluator->replaceExpansionBoundary(State.ControlDepth);
        const bool Ok = Evaluator->executeExpansionComptimeBlock(Checked, Root, Active->Source, Stmt->getSourceRange());
        Evaluator->replaceExpansionBoundary(Previous);
        return Ok;
    }

    std::optional<hir::ConstValId> TypeChecker::evalExpansionConstant(const frontend::ast::Expr* Expr, std::optional<hir::TypeId> ExpectedType, ScopeId Scope, std::string_view ContextDesc)
    {
        INK_RETURN_IF(Expr == nullptr, std::nullopt);
        hir::HirArena ScratchArena;
        hir::HirBuilder ScratchBuilder(ScratchArena, Session.typeTable(), originRegistrar(Session));
        const auto ParamScope = ScratchBuilder.beginFunction(hir::HirFunctionHeader{.OwnerDef = Active ? Active->OwnerDef : hir::DefId{}, .InstanceKey = Active ? Active->InstanceKey : nullptr, .Signature = hir::SemFuncSig{.ReturnType = Session.typeTable().builtinVoid()}, .IsComptimeOnly = true, .Source = Active->Source, .Span = Expr->getSourceRange()});
        const auto ScratchScope = ScratchBuilder.pushCleanupScope(ParamScope);

        ActiveFuncState State{.OwnerDef = Active->OwnerDef, .InstanceKey = Active->InstanceKey, .OwnerModule = Active->OwnerModule, .Source = Active->Source, .CurrentHygiene = Active->CurrentHygiene, .CurrentCallSiteHygiene = Active->CurrentCallSiteHygiene, .IsComptimeOnly = true, .IsExpansionConstant = true, .ExpansionConstantContext = ContextDesc, .IsScratchComptimeBuilder = true, .ComptimeLocals = Active->ComptimeLocals, .CurrentCleanup = ScratchScope, .Builder = &ScratchBuilder};
        State.ControlDepth = Active->ControlDepth;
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
            if (auto Value = Session.findBoundSpliceValue(Splice.Substitution, false))
            {
                return Value;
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
            Val = Session.findBoundSpliceValue(Dyn.Substitution, true);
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

    bool TypeChecker::expandExprSpliceSequence(const frontend::ast::SpliceExpr& Splice, ScopeId CurrentScope, core::SourceRange Span, std::vector<const frontend::ast::Expr*>& OutExprs)
    {
        const auto Val = resolveSpliceConstant(Splice, CurrentScope);
        INK_RETURN_IF(!Val, false);
        const HygieneId SiteHyg = Active->CurrentHygiene.valid() ? Active->CurrentHygiene : Session.hygieneTable().rootHygieneForModule(Active->OwnerModule);
        QuoteSpliceEngine Engine(Session, Evaluator);
        auto Seq = Engine.spliceSequence(*Val, frontend::ast::CodeSlotKind::Expr, SiteHyg, Active->OwnerModule, Splice.DollarTokenOrdinal, Active->Source, Span);
        if (!Seq)
        {
            Session.diagEmitter().emitErrorDiagnostic(std::move(Seq.error()));
            return false;
        }
        std::uint32_t Index = 0U;
        for (const SplicedCodeSlot& Item : *Seq)
        {
            if (Item.Slot.Expression != nullptr)
            {
                Active->SplicedExpressions[Item.Slot.Expression] = {Item.AppliedHygiene, Item.CallSiteHygiene, {ExpansionPointKind::Splice, expressionModule(), Splice.DollarTokenOrdinal, Index++}};
                OutExprs.push_back(Item.Slot.Expression);
            }
        }
        return true;
    }

    TypeChecker::StmtOutcome TypeChecker::appendSpliceStmtItem(const frontend::ast::SpliceExpr& Splice, bool IsPackExpansion, ScopeId CurrentScope, hir::CleanupScopeId CurrentCleanup, std::vector<const hir::HirStmt*>& Output, core::SourceRange Span)
    {
        const auto Val = resolveSpliceConstant(Splice, CurrentScope);
        INK_RETURN_IF(!Val, StmtOutcome::Failed);
        const HygieneId CallSiteHyg = Active->CurrentHygiene.valid() ? Active->CurrentHygiene : Session.hygieneTable().rootHygieneForModule(Active->OwnerModule);
        QuoteSpliceEngine Engine(Session, Evaluator);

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
            const auto Module = expressionModule();
            std::uint32_t Index = 0U;
            for (const SplicedCodeSlot& Item : *SplicedList)
            {
                const ScopedValue CallSiteGuard(Active->CurrentCallSiteHygiene, CallSiteHyg);
                const ScopedValue HygGuard(Active->CurrentHygiene, Item.AppliedHygiene);
                for (const frontend::ast::Stmt* Child : Item.Slot.Statements)
                {
                    const ScopedExpressionExpansion Expansion(*Active, {ExpansionPointKind::Splice, Module, Splice.DollarTokenOrdinal, Index++});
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
                const auto Module = expressionModule();
                std::uint32_t Index = 0U;
                const ScopedValue HygGuard(Active->CurrentHygiene, Spliced->AppliedHygiene);
                for (const frontend::ast::Stmt* Child : Spliced->Slot.Statements)
                {
                    const ScopedExpressionExpansion Expansion(*Active, {ExpansionPointKind::Splice, Module, Splice.DollarTokenOrdinal, Index++});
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
                const ScopedExpressionExpansion Expansion(*Active, {ExpansionPointKind::Splice, expressionModule(), Splice.DollarTokenOrdinal, 0U});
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
        INK_RETURN_IF(!analyzeExpansionStatements(Flow, MutableBody, Evaluator) || Session.diagEmitter().hardErrorCount() > ErrorsBefore, StmtOutcome::Failed);
        const hir::HirFuncBody* FinalBody = ScratchBuilder.finalizeAfterFlow(std::move(MutableBody));
        INK_RETURN_IF(Evaluator == nullptr, StmtOutcome::Failed);
        const auto Previous = Evaluator->replaceExpansionBoundary(State.ControlDepth);
        const bool Ok = Evaluator->executeExpansionComptimeBlock(FinalBody, FinalBody->RootBlock, Active->Source, Stmt.getSourceRange());
        Evaluator->replaceExpansionBoundary(Previous);
        return Ok ? StmtOutcome::NoRuntimeEffect : StmtOutcome::Failed;
    }

    bool TypeChecker::expandDeclarationFor(const frontend::ast::ForHeader& Header, ScopeId Parent, HygieneId Hygiene, core::SourceId Source, const std::function<bool(ScopeId)>& Visit)
    {
        hir::HirArena Scratch;
        hir::HirBuilder Builder(Scratch, Session.typeTable(), originRegistrar(Session));
        const auto& Scope = Session.nameResolver().scope(Parent);
        auto State = ActiveFuncState::beginFunction(Builder, {.OwnerDef = Scope.OwnerDecl, .Signature = {.ReturnType = Session.typeTable().builtinVoid()}, .IsComptimeOnly = true, .Source = Source, .Span = Header.Span});
        State.OwnerModule = Scope.OwnerModule;
        State.CurrentHygiene = Hygiene;
        State.IsScratchComptimeBuilder = true;
        if (Active)
        {
            State.ComptimeLocals = Active->ComptimeLocals;
            State.ControlDepth = Active->ControlDepth;
        }
        const ScopedValue Guard(Active, &State);
        return expandComptimeHeader(Header, Parent, Visit, nullptr);
    }

    bool TypeChecker::expandComptimeHeader(const frontend::ast::ForHeader& Header, ScopeId Parent, const std::function<bool(ScopeId)>& Visit, CheckedExprResult* RuntimeSource)
    {
        namespace ast = frontend::ast;
        INK_RETURN_IF(!Evaluator, false);
        auto& Names = Session.nameResolver();
        auto& Table = Session.typeTable();
        const bool Decl = RuntimeSource == nullptr;
        const auto Source = Active->Source;
        const auto ScopeKindForRound = Decl ? ScopeKind::ComptimeDeclForIter : ScopeKind::LexicalBlock;
        const auto Invalid = [&](std::string_view Why)
        {
            Session.diagEmitter().reportError<core::DiagnosticKind::SemaComptimeForInvalidHeaderOrSource>(Source, Header.Span, Why);
            return false;
        };
        const auto Step = [&]()
        {
            if (auto Error = Evaluator->consumeExpansionStep(Source, Header.Span))
            {
                Session.diagEmitter().emitErrorDiagnostic(std::move(*Error));
                return false;
            }
            return !Session.options().Cancel.isCancelled();
        };
        const auto Define = [&](ScopeId Scope, core::Name Name, const ComptimeValue& Value, bool Mutable, core::SourceRange Span, bool Borrow = false, const ConstPtrVal* Address = nullptr) -> hir::DefId
        {
            SemDeclHeader H;
            H.OwnerDef = Active->OwnerDef;
            H.LexicalScope = Scope;
            H.Kind = SemDeclKind::LocalVar;
            H.Name = Name;
            H.IsComptime = true;
            H.Hygiene = Active->CurrentHygiene;
            H.Origin.Source = Source;
            H.Origin.Span = Span;
            const auto Def = Session.allocateDefId(Active->OwnerModule, std::move(H));
            SemVarDetail Var;
            Var.Type = Value.Type;
            Var.Mutability = Mutable ? ast::MutabilityKind::Var : ast::MutabilityKind::Const;
            Var.HasInitializer = true;
            Var.DefinitionScope = Scope;
            Session.storeVarDetail(Def, std::move(Var));
            ScopeBindingEntry Entry;
            Entry.Def = Def;
            Entry.Hygiene = Active->CurrentHygiene;
            Entry.IsValueBinding = true;
            Entry.IsComptimeConst = !Mutable;
            Entry.IsComptimeVar = Mutable;
            INK_RETURN_IF(!Names.declareSymbol(Scope, Name, Entry, Source, Span), hir::DefId{});
            if (Value.Kind == ComptimeValueKind::MetaType)
            {
                Names.scope(Scope).BoundTemplateArgs[Name] = hir::GenericArg::makeType(Value.metaTypeValue());
            }
            const auto ValueId = Session.constValPool().intern(Value);
            if (Borrow)
            {
                ComptimeLocal Local{ValueId, Active->ControlDepth};
                if (Address)
                {
                    Local.BorrowedAddress = Session.constValPool().intern(ComptimeValue::makePointer(Table.internPointer(Value.Type, hir::Qualifier::Const), *Address));
                    Local.Value.reset();
                }
                Active->ComptimeLocals.insert_or_assign(Def, Local);
            }
            else
            {
                INK_RETURN_IF(!bindComptimeLocal(Def, Value.Type, Mutable, ValueId, Span), hir::DefId{});
            }
            if (Decl && Names.scope(Scope).Kind == ScopeKindForRound)
            {
                Session.registerComptimeConstVal(Def, nullptr, ValueId);
            }
            return Def;
        };
        ScopeId InitScope;
        bool Ok = true;
        const auto RunRound = [&](const auto& Bind)
        {
            const auto Round = Names.createScope(Parent, Active->OwnerModule, ScopeKindForRound, Active->OwnerDef);
            const auto Epoch = Evaluator->beginLexicalBlockHeapScope();
            Ok = Bind(Round);
            const bool Continue = Ok && Visit(Round);
            Ok = closeComptimeScope(Round, Epoch) && Ok;
            return Continue && Ok;
        };
        const auto Expand = [&]() -> bool
        {
            if (const auto* Classic = Header.classic())
            {
                InitScope = Names.createScope(Parent, Active->OwnerModule, ScopeKind::HeaderInit, Active->OwnerDef);
                std::vector<std::pair<core::Name, hir::DefId>> Counters;
                if (const auto* Init = Classic->Init.decl())
                {
                    const auto* Var = ast::dynCast<ast::VarDecl>(Init);
                    INK_RETURN_IF(!Var, Invalid("classic loop requires a variable declaration"));
                    for (const auto& Binding : Var->Bindings)
                    {
                        const auto* Name = Binding.Target ? Binding.Target->name() : nullptr;
                        INK_RETURN_IF(!Name || !Name->isIdentifier() || !Binding.Init, Invalid("expected initialized loop counter"));
                        std::optional<hir::TypeId> Type;
                        if (Binding.Type)
                        {
                            Type = Types.resolveTypeNode(Binding.Type, InitScope, {}, TypePositionKind::LocalVar, Active->InstanceKey, true);
                            INK_RETURN_IF(*Type == Table.builtinError(), false);
                            INK_RETURN_IF(Table.get(*Type).Kind == hir::SemTypeKind::Reference, Invalid("a loop counter cannot be a reference"));
                        }
                        const auto Value = evalExpansionConstant(Binding.Init, Type, InitScope, "loop initializer");
                        INK_RETURN_IF(!Value, false);
                        const auto Def = Define(InitScope, Name->identifier(), Session.constValPool().get(*Value), Var->Mutability == ast::MutabilityKind::Var, Binding.Span);
                        INK_RETURN_IF(!Def.valid(), false);
                        Counters.emplace_back(Name->identifier(), Def);
                    }
                }
                for (const auto* Init : Classic->Init.stmts())
                {
                    INK_RETURN_IF(!executeComptimeSimple(Init, InitScope), false);
                }
                for (;;)
                {
                    if (Classic->Condition)
                    {
                        const auto Condition = evalExpansionConstant(Classic->Condition, Table.builtinBool(), InitScope, "loop condition");
                        INK_RETURN_IF(!Condition, false);
                        INK_RETURN_IF(!Session.constValPool().get(*Condition).boolValue(), true);
                    }
                    INK_RETURN_IF(!Step(), false);
                    const auto BindCounters = [&](ScopeId Round)
                    {
                        for (const auto& [Name, Def] : Counters)
                        {
                            const auto& Local = Active->ComptimeLocals.find(Def)->second;
                            if (Local.Value)
                            {
                                INK_RETURN_IF(!Define(Round, Name, Session.constValPool().get(*Local.Value), false, Header.Span).valid(), false);
                            }
                            else
                            {
                                auto Value = Evaluator->readPersistentComptimeVarSnapshot(Def.packed(), Source, Header.Span);
                                if (!Value)
                                {
                                    Session.diagEmitter().emitErrorDiagnostic(std::move(Value.error()));
                                    return false;
                                }
                                INK_RETURN_IF(!Define(Round, Name, *Value, false, Header.Span).valid(), false);
                            }
                        }
                        return true;
                    };
                    INK_RETURN_IF(!RunRound(BindCounters), Ok);
                    for (const auto* Statement : Classic->StepStmts)
                    {
                        INK_RETURN_IF(!executeComptimeSimple(Statement, InitScope), false);
                    }
                }
            }
            const auto* For = Header.forIn();
            INK_RETURN_IF(!For || !For->Iterable || !For->Target, Invalid("expected an iteration source"));
            const auto Span = For->Iterable->getSourceRange();
            const auto Mode = For->BindingMode;
            const bool Borrow = Mode == ast::ForInBindingMode::ConstRef;
            std::optional<hir::TypeId> Expected;
            if (For->Type)
            {
                Expected = Types.resolveTypeNode(For->Type, Parent, {}, TypePositionKind::ForInBinding, Active->InstanceKey, true);
                INK_RETURN_IF(*Expected == Table.builtinError(), false);
            }
            const auto Emit = [&](const ComptimeValue& Element, const ConstPtrVal* Address = nullptr)
            {
                if (!Step())
                {
                    Ok = false;
                    return false;
                }
                return RunRound([&](ScopeId Round)
                                {
                                    const auto Bind = [&](this auto&& Self, const ast::BindingTarget* Target, const ComptimeValue& Value) -> bool
                                    {
                                        if (Target->isTuple())
                                        {
                                            const auto Items = Target->elements();
                                            INK_RETURN_IF(Table.get(Value.Type).Kind != hir::SemTypeKind::Tuple || Items.size() != Value.Elements.size(), Invalid("tuple binding arity mismatch"));
                                            for (std::size_t I = 0U; I < Items.size(); ++I)
                                            {
                                                const auto* Child = Items[I].subTarget();
                                                INK_RETURN_IF(!Child || !Self(Child, Value.Elements[I]), false);
                                            }
                                            return true;
                                        }
                                        const auto* Name = Target->name();
                                        INK_RETURN_IF(!Name || Name->isDiscard(), true);
                                        return Name->isIdentifier() && Define(Round, Name->identifier(), Value, Mode == ast::ForInBindingMode::Var, Name->Span, Borrow, Address).valid();
                                    };
                                    if (Expected && Element.Type != *Expected)
                                    {
                                        auto Item = buildConstantRvalue(Session.constValPool().intern(Element), For->Span);
                                        if (Borrow)
                                        {
                                            Session.diagEmitter().reportError<core::DiagnosticKind::SemaTypeMismatch>(Source, For->Span, formatTypeName(Session, *Expected), formatTypeName(Session, Element.Type));
                                            Ok = false;
                                            return false;
                                        }
                                        Item = finalizeUntypedOrConvert(std::move(Item), Expected, For->Span);
                                        if (Item.isError() || !Item.ConstValue)
                                        {
                                            Ok = false;
                                            return false;
                                        }
                                        return Bind(For->Target, Session.constValPool().get(*Item.ConstValue));
                                    }
                                    return Bind(For->Target, Element);
                                });
            };
            if (const auto* Id = ast::dynCast<ast::IdentifierExpr>(For->Iterable))
            {
                if (const auto Pack = lookupBoundPackInScopeChain(Session, Parent, Id->Name); Pack && Pack->isPack())
                {
                    INK_RETURN_IF(Mode == ast::ForInBindingMode::Ref, Invalid("cannot bind a mutable reference to a template pack"));
                    for (const auto& Item : Pack->packElements())
                    {
                        const auto Value = Item.isType() ? ComptimeValue::makeMetaType(Table.builtinMetaType(), Item.typeArg()) : Session.constValPool().get(Item.valueArg());
                        INK_RETURN_IF(!Emit(Value), Ok);
                    }
                    return Ok;
                }
            }
            const auto ExpectedSource = Expected && !Borrow && Mode != ast::ForInBindingMode::Ref ? expectedRangeTypeForElement(For->Iterable, *Expected, Parent) : std::nullopt;
            hir::HirArena Scratch;
            hir::HirBuilder Builder(Scratch, Table, originRegistrar(Session));
            auto State = ActiveFuncState::beginFunction(Builder, {.OwnerDef = Active->OwnerDef, .InstanceKey = Active->InstanceKey, .Signature = {.ReturnType = Table.builtinVoid()}, .IsComptimeOnly = true, .Source = Source, .Span = Span});
            State.OwnerModule = Active->OwnerModule;
            State.CurrentHygiene = Active->CurrentHygiene;
            State.CurrentCallSiteHygiene = Active->CurrentCallSiteHygiene;
            State.IsScratchComptimeBuilder = true;
            State.IsComptimeOnly = true;
            State.ComptimeLocals = Active->ComptimeLocals;
            State.LocalSlotsByDef = Active->LocalSlotsByDef;
            State.ControlDepth = Active->ControlDepth;
            State.ValuePacks = Active->ValuePacks;
            State.ForwardParamModes = Active->ForwardParamModes;
            bool Runtime = false;
            State.CurrentCleanup = Builder.pushCleanupScope(State.CurrentCleanup);
            State.RuntimeIterationDependency = &Runtime;
            CheckedExprResult Checked;
            {
                const ScopedValue Guard(Active, &State);
                AttemptDiagnostics Attempt;
                AttemptScopeGuard DiagnosticGuard(Session.diagEmitter(), Attempt);
                CandidateDiagnostics Effects;
                {
                    CandidateEffectScope Probe(Session.diagEmitter(), Effects);
                    Checked = checkExpr(For->Iterable, Parent, ExpectedSource);
                    Checked = landUntypedToDefault(std::move(Checked), Span);
                }
                const bool Committed = Session.queryEngine().finishCandidateEffects(Effects, !Runtime && !Checked.isError());
                DiagnosticGuard.finish(Runtime ? AttemptDisposition::Discard : AttemptDisposition::Commit);
                INK_RETURN_IF(!Runtime && !Committed, false);
            }
            if (Runtime)
            {
                INK_RETURN_IF(!RuntimeSource, Invalid("declaration loops require an expansion-time constant"));
                *RuntimeSource = checkExpr(For->Iterable, Parent, ExpectedSource);
                *RuntimeSource = landUntypedToDefault(std::move(*RuntimeSource), Span);
                return !RuntimeSource->isError() && RuntimeSource->expression();
            }
            INK_RETURN_IF(Mode == ast::ForInBindingMode::Ref, Invalid("cannot bind a mutable reference to a compile-time element"));
            INK_RETURN_IF(Checked.isError() || !Checked.expression(), false);
            const auto& Ty = Table.get(Checked.Type);
            if (Ty.Kind == hir::SemTypeKind::Array || Ty.Kind == hir::SemTypeKind::Tuple || Ty.Kind == hir::SemTypeKind::Slice)
            {
                // Read each element from the same storage the source expression
                // selected. A previous iteration can have mutated a later element.
                auto& Ledger = Evaluator->mutableAllocTable();
                const auto EmitStorage = [&](const ConstPtrVal& Base, std::uint64_t Count)
                {
                    const bool Tuple = Ty.Kind == hir::SemTypeKind::Tuple;
                    for (std::uint64_t Index = 0U; Index < Count; ++Index)
                    {
                        const auto Type = Tuple ? Ty.TupleElements[Index] : Ty.ElementType;
                        auto Ptr = Tuple ? Ledger.projectField(Base, Checked.Type, static_cast<std::uint32_t>(Index), Type, true, false, Source, Span) : Ledger.projectIndex(Base, Checked.Type, Index, Count, Ty.Kind == hir::SemTypeKind::Slice, true, Source, Span);
                        if (!Ptr)
                        {
                            Session.diagEmitter().emitErrorDiagnostic(std::move(Ptr.error()));
                            return false;
                        }
                        auto Element = Ledger.readAt(*Ptr, Type, Session.constValPool(), Source, Span);
                        if (!Element)
                        {
                            Session.diagEmitter().emitErrorDiagnostic(std::move(Element.error()));
                            return false;
                        }
                        INK_RETURN_IF(!Emit(*Element, &*Ptr), Ok);
                    }
                    return true;
                };
                if (!Checked.ConstValue && Checked.Category != hir::PlaceCategory::Rvalue && Ty.Kind != hir::SemTypeKind::Slice)
                {
                    CheckedExprResult Address;
                    Address.Type = Table.internPointer(Checked.Type, hir::Qualifier::Const);
                    Address.Payload = Builder.buildAddressOf(Checked.expression(), Address.Type, Span);
                    std::optional<hir::ConstValId> Pointer;
                    {
                        const ScopedValue Guard(Active, &State);
                        Pointer = evaluateHirWithComptime(Address, Span, true, false, MaterializeTargetKind::OwnedTargetSlot);
                    }
                    INK_RETURN_IF(!Pointer, false);
                    const auto& Value = Session.constValPool().get(*Pointer);
                    INK_RETURN_IF(Value.Kind != ComptimeValueKind::Pointer, Invalid("iteration requires addressable element storage"));
                    return EmitStorage(Value.PtrPayload, Ty.Kind == hir::SemTypeKind::Tuple ? Ty.TupleElements.size() : Ty.ArrayCount);
                }
                auto Id = Checked.ConstValue;
                if (!Id)
                {
                    const ScopedValue Guard(Active, &State);
                    Id = evaluateHirWithComptime(Checked, Span, true, false, MaterializeTargetKind::OwnedTargetSlot);
                }
                INK_RETURN_IF(!Id, false);
                const auto& Value = Session.constValPool().get(*Id);
                if (Value.Kind == ComptimeValueKind::Aggregate)
                {
                    const auto Count = Ty.Kind == hir::SemTypeKind::Array ? Ty.ArrayCount : Value.Elements.size();
                    for (std::uint64_t Index = 0U; Index < Count; ++Index)
                    {
                        const auto* Element = Value.projectedElement(Index);
                        INK_RETURN_IF(!Element, Invalid("array element is missing"));
                        INK_RETURN_IF(!Emit(*Element), Ok);
                    }
                    return Ok;
                }
                if (Value.Kind == ComptimeValueKind::StaticGlobalSlice)
                {
                    const auto Slice = Value.globalSliceValue();
                    INK_RETURN_IF(!Slice.Length, true);
                    const auto Initializer = Session.findMaterializedGlobalInit(Slice.GlobalDef, Slice.HostInstance);
                    INK_RETURN_IF(!Initializer, Invalid("slice storage unavailable"));
                    const auto& Base = Session.constValPool().get(*Initializer);
                    for (std::uint64_t Index = 0U; Index < Slice.Length; ++Index)
                    {
                        INK_RETURN_IF(Index > UINT64_MAX - Slice.Offset, Invalid("slice offset overflow"));
                        const auto* Element = Base.projectedElement(Slice.Offset + Index);
                        INK_RETURN_IF(!Element, Invalid("slice element is missing"));
                        INK_RETURN_IF(!Emit(*Element), Ok);
                    }
                    return Ok;
                }
                INK_RETURN_IF(Value.Kind != ComptimeValueKind::SliceView, Invalid("expected compile-time sequence"));
                return EmitStorage(Value.PtrPayload, Value.SliceLen);
            }
            const auto Resolve = [&](std::string_view Name, hir::TypeId Type, hir::PlaceCategory Category) -> std::optional<DirectCallPlan>
            {
                CheckedExprResult Receiver;
                Receiver.Type = Type;
                Receiver.Category = Category;
                Receiver.Payload = Builder.buildTrap(hir::HirTrapKind::Unreachable, Type, Span);
                const auto Method = core::NamePool::instance().intern(Name);
                CandidateHosts Hosts;
                auto Direct = lookupInstanceMethods(Receiver, Method, Span, nullptr, nullptr, &Hosts);
                auto Layers = lookupExtendMethodLayers(Type, Category, Method, Span, false, nullptr, &Hosts);
                if (!Direct.empty())
                {
                    Layers.insert(Layers.begin(), std::move(Direct));
                }
                INK_RETURN_IF(Layers.empty(), std::nullopt);
                const GenericCallContext Context{.CallScope = Parent, .DefaultHostInstance = Table.get(Type).InstanceKey, .HostInstances = &Hosts};
                return Overloads.resolveLayeredCall(Name, Layers, {}, {}, true, Source, Span, true, Receiver.expression(), {}, {}, &Context);
            };
            const auto Iter = Resolve(protocolName(ProtocolMethod::Iter), Checked.Type, hir::PlaceCategory::ConstPlace);
            INK_RETURN_IF(!Iter, Invalid("expected an iterable compile-time source"));
            const auto IterType = Iter->Detail->Signature.CanonicalSig.ReturnType;
            const auto Next = Resolve(protocolName(ProtocolMethod::Next), IterType, hir::PlaceCategory::MutablePlace);
            INK_RETURN_IF(!Next, Invalid("iterator has no applicable __next__"));
            const auto OptType = Next->Detail->Signature.CanonicalSig.ReturnType;
            const auto Methods = findIterationMethods(Session, OptType, Source, Span);
            const auto Read = Borrow ? Methods.Borrow : Methods.Take;
            INK_RETURN_IF(!Methods.HasValue.valid() || !Read.valid(), Invalid("__next__ must return optional[T]"));
            const auto ElementType = Table.get(OptType).InstanceKey->CanonicalArgs.front().typeArg();
            const auto* Root = Builder.buildBlock(State.CurrentCleanup, {}, Span);
            const auto* Body = Builder.finalizeAfterFlow(Builder.sealBeforeFlow(Root));
            const auto Result = Evaluator->evaluateIterableElements(Body, Checked.expression(), {Iter->Header->Def, Iter->InstanceKey}, IterType, {Next->Header->Def, Next->InstanceKey}, OptType, Methods.HasValue, Read, ElementType, Source, Span, Borrow, Emit);
            if (!Result)
            {
                if (const auto* Diag = std::get_if<core::Diagnostic>(&Result.error()))
                {
                    Session.diagEmitter().emitErrorDiagnostic(*Diag);
                }
                return false;
            }
            return Ok;
        };
        const auto Epoch = Evaluator->beginLexicalBlockHeapScope();
        Evaluator->beginExpansionBudgetScope();
        const auto Saved = Evaluator->saveBudget();
        const bool Success = Expand();
        const bool Clean = closeComptimeScope(InitScope, Epoch);
        if (Session.queryEngine().hasPendingExpansionWait())
        {
            Evaluator->restoreBudget(Saved);
        }
        Evaluator->endExpansionBudgetScope();
        return Success && Clean;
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
        namespace ast = frontend::ast;
        const auto* For = Stmt.Header.forIn();
        const auto Mode = For ? For->BindingMode : ast::ForInBindingMode::Const;
        const bool Ref = Mode == ast::ForInBindingMode::Ref || Mode == ast::ForInBindingMode::ConstRef;
        bool Failed = false;
        std::optional<hir::TypeId> Expected;
        const auto BindRuntime = [&](CheckedExprResult Item, ScopeId Scope, hir::CleanupScopeId Cleanup, std::vector<const hir::HirStmt*>& Statements)
        {
            if (For->Type && !Expected)
            {
                Expected = Types.resolveTypeNode(For->Type, CurrentScope, {}, TypePositionKind::ForInBinding, Active->InstanceKey, true);
                INK_RETURN_IF(*Expected == Session.typeTable().builtinError(), false);
            }
            const auto BindingSpan = For->Span;
            const auto* Target = For->Target;
            const auto Mut = Mode == ast::ForInBindingMode::Var ? ast::MutabilityKind::Var : ast::MutabilityKind::Const;
            const ast::VarBinding Binding{.Target = Target, .Type = For->Type, .Span = BindingSpan};
            const ast::VarDecl Decl(ast::DeclSlotKind::Local, nullptr, Mut, {&Binding, 1U}, ast::TokenOrigin{}, BindingSpan);
            const auto Order = ++Session.nameResolver().scope(Scope).CurrentOrder;
            if (Target->isTuple())
            {
                return checkTupleBinding(Decl, Binding, Scope, Cleanup, Order, Statements, &Item);
            }
            const auto* Name = Target->name();
            INK_RETURN_IF(!Name, false);
            const hir::HirExpr* Init = nullptr;
            if (Ref)
            {
                if (Expected && Item.Type != *Expected)
                {
                    Session.diagEmitter().reportError<core::DiagnosticKind::SemaTypeMismatch>(Active->Source, BindingSpan, formatTypeName(Session, *Expected), formatTypeName(Session, Item.Type));
                    return false;
                }
                const auto Reference = Session.typeTable().internReference(Item.Type, Mode == ast::ForInBindingMode::Ref ? hir::Qualifier::Mut : hir::Qualifier::Const);
                Init = bindReference(Item, Reference, ReferenceUse::Local, BindingSpan);
                Item.Type = Reference;
            }
            else
            {
                if (Expected)
                {
                    Item = finalizeUntypedOrConvert(std::move(Item), Expected, BindingSpan);
                    INK_RETURN_IF(Item.isError(), false);
                }
                Init = initializeOwnedValue(Item, BindingSpan);
            }
            INK_RETURN_IF(!Init, false);
            const auto Id = Name->isDiscard() ? core::NAME_None : Name->identifier();
            return publishLocal(Decl, Scope, Cleanup, Order, Id, BindingSpan, Name->Span, Item.Type, Init, true, std::nullopt, Statements);
        };

        std::uint32_t IterationIndex = 0;
        const auto RunIteration = [&](ScopeId IterScope, const CheckedExprResult* Item) -> bool
        {
            const ScopedExpressionExpansion Expansion(*Active, {ExpansionPointKind::ComptimeForIter, expressionModule(), Stmt.ForTokenOrdinal, IterationIndex++});
            const ScopedValue HygieneGuard(Active->CurrentHygiene, Active->CurrentHygiene);
            const std::uint32_t IterContinueId = IsBlockBody ? Active->NextTargetId++ : 0U;
            const hir::CleanupScopeId IterCleanup = IsBlockBody ? Active->Builder->pushCleanupScope(OuterCleanup) : OuterCleanup;
            const LabelTargetKind TargetKind = IsBlockBody ? LabelTargetKind::ComptimeForBlock : LabelTargetKind::ComptimeForSplice;
            // Both exits lower to block breaks. Cleanup ranges exclude their target,
            // so the retained scope is the parent of the block being exited.
            if (!pushLabelTarget(TargetKind, OuterBreakId, CurrentCleanup, IterContinueId, OuterCleanup, Label, Span))
            {
                Failed = true;
                return false;
            }
            const ScopedLabelFrame LabelGuard(Active->Labels);
            std::vector<const hir::HirStmt*> IterStmts;
            std::vector<const hir::HirStmt*>& DestStmts = IsBlockBody ? IterStmts : TargetList;
            const ScopedValue IterCleanupGuard(Active->CurrentCleanup, IterCleanup);
            if (Item && !BindRuntime(*Item, IterScope, IterCleanup, DestStmts))
            {
                Failed = true;
                return false;
            }
            if (SpliceDeclBody != nullptr && SpliceDeclBody->Splice != nullptr)
            {
                if (appendSpliceStmtItem(*SpliceDeclBody->Splice, SpliceDeclBody->IsPackExpansion, IterScope, IterCleanup, DestStmts, SpliceDeclBody->getSourceRange()) == StmtOutcome::Failed)
                {
                    Failed = true;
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
                    Failed = true;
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
                        return false;
                    }
                }
                else
                {
                    return false;
                }
            }
            return !Failed;
        };
        const auto RuntimeRound = [&](const hir::HirExpr* Place, hir::TypeId Type, hir::PlaceCategory Category)
        {
            if (auto Error = Evaluator->consumeExpansionStep(Active->Source, Span))
            {
                Session.diagEmitter().emitErrorDiagnostic(std::move(*Error));
                Failed = true;
                return false;
            }
            CheckedExprResult Item;
            Item.Type = Type;
            Item.Category = Category;
            Item.Payload = Place;
            const auto Scope = Session.nameResolver().createScope(CurrentScope, Active->OwnerModule, ScopeKind::LexicalBlock, Active->OwnerDef);
            const auto Epoch = Evaluator->beginLexicalBlockHeapScope();
            const bool Continue = RunIteration(Scope, &Item);
            Failed |= !closeComptimeScope(Scope, Epoch);
            return Continue && !Failed;
        };
        const auto Expand = [&]() -> bool
        {
            if (For)
            {
                if (const auto* Id = ast::dynCast<ast::IdentifierExpr>(For->Iterable))
                {
                    if (const auto VIt = Active->ValuePacks.find(Id->Name); VIt != Active->ValuePacks.end())
                    {
                        const auto Elements = VIt->second.Elements;
                        for (const auto& Elem : Elements)
                        {
                            const auto Value = readPackElement(Elem, For->Span);
                            if (!RuntimeRound(Value.expression(), Value.Type, Value.Category))
                            {
                                break;
                            }
                        }
                        return !Failed;
                    }
                }
            }
            const ScopedValue OuterGuard(Active->CurrentCleanup, OuterCleanup);
            CheckedExprResult SourceExpr;
            if (!expandComptimeHeader(Stmt.Header, CurrentScope, [&](ScopeId Round)
                                      {
                                          return RunIteration(Round, nullptr);
                                      },
                                      &SourceExpr))
            {
                return false;
            }
            INK_RETURN_IF(!SourceExpr.expression(), !Failed);
            const auto& SrcTyInfo = Session.typeTable().get(SourceExpr.Type);
            const bool IsTuple = SrcTyInfo.Kind == hir::SemTypeKind::Tuple;
            if (!For || (!IsTuple && SrcTyInfo.Kind != hir::SemTypeKind::Array))
            {
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaComptimeForInvalidHeaderOrSource>(Active->Source, Span, "runtime iteration requires a tuple or a fixed array");
                return false;
            }
            const auto Count = IsTuple ? SrcTyInfo.TupleElements.size() : SrcTyInfo.ArrayCount;
            if (Mode == ast::ForInBindingMode::Ref && SourceExpr.Category != hir::PlaceCategory::MutablePlace)
            {
                const bool MutableRefs = IsTuple && std::ranges::all_of(SrcTyInfo.TupleElements, [&](hir::TypeId Type)
                                                                        {
                                                                            const auto& T = Session.typeTable().get(Type);
                                                                            return T.Kind == hir::SemTypeKind::Reference && !T.IsConstQual;
                                                                        });
                if (!MutableRefs)
                {
                    Session.diagEmitter().reportError<core::DiagnosticKind::SemaInvalidPlaceWriteOrMutBorrow>(Active->Source, For->Span, "mutable iteration requires a mutable source place");
                    return false;
                }
            }
            const bool IsRvalueSrc = SourceExpr.Category == hir::PlaceCategory::Rvalue;
            const hir::PlaceCategory BaseCat = IsRvalueSrc ? hir::PlaceCategory::MutablePlace : SourceExpr.Category;
            const hir::TypeId HolderTy = IsRvalueSrc ? SourceExpr.Type : Session.typeTable().internReference(SourceExpr.Type, BaseCat == hir::PlaceCategory::MutablePlace ? hir::Qualifier::Mut : hir::Qualifier::Const);
            const hir::LocalSlotId SrcSlot = Active->Builder->allocateSlot(hir::HirSlotDesc{.Kind = hir::LocalSlotKind::ScopeTemporary, .Type = HolderTy, .Mutability = BaseCat == hir::PlaceCategory::MutablePlace ? hir::Qualifier::Mut : hir::Qualifier::Const, .BindingKind = IsRvalueSrc ? hir::SlotBindingKind::Value : hir::SlotBindingKind::Reference, .Span = For->Iterable->getSourceRange(), .DeclarationScope = OuterCleanup});
            if (IsRvalueSrc)
            {
                registerSlotDrop(SrcSlot, SourceExpr.Type, OuterCleanup, For->Iterable->getSourceRange());
                const auto* OwnedSrc = initializeOwnedValue(SourceExpr, For->Iterable->getSourceRange());
                INK_RETURN_IF(!OwnedSrc, false);
                TargetList.push_back(Active->Builder->buildSlotInit(SrcSlot, OwnedSrc, statementTemporaries(OwnedSrc), For->Iterable->getSourceRange()));
            }
            else
            {
                const auto* RefSrc = bindReference(SourceExpr, HolderTy, ReferenceUse::Local, For->Iterable->getSourceRange());
                INK_RETURN_IF(!RefSrc, false);
                TargetList.push_back(Active->Builder->buildSlotInit(SrcSlot, RefSrc, statementTemporaries(RefSrc), For->Iterable->getSourceRange()));
            }

            const auto USizeTy = Session.typeTable().builtinSizeInt(hir::Signedness::Unsigned);
            const auto USizeBits = static_cast<std::uint32_t>(Session.target().pointerWidth());

            for (std::size_t Idx = 0U; Idx < Count; ++Idx)
            {
                const hir::TypeId ElemTy = IsTuple ? SrcTyInfo.TupleElements[Idx] : SrcTyInfo.ElementType;
                const hir::HirExpr* SlotRef = Active->Builder->buildSlotRef(SrcSlot, HolderTy, IsRvalueSrc ? BaseCat : hir::PlaceCategory::ConstPlace, For->Span);
                const hir::HirExpr* BasePlace = IsRvalueSrc ? SlotRef : Active->Builder->buildDeref(SlotRef, SourceExpr.Type, BaseCat, For->Span);
                const hir::HirExpr* ElemPlace = nullptr;
                if (IsTuple)
                {
                    ElemPlace = Active->Builder->buildTupleElement(BasePlace, static_cast<std::uint32_t>(Idx), ElemTy, BaseCat, hir::PackedAccess::Aligned, For->Span);
                }
                else
                {
                    const auto IdxBits = core::IntegerBits::fromUnsigned(USizeBits, Idx);
                    const hir::ConstValId IdxVal = Session.constValPool().intern(ComptimeValue::makeUnsignedInt(USizeTy, *IdxBits));
                    const hir::HirExpr* IdxExpr = Active->Builder->buildConstVal(IdxVal, USizeTy, hir::PlaceCategory::Rvalue, For->Span);
                    ElemPlace = Active->Builder->buildArrayOrSliceIndex(BasePlace, IdxExpr, ElemTy, BaseCat, hir::BoundsCheckMode::Unchecked, hir::PackedAccess::Aligned, For->Span);
                }

                const auto& Type = Session.typeTable().get(ElemTy);
                if (Type.Kind == hir::SemTypeKind::Reference)
                {
                    const auto Category = Type.IsConstQual ? hir::PlaceCategory::ConstPlace : hir::PlaceCategory::MutablePlace;
                    INK_RETURN_IF(!RuntimeRound(Active->Builder->buildDeref(ElemPlace, Type.ElementType, Category, For->Span), Type.ElementType, Category), !Failed);
                }
                else if (!RuntimeRound(ElemPlace, ElemTy, BaseCat))
                {
                    break;
                }
            }
            return !Failed;
        };
        INK_RETURN_IF(!Evaluator, StmtOutcome::Failed);
        Evaluator->beginExpansionBudgetScope();
        const bool Ok = Expand();
        Evaluator->endExpansionBudgetScope();
        INK_RETURN_IF(!Ok, StmtOutcome::Failed);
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
        const auto Source = Item.Source;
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
        INK_RETURN_IF(!analyzeExpansionStatements(Flow, MutableBody, Evaluator) || Session.diagEmitter().hardErrorCount() > ErrorsBefore, false);
        const hir::HirFuncBody* FinalBody = ScratchBuilder.finalizeAfterFlow(std::move(MutableBody));
        INK_RETURN_IF(Evaluator == nullptr, false);
        return Evaluator->executeExpansionComptimeBlock(FinalBody, FinalBody->RootBlock, Source, Item.BlockAst->getSourceRange());
    }
} // namespace ink::sema
