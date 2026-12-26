#include "ink/sema/check/type_checker.h"

#include "ink/core/diagnostic/diagnostic.h"
#include "ink/core/name/name_pool.h"
#include "ink/core/numeric/integer_bits.h"
#include "ink/hir/hir_builder.h"
#include "ink/sema/check/conversion_checker.h"
#include "ink/sema/comptime/comptime_value.h"
#include "ink/sema/diagnostics/lint_registry.h"
#include "ink/sema/diagnostics/sema_diag_emitter.h"
#include "ink/sema/flow/flow_analyzer.h"
#include "ink/sema/query/query_engine.h"
#include "ink/sema/resolve/hygiene_table.h"
#include "ink/sema/resolve/name_resolver.h"
#include "ink/sema/session/module_interface.h"
#include "ink/sema/session/sem_decl.h"
#include "ink/sema/session/sema_session.h"
#include "ink/sema/types/type_resolver.h"
#include "scalar_constant_folder.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <string>
#include <utility>

namespace ink::sema
{
    namespace
    {
        auto originRegistrar(SemaSession& Session)
        {
            return [&Session](core::SourceId Source, core::SourceRange Span, hir::HirOriginId Parent)
            {
                HirSourceOrigin Origin;
                if (const auto* Context = Session.findHirOrigin(Parent))
                {
                    Origin = *Context;
                    Origin.Parent = Parent;
                }
                Origin.Source = Source;
                Origin.Span = Span;
                return Session.registerHirOrigin(Origin);
            };
        }
    } // namespace

    hir::HirOriginId TypeChecker::registerDeclOrigin(const SemDeclHeader& Header)
    {
        HirSourceOrigin Origin;
        Origin.Source = Header.Origin.Source;
        Origin.Span = Header.Origin.Span;
        Origin.KeywordOriginModule = Header.Origin.KeywordOriginModule;
        Origin.Hygiene = Header.Hygiene;
        for (const auto& Point : Header.Origin.ExpansionChain)
        {
            Origin.ExpansionKind = Point.Kind;
            Origin.OriginModule = Point.OriginModule;
            Origin.PrePruneTokenOrdinal = Point.PrePruneTokenOrdinal;
            Origin.OutputOrdinal = Point.OutputOrdinal;
            Origin.Parent = Session.registerHirOrigin(Origin);
        }
        Origin.ExpansionKind.reset();
        Origin.OutputOrdinal = 0;
        Origin.OriginModule = ModuleId{Header.Def.ModuleIndex};
        Origin.PrePruneTokenOrdinal = Header.Origin.KeywordTokenOrdinal;
        return Session.registerHirOrigin(Origin);
    }

    TypeChecker::TypeChecker(SemaSession& Session, TypeResolver& Types, LayoutCalculator& Layouts, FfiValidator& Ffi, AttributeResolver& AttrResolver)
        : Session(Session),
          Types(Types),
          Layouts(Layouts),
          AttrResolver(AttrResolver),
          NumEval(Session),
          Conv(Session),
          Overloads(Session, Ffi),
          Switches(Session)
    {
    }

    TypeChecker::ActiveFuncState TypeChecker::ActiveFuncState::beginFunction(hir::HirBuilder& Builder, const hir::HirFunctionHeader& Header)
    {
        const auto ParamCleanup = Builder.beginFunction(Header);
        return ActiveFuncState{.OwnerDef = Header.OwnerDef, .OwnerModule = ModuleId{Header.OwnerDef.ModuleIndex}, .Source = Header.Source, .ReturnType = Header.Signature.ReturnType, .IsComptimeOnly = Header.IsComptimeOnly, .CurrentCleanup = ParamCleanup, .Builder = &Builder};
    }

    bool TypeChecker::isLiteralBoolTrue(const frontend::ast::Expr* Expr) noexcept
    {
        while (Expr != nullptr && Expr->getKind() == frontend::ast::ExprKind::Paren)
        {
            Expr = frontend::ast::cast<frontend::ast::ParenExpr>(Expr)->Inner;
        }
        if (Expr != nullptr && Expr->getKind() == frontend::ast::ExprKind::BoolLiteral)
        {
            return frontend::ast::cast<frontend::ast::BoolLiteralExpr>(Expr)->Value;
        }
        return false;
    }

    const hir::HirFuncBody* TypeChecker::checkAndLowerFunctionBody(hir::DefId FuncDef, const hir::MonomorphKey* InstanceKey, core::SourceId TriggerSource, core::SourceRange TriggerSpan)
    {
        const BodyLookupKey LookupKey{FuncDef, InstanceKey, 0U, hir::SynthLifecycleTag::None};

        const SemDeclHeader* Header = Session.findLoadedDeclHeader(FuncDef);
        if (Header == nullptr || Header->AstDecl == nullptr || Header->AstDecl->getKind() != frontend::ast::DeclKind::Func)
        {
            return nullptr;
        }

        const auto* FnAst = frontend::ast::cast<frontend::ast::FuncDecl>(Header->AstDecl);
        if (FnAst->Body == nullptr)
        {
            return nullptr;
        }

        const QueryKey QKey = QueryKey::makeDecl(QueryKind::LowerFuncBody, FuncDef, InstanceKey);
        QueryGuard Guard(Session.queryEngine(), QKey, TriggerSource.valid() ? TriggerSource : Header->Origin.Source, TriggerSource.valid() ? TriggerSpan : Header->Origin.Span);
        if (Guard.enterResult() != QueryEnterResult::Entered)
        {
            return Guard.enterResult() == QueryEnterResult::CacheHitCompleted ? Session.findLoweredBody(LookupKey) : nullptr;
        }

        const SemFunctionDetail* Detail = Session.readFunctionSignature(FuncDef, Header->Origin.Source, Header->Origin.Span, InstanceKey);
        if (Detail == nullptr || !Detail->HasBody)
        {
            static_cast<void>(Guard.finish(QueryOutcome::PendingExpansion));
            return nullptr;
        }
        const std::uint64_t ErrorsBefore = Session.diagEmitter().hardErrorCount();

        LintSnapshotGuard LintGuard(Session.lintScopes(), Header->InheritedAllowLintMask);
        hir::HirBuilder Builder(Session.hirArena(), Session.typeTable(), originRegistrar(Session));

        const auto OriginId = registerDeclOrigin(*Header);

        const auto* Attrs = Types.readDeclarationAttributes(*Header);
        if (Attrs == nullptr && Header->requiresAttributeDecode())
        {
            return nullptr;
        }
        const hir::InlineHintKind InlineHint = Attrs != nullptr ? Attrs->InlineHint : hir::InlineHintKind::None;
        const bool IsCold = Attrs != nullptr && Attrs->IsCold;

        auto State = ActiveFuncState::beginFunction(Builder, hir::HirFunctionHeader{.OwnerDef = FuncDef, .InstanceKey = InstanceKey, .Signature = Detail->Signature.CanonicalSig, .IsComptimeOnly = Detail->IsComptimeOnly, .IsNoReturn = Detail->IsNoReturn, .InheritedAllowLintMask = Header->InheritedAllowLintMask, .Source = Header->Origin.Source, .Span = Header->Origin.Span, .Origin = OriginId, .WrapLayerDepth = Detail->WrapLayerDepth, .SynthTag = Detail->SynthTag, .InlineHint = InlineHint, .IsCold = IsCold});

        const hir::HirBlockStmt* RootBlock = nullptr;
        {
            const ScopedValue ActiveGuard(Active, &State);

            // Create function parameter scope and allocate LocalSlotKind::Param slots in declaration order.
            const ScopeId ParamScope = Session.nameResolver().createScope(Header->LexicalScope, State.OwnerModule, ScopeKind::FuncParams, FuncDef);
            for (const SemParamDetail& Param : Detail->Signature.Params)
            {
                const hir::SemType& ParamTypeInfo = Session.typeTable().get(Param.Type);
                const bool IsRef = ParamTypeInfo.Kind == hir::SemTypeKind::Reference;
                const hir::LocalSlotId Slot = Builder.allocateSlot(hir::HirSlotDesc{.Kind = hir::LocalSlotKind::Param, .Name = Param.IsAnonymous ? core::NAME_None : Param.Name, .Type = Param.Type, .Mutability = hir::Qualifier::Const, .BindingKind = IsRef ? hir::SlotBindingKind::Reference : hir::SlotBindingKind::Value, .Span = Param.Span});

                if (!Param.IsAnonymous && Param.Name != core::NAME_None)
                {
                    SemDeclHeader ParamHdr;
                    ParamHdr.OwnerDef = FuncDef;
                    ParamHdr.LexicalScope = ParamScope;
                    ParamHdr.Kind = SemDeclKind::Param;
                    ParamHdr.Name = Param.Name;
                    ParamHdr.Hygiene = Header->BodyHygiene;
                    ParamHdr.BodyHygiene = Header->BodyHygiene;
                    ParamHdr.Origin.Source = State.Source;
                    ParamHdr.Origin.Span = Param.Span;
                    const hir::DefId ParamDef = Session.allocateDefId(State.OwnerModule, std::move(ParamHdr));

                    SemVarDetail ParamVar;
                    ParamVar.Type = Param.Type;
                    ParamVar.IsMutable = false;
                    ParamVar.IsConst = true;
                    ParamVar.HasInitializer = true;
                    Session.storeVarDetail(ParamDef, std::move(ParamVar));

                    ScopeBindingEntry Entry;
                    Entry.Def = ParamDef;
                    Entry.Hygiene = Header->BodyHygiene;
                    Entry.IsValueBinding = true;
                    static_cast<void>(Session.nameResolver().declareSymbol(ParamScope, Param.Name, Entry, State.Source, Param.Span));
                    State.LocalSlotsByDef[ParamDef] = Slot;
                    if (!IsRef)
                    {
                        State.LocalBorrowOrigins.emplace(Slot, Param.Span);
                    }
                }
            }

            RootBlock = checkBlockStmt(FnAst->Body, ParamScope, State.CurrentCleanup, true);
        }

        // A missing statement changes the flow graph. Do not derive flow diagnostics from an incomplete body.
        if (State.StatementFailed || State.Unsupported)
        {
            static_cast<void>(Guard.finish(QueryOutcome::Failure));
            return nullptr;
        }
        hir::MutableHirFuncBody MutableBody = Builder.sealBeforeFlow(RootBlock);
        FlowAnalyzer Flow(Session);
        const bool FlowOk = Flow.analyzeFunction(MutableBody);
        const bool Succeeded = FlowOk && Session.diagEmitter().hardErrorCount() == ErrorsBefore;
        if (!Succeeded)
        {
            static_cast<void>(Guard.finish(QueryOutcome::Failure));
            return nullptr;
        }
        const hir::HirFuncBody* FinalBody = Builder.finalizeAfterFlow(std::move(MutableBody));
        Session.registerLoweredBody(LookupKey, FinalBody);
        return Guard.finish(QueryOutcome::Success) == QueryStatus::Completed ? FinalBody : nullptr;
    }

    bool TypeChecker::evalComptimeConstDecl(hir::DefId ConstDef)
    {
        const QueryKey QKey = QueryKey::makeDecl(QueryKind::ComptimeConstEval, ConstDef, nullptr);
        const SemDeclHeader* Header = Session.findLoadedDeclHeader(ConstDef);
        const SemVarDetail* Detail = Session.findVarDetail(ConstDef);
        if (Header == nullptr || Detail == nullptr || Detail->DefaultExprAst == nullptr)
        {
            return false;
        }
        QueryGuard Guard(Session.queryEngine(), QKey, Header->Origin.Source, Header->Origin.Span);
        if (Guard.enterResult() != QueryEnterResult::Entered)
        {
            return Guard.enterResult() == QueryEnterResult::CacheHitCompleted;
        }

        const LintSnapshotGuard LintGuard(Session.lintScopes(), Header->InheritedAllowLintMask);
        const std::optional<hir::TypeId> Expected = Detail->Type.valid() ? std::optional<hir::TypeId>(Detail->Type) : std::nullopt;
        const auto Val = evalConstantExpr(Detail->DefaultExprAst, Expected, Header->LexicalScope, Header->Origin.Source, true);
        if (!Val.has_value())
        {
            static_cast<void>(Guard.finish(QueryOutcome::Failure));
            return false;
        }

        Session.registerComptimeConstVal(ConstDef, nullptr, *Val);
        if (!Detail->Type.valid())
        {
            SemVarDetail Updated = *Detail;
            Updated.Type = Session.constValPool().get(*Val).Type;
            Session.storeVarDetail(ConstDef, std::move(Updated));
        }
        return Guard.finish(QueryOutcome::Success) == QueryStatus::Completed;
    }

    const SemVarDetail* TypeChecker::requireGlobalDeclType(hir::DefId Def, core::SourceId Source, core::SourceRange Span)
    {
        const auto* Detail = Session.findVarDetail(Def);
        if (Detail != nullptr && Detail->TypeSyntax != nullptr && !Detail->Type.valid())
        {
            // An explicit type may need rebuilding after subgraph invalidation.
            // The nested query records its own dependency on entry.
            return Types.resolveGlobalDeclType(Def) ? Session.findVarDetail(Def) : nullptr;
        }
        return Session.readGlobalDeclType(Def, Source, Span);
    }

    bool TypeChecker::checkGlobalVarInit(hir::DefId GlobalDef, hir::HirGlobalVar& OutGlobalVar, const hir::HirFuncBody*& OutDynamicInitBody)
    {
        OutGlobalVar = {};
        OutDynamicInitBody = nullptr;
        const SemDeclHeader* Header = Session.findLoadedDeclHeader(GlobalDef);
        if (Header == nullptr)
        {
            return false;
        }

        const auto Source = Header->Origin.Source;
        const auto Span = Header->Origin.Span;
        const QueryKey QKey = QueryKey::makeDecl(QueryKind::GlobalInitValue, GlobalDef, nullptr);
        QueryGuard Guard(Session.queryEngine(), QKey, Source, Span);
        const bool Cached = Guard.enterResult() == QueryEnterResult::CacheHitCompleted;
        if (!Cached && Guard.enterResult() != QueryEnterResult::Entered)
        {
            return false;
        }

        // On a cache hit, the caller already depends on the initializer. Only
        // the active producer should record the underlying declaration reads.
        const auto* Detail = Cached ? Session.findVarDetail(GlobalDef) : requireGlobalDeclType(GlobalDef, Source, Span);
        if (Detail == nullptr)
        {
            return false;
        }
        const auto* Attrs = Cached ? Session.findDecodedHeaderAttrs(GlobalDef) : Types.readDeclarationAttributes(*Header);
        if (Attrs == nullptr && Header->requiresAttributeDecode())
        {
            return false;
        }
        OutGlobalVar.GlobalDef = GlobalDef;
        OutGlobalVar.Type = Detail->Type;
        OutGlobalVar.IsConst = Detail->IsConst;
        OutGlobalVar.IsLinkImport = Attrs != nullptr && Attrs->IsLinkImport;
        OutGlobalVar.IsLinkExport = Attrs != nullptr && Attrs->IsLinkExport;
        OutGlobalVar.LinkAbi = Attrs != nullptr && Attrs->HasExplicitAbi ? Attrs->ExplicitAbi : hir::AbiKind::Ink;
        OutGlobalVar.ExplicitAlign = Attrs != nullptr ? Attrs->ExplicitAlign : 0U;
        if (OutGlobalVar.IsLinkImport)
        {
            OutGlobalVar.InitKind = hir::GlobalInitKind::ExternImport;
            return Cached || Guard.finish(QueryOutcome::Success) == QueryStatus::Completed;
        }
        if (Cached)
        {
            if (const auto Materialized = Session.findMaterializedGlobalInit(GlobalDef, nullptr))
            {
                OutGlobalVar.InitKind = hir::GlobalInitKind::StaticMaterialized;
                OutGlobalVar.MaterializedInit = *Materialized;
                return true;
            }
            if (const auto* DynBody = Session.findLoweredBody(BodyLookupKey{GlobalDef, nullptr, 0U, hir::SynthLifecycleTag::DynamicGlobalInit}))
            {
                OutGlobalVar.InitKind = hir::GlobalInitKind::DynamicRuntime;
                OutGlobalVar.DynamicInitBody = DynBody;
                OutDynamicInitBody = DynBody;
                return true;
            }
            return false;
        }

        if (Detail->DefaultExprAst == nullptr)
        {
            static_cast<void>(Guard.finish(QueryOutcome::Failure));
            return false;
        }

        const LintSnapshotGuard LintGuard(Session.lintScopes(), Header->InheritedAllowLintMask);
        // Check once. HirBuilder keeps its draft off-arena until freezeDraft(), so static constants leave no orphan HirFuncBody.
        const std::optional<hir::TypeId> Expected = Detail->Type.valid() ? std::optional<hir::TypeId>(Detail->Type) : std::nullopt;
        hir::HirBuilder Builder(Session.hirArena(), Session.typeTable(), originRegistrar(Session));
        hir::SemFuncSig InitSig;
        InitSig.ReturnType = Session.typeTable().builtinVoid();
        const auto OriginId = registerDeclOrigin(*Header);
        auto State = ActiveFuncState::beginFunction(Builder, hir::HirFunctionHeader{.OwnerDef = GlobalDef, .Signature = InitSig, .InheritedAllowLintMask = Header->InheritedAllowLintMask, .Source = Source, .Span = Span, .Origin = OriginId, .SynthTag = hir::SynthLifecycleTag::DynamicGlobalInit});

        const hir::HirBlockStmt* RootBlock = nullptr;
        {
            const ScopedValue ActiveGuard(Active, &State);

            CheckedExprResult InitRes = checkExpr(Detail->DefaultExprAst, Header->LexicalScope, Expected);
            InitRes = finalizeUntypedOrConvert(std::move(InitRes), Expected, Detail->DefaultExprAst->getSourceRange(), true);

            const bool Ok = !InitRes.isError() && InitRes.expression() != nullptr && InitRes.Type.valid();
            if (!Ok || State.Unsupported)
            {
                static_cast<void>(Guard.finish(QueryOutcome::Failure));
                return false;
            }
            if (!OutGlobalVar.Type.valid())
            {
                OutGlobalVar.Type = InitRes.Type;
                SemVarDetail Updated = *Detail;
                Updated.Type = InitRes.Type;
                Session.storeVarDetail(GlobalDef, std::move(Updated));
            }

            auto Constant = InitRes.ConstValue;
            if (InitRes.Trap && !requireConstant(InitRes, Detail->DefaultExprAst->getSourceRange(), "global initializer"))
            {
                static_cast<void>(Guard.finish(QueryOutcome::Failure));
                return false;
            }
            if (!Constant && InitRes.expression()->kind() == hir::HirExprKind::ConstVal)
            {
                Constant = hir::cast<hir::HirConstValExpr>(InitRes.expression())->Value;
            }
            if (Constant)
            {
                if (!Layouts.computeLayout(OutGlobalVar.Type, Header->Origin.Source, Header->Origin.Span))
                {
                    static_cast<void>(Guard.finish(QueryOutcome::Failure));
                    return false;
                }
                Builder.abandonDraft();
                const hir::ConstValId RuntimeVal = canonicalizeFloatForRuntime(Session, *Constant);
                OutGlobalVar.InitKind = hir::GlobalInitKind::StaticMaterialized;
                OutGlobalVar.MaterializedInit = RuntimeVal;
                Session.registerMaterializedGlobalInit(GlobalDef, nullptr, RuntimeVal);
                return Guard.finish(QueryOutcome::Success) == QueryStatus::Completed;
            }

            const hir::CleanupScopeId BodyScope = Builder.pushCleanupScope(State.CurrentCleanup);
            const hir::HirExpr* Target = Builder.buildGlobalRef(GlobalDef, nullptr, OutGlobalVar.Type, hir::PlaceCategory::MutablePlace, Header->Origin.Span);
            hir::AssignmentPlan Plan;
            Plan.Init = hir::AssignmentInitKind::Direct;
            const hir::HirStmt* Stmts[] = {Builder.buildAssign(hir::AssignmentMode::FirstOrRebuildInit, Target, InitRes.expression(), InitRes.Type, Plan, {}, Header->Origin.Span)};
            RootBlock = Builder.buildBlock(BodyScope, Stmts, Header->Origin.Span);
        }

        hir::MutableHirFuncBody MutableBody = Builder.sealBeforeFlow(RootBlock);
        FlowAnalyzer Flow(Session);
        if (!Flow.analyzeFunction(MutableBody) || !Layouts.computeLayout(OutGlobalVar.Type, Header->Origin.Source, Header->Origin.Span))
        {
            static_cast<void>(Guard.finish(QueryOutcome::Failure));
            return false;
        }
        OutDynamicInitBody = Builder.finalizeAfterFlow(std::move(MutableBody));
        OutGlobalVar.InitKind = hir::GlobalInitKind::DynamicRuntime;
        OutGlobalVar.DynamicInitBody = OutDynamicInitBody;
        Session.registerLoweredBody(BodyLookupKey{GlobalDef, nullptr, 0U, hir::SynthLifecycleTag::DynamicGlobalInit}, OutDynamicInitBody);
        return Guard.finish(QueryOutcome::Success) == QueryStatus::Completed;
    }

    std::optional<hir::ConstValId> TypeChecker::evalConstantExpr(const frontend::ast::Expr* Expr, std::optional<hir::TypeId> ExpectedType, ScopeId Scope, core::SourceId Source, bool EmitDiag, ConstantExprMode Mode)
    {
        if (Expr == nullptr)
        {
            return std::nullopt;
        }
        hir::HirArena ScratchArena;
        hir::HirBuilder ScratchBuilder(ScratchArena, Session.typeTable());
        const auto ScratchScope = ScratchBuilder.beginFunction(hir::HirFunctionHeader{.Signature = hir::SemFuncSig{.ReturnType = Session.typeTable().builtinVoid()}, .Source = Source, .Span = Expr->getSourceRange()});

        ActiveFuncState State{.OwnerModule = Session.nameResolver().scope(Scope).OwnerModule, .Source = Source, .IsComptimeOnly = true, .ConstantMode = Mode, .CurrentCleanup = ScratchScope, .Builder = &ScratchBuilder};
        if (Mode == ConstantExprMode::General && Active != nullptr)
        {
            State.ComptimeLocals = Active->ComptimeLocals;
        }

        const ScopedValue ActiveGuard(Active, &State);
        auto Res = checkExpr(Expr, Scope, ExpectedType);
        if (Mode == ConstantExprMode::AttributeArgument && ExpectedType && Res.Type != *ExpectedType && (!Res.isUntypedInt() || *ExpectedType == Session.typeTable().builtinString()))
        {
            return std::nullopt;
        }
        Res = finalizeUntypedOrConvert(std::move(Res), ExpectedType, Expr->getSourceRange(), EmitDiag);
        if (Res.isError())
        {
            return std::nullopt;
        }
        if (Res.ConstValue.has_value())
        {
            return *Res.ConstValue;
        }
        if (Res.expression() != nullptr && Res.expression()->kind() == hir::HirExprKind::ConstVal)
        {
            return hir::cast<hir::HirConstValExpr>(Res.expression())->Value;
        }
        if (EmitDiag && Mode == ConstantExprMode::General)
        {
            static_cast<void>(requireConstant(Res, Expr->getSourceRange(), "non-constant expression"));
        }
        return std::nullopt;
    }

    bool TypeChecker::requireConstant(const CheckedExprResult& Value, core::SourceRange Span, std::string_view Description)
    {
        if (Value.isError())
        {
            return false;
        }
        if (Value.ConstValue)
        {
            return true;
        }
        if (Value.Trap && Value.Trap->Kind == hir::HirTrapKind::DivideByZero)
        {
            Session.diagEmitter().reportError<core::DiagnosticKind::SemaComptimeIntDivByZero>(Active->Source, Value.Trap->Span);
        }
        else
        {
            Session.diagEmitter().reportError<core::DiagnosticKind::SemaComptimeForbiddenOperation>(Active->Source, Span, Description);
        }
        return false;
    }

    void TypeChecker::unsupportedSyntax(core::SourceRange Span, std::string_view Description)
    {
        Active->Unsupported = true;
        Session.diagEmitter().reportError<core::DiagnosticKind::SemaUnsupportedSyntax>(Active->Source, Span, Description);
    }
} // namespace ink::sema
