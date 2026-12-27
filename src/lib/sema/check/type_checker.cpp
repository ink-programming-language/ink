#include "ink/sema/check/type_checker.h"
#include "ink/sema/resolve/operator_protocol.h"

#include "ink/core/diagnostic/diagnostic.h"
#include "ink/core/name/name_pool.h"
#include "ink/core/numeric/integer_bits.h"
#include "ink/core/support/macro_utils.h"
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

#include <algorithm>
#include <array>
#include <cmath>
#include <deque>
#include <limits>
#include <string>
#include <utility>

namespace ink::sema
{
    hir::HirBuilder::OriginResolver TypeChecker::originRegistrar(SemaSession& Session)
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

    TypeChecker::ActiveFuncState TypeChecker::ActiveFuncState::beginFunction(hir::HirBuilder& Builder, const hir::HirFunctionHeader& Header, std::optional<hir::HirCoroutineInfo> Coroutine)
    {
        const auto ParamCleanup = Builder.beginFunction(Header, Coroutine);
        const auto ReturnType = Coroutine ? Coroutine->BodyResultType : Header.Signature.ReturnType;
        return ActiveFuncState{.OwnerDef = Header.OwnerDef, .OwnerModule = ModuleId{Header.OwnerDef.ModuleIndex}, .Source = Header.Source, .ReturnType = ReturnType, .Coroutine = Coroutine, .IsComptimeOnly = Header.IsComptimeOnly, .CurrentCleanup = ParamCleanup, .Builder = &Builder};
    }

    bool TypeChecker::isLiteralBoolTrue(const frontend::ast::Expr* Expr) noexcept
    {
        while (Expr != nullptr && Expr->getKind() == frontend::ast::ExprKind::Paren)
        {
            Expr = frontend::ast::cast<frontend::ast::ParenExpr>(Expr)->Inner;
        }
        INK_RETURN_IF(Expr != nullptr && Expr->getKind() == frontend::ast::ExprKind::BoolLiteral, frontend::ast::cast<frontend::ast::BoolLiteralExpr>(Expr)->Value);
        return false;
    }

    bool TypeChecker::verifyConstructorDelegation(std::span<const hir::DefId> Declarations)
    {
        return FlowAnalyzer(Session).verifyNoDelegationCycle(Declarations);
    }

    const hir::HirFuncBody* TypeChecker::checkAndLowerFunctionBody(hir::DefId FuncDef, const hir::MonomorphKey* InstanceKey, core::SourceId TriggerSource, core::SourceRange TriggerSpan)
    {
        const BodyLookupKey LookupKey{FuncDef, InstanceKey, 0U, hir::SynthLifecycleTag::None};

        const SemDeclHeader* Header = Session.findLoadedDeclHeader(FuncDef);
        INK_RETURN_IF(Header == nullptr || Header->AstDecl == nullptr || Header->AstDecl->getKind() != frontend::ast::DeclKind::Func, nullptr);

        const auto* FnAst = frontend::ast::cast<frontend::ast::FuncDecl>(Header->AstDecl);
        INK_RETURN_IF(FnAst->Body == nullptr, nullptr);

        const QueryKey QKey = QueryKey::makeBody(LookupKey);
        QueryGuard Guard(Session.queryEngine(), QKey, TriggerSource.valid() ? TriggerSource : Header->Origin.Source, TriggerSource.valid() ? TriggerSpan : Header->Origin.Span);
        INK_RETURN_IF(Guard.enterResult() != QueryEnterResult::Entered, Guard.enterResult() == QueryEnterResult::CacheHitCompleted ? Session.findLoweredBody(LookupKey) : nullptr);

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
        INK_RETURN_IF(Attrs == nullptr && Header->requiresAttributeDecode(), nullptr);
        const hir::InlineHintKind InlineHint = Attrs != nullptr ? Attrs->InlineHint : hir::InlineHintKind::None;
        const bool IsCold = Attrs != nullptr && Attrs->IsCold;

        const frontend::ast::CallExpr* Delegation = nullptr;
        const frontend::ast::SuperCallExpr* SuperCall = nullptr;
        if (Header->Kind == SemDeclKind::Constructor)
        {
            for (const auto* Statement : FnAst->Body->Statements)
            {
                if (const auto* Decl = frontend::ast::dynCast<frontend::ast::DeclStmt>(Statement))
                {
                    const auto* Var = frontend::ast::dynCast<frontend::ast::VarDecl>(Decl->Declaration);
                    if (!Var || Var->modifiers().IsComptime)
                    {
                        continue;
                    }
                }
                const auto* Expression = frontend::ast::dynCast<frontend::ast::ExprStmt>(Statement);
                if (const auto* Super = Expression ? frontend::ast::dynCast<frontend::ast::SuperCallExpr>(Expression->Expression) : nullptr)
                {
                    SuperCall = Super;
                    break;
                }
                const auto* Call = Expression ? frontend::ast::dynCast<frontend::ast::CallExpr>(Expression->Expression) : nullptr;
                const auto* Member = Call ? frontend::ast::dynCast<frontend::ast::MemberAccessExpr>(Call->Callee) : nullptr;
                if (Member && Member->Base->getKind() == frontend::ast::ExprKind::Self && Member->Member.isIdentifier() && Member->Member.identifier() == Header->Name)
                {
                    Delegation = Call;
                }
                break;
            }
        }
        std::optional<hir::HirCoroutineInfo> Coroutine;
        hir::ResolvedMethodRef HandleCtor;
        if (Header->IsAsync || Header->IsGenerator)
        {
            const auto& Table = Session.typeTable();
            const auto* Key = Table.get(Detail->Signature.CanonicalSig.ReturnType).InstanceKey;
            INK_CHECK(Key && Key->CanonicalArgs.size() == 1U && Key->CanonicalArgs.front().isType());
            const auto Item = Key->CanonicalArgs.front().typeArg();
            const auto Kind = Header->IsGenerator ? Header->IsAsync ? hir::CoroutineKind::AsyncGenerator : hir::CoroutineKind::Generator : hir::CoroutineKind::Async;
            const auto Entry = Header->IsGenerator ? Header->IsAsync ? WellKnownItemKind::AsyncGeneratorCtor : WellKnownItemKind::GeneratorCtor : WellKnownItemKind::TaskCtor;
            const auto Ctor = Session.wellKnownItems().tryGet(Entry);
            if (!Ctor)
            {
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaBootstrapItemMissing>(Header->Origin.Source, Header->Origin.Span, protocolName(ProtocolMethod::Construct), Header->IsGenerator ? "std.iter" : "std.task");
                return nullptr;
            }
            HandleCtor = {*Ctor, Key};
            INK_RETURN_IF(!ensureCoroutineConstructor(HandleCtor, Detail->Signature.CanonicalSig.ReturnType, *Header), nullptr);
            Coroutine = hir::HirCoroutineInfo{.Kind = Kind, .BodyResultType = Header->IsGenerator ? Table.builtinVoid() : Item, .ElementType = Header->IsGenerator ? Item : hir::TypeId{}};
        }
        auto State = ActiveFuncState::beginFunction(Builder, hir::HirFunctionHeader{.OwnerDef = FuncDef, .InstanceKey = InstanceKey, .Signature = Detail->Signature.CanonicalSig, .IsComptimeOnly = Detail->IsComptimeOnly, .IsNoReturn = Detail->IsNoReturn, .IsDelegatingConstructor = Delegation != nullptr, .InheritedAllowLintMask = Header->InheritedAllowLintMask, .Source = Header->Origin.Source, .Span = Header->Origin.Span, .Origin = OriginId, .WrapLayerDepth = Detail->WrapLayerDepth, .SynthTag = Detail->SynthTag, .InlineHint = InlineHint, .IsCold = IsCold}, Coroutine);
        if (Coroutine)
        {
            Builder.setHandleCtor(HandleCtor);
        }

        State.Delegation = Delegation;
        State.SuperCall = SuperCall;
        const hir::HirBlockStmt* RootBlock = nullptr;
        {
            const ScopedValue ActiveGuard(Active, &State);

            // Create function parameter scope and allocate LocalSlotKind::Param slots in declaration order.
            const ScopeId ParamScope = Session.nameResolver().createScope(Header->LexicalScope, State.OwnerModule, ScopeKind::FuncParams, FuncDef);
            if (FnAst->Receiver && Detail->Signature.HasReceiver)
            {
                State.ReceiverType = Detail->Signature.CanonicalSig.ReceiverType;
                const bool Owned = Detail->Signature.ReceiverIsByValue;
                State.ReceiverSlot = Builder.allocateSlot(hir::HirSlotDesc{.Kind = hir::LocalSlotKind::ReceiverSelf, .Name = core::NamePool::instance().intern("self"), .Type = State.ReceiverType, .Mutability = Owned ? hir::Qualifier::Mut : hir::Qualifier::Const, .BindingKind = Owned ? hir::SlotBindingKind::Value : hir::SlotBindingKind::Reference, .Span = FnAst->Receiver->Span, .DeclarationScope = State.CurrentCleanup});
                INK_RETURN_IF(!Layouts.computeLayout(State.ReceiverType, State.Source, FnAst->Receiver->Span), nullptr);
                if (Owned)
                {
                    State.LocalBorrowOrigins.emplace(State.ReceiverSlot, FnAst->Receiver->Span);
                    registerSlotDrop(State.ReceiverSlot, State.ReceiverType, State.CurrentCleanup, FnAst->Receiver->Span);
                }
            }
            for (const SemParamDetail& Param : Detail->Signature.Params)
            {
                const hir::SemType& ParamTypeInfo = Session.typeTable().get(Param.Type);
                const bool IsRef = ParamTypeInfo.Kind == hir::SemTypeKind::Reference;
                const hir::LocalSlotId Slot = Builder.allocateSlot(hir::HirSlotDesc{.Kind = hir::LocalSlotKind::Param, .Name = Param.IsAnonymous ? core::NAME_None : Param.Name, .Type = Param.Type, .Mutability = IsRef ? hir::Qualifier::Const : hir::Qualifier::Mut, .BindingKind = IsRef ? hir::SlotBindingKind::Reference : hir::SlotBindingKind::Value, .Span = Param.Span});

                if (!IsRef)
                {
                    registerSlotDrop(Slot, Param.Type, State.CurrentCleanup, Param.Span);
                }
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
                    ParamVar.Mutability = IsRef ? frontend::ast::MutabilityKind::Const : frontend::ast::MutabilityKind::Var;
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
            if (Header->Kind == SemDeclKind::Constructor && !Delegation && !State.StatementFailed)
            {
                const InstantiatedDeclKey Key{FuncDef, InstanceKey};
                QueryGuard Edge(Session.queryEngine(), QueryKey::makeDecl(QueryKind::CtorDelegationTarget, FuncDef, InstanceKey), Header->Origin.Source, Header->Origin.Span);
                if (Edge.enterResult() == QueryEnterResult::Entered)
                {
                    Session.storeCtorDelegationTarget(Key, std::nullopt);
                    State.StatementFailed |= Edge.finish(QueryOutcome::Success) != QueryStatus::Completed;
                }
            }
        }

        // A missing statement changes the flow graph. Do not derive flow diagnostics from an incomplete body.
        if (State.StatementFailed || State.Unsupported)
        {
            static_cast<void>(Guard.finish(QueryOutcome::Failure));
            return nullptr;
        }
        const auto Lookup = [this, Owner = State.OwnerModule](ProtocolOpKind Op, hir::TypeId Type, core::SourceId Site, core::SourceRange Range)
        {
            return queryProtocol(Op, Type, Owner, {}, Site, Range);
        };
        // A direct helper used by a destructor may be declared after its
        // caller. Re-enter only inactive body queries, never a recursive edge.
        const auto ReadBody = [this](hir::ResolvedMethodRef Method, core::SourceId Source, core::SourceRange Span) -> const hir::HirFuncBody*
        {
            const auto Key = QueryKey::makeBody({Method.MethodDef, Method.InstanceKey});
            INK_RETURN_IF(Session.queryEngine().isActiveOnStack(Key), nullptr);
            if (!Session.findLoweredBody(Key.Body) && !Method.InstanceKey)
            {
                checkAndLowerFunctionBody(Method.MethodDef, nullptr, Source, Span);
            }
            return Session.readFunctionBody(Method, Source, Span);
        };
        FlowAnalyzer Flow(Session, Lookup, ReadBody);
        if (Coroutine)
        {
            Flow.prepareCoroutine(Builder, *RootBlock);
        }
        hir::MutableHirFuncBody MutableBody = Builder.sealBeforeFlow(RootBlock);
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

    bool TypeChecker::evalComptimeConstDecl(hir::DefId ConstDef, core::SourceId TriggerSource, core::SourceRange TriggerSpan)
    {
        struct Frame
        {
                hir::DefId Def;
                QueryGuard Guard;
                std::optional<LintSnapshotGuard> Lint;
                hir::HirArena Arena;
                hir::HirBuilder Builder;
                ConstProgress Progress;
                ActiveFuncState State;
                const frontend::ast::Expr* Init = nullptr;
                ScopeId Scope;
                std::optional<hir::TypeId> Expected;

                Frame(TypeChecker& Checker, hir::DefId Def, core::SourceId Source, core::SourceRange Span)
                    : Def(Def),
                      Guard(Checker.Session.queryEngine(), QueryKey::makeDecl(QueryKind::ComptimeConstEval, Def), Source, Span),
                      Builder(Arena, Checker.Session.typeTable())
                {
                    auto& Session = Checker.Session;
                    INK_RETURN_IF(Guard.enterResult() != QueryEnterResult::Entered || Session.options().Cancel.isCancelled());
                    const auto* Header = Session.findLoadedDeclHeader(Def);
                    INK_RETURN_IF(!Header);
                    Lint.emplace(Session.lintScopes(), Header->InheritedAllowLintMask);
                    // Only the active producer records the type edge. Failure
                    // of an explicit annotation must never enable inference.
                    const auto* Detail = Checker.requireGlobalDeclType(Def, Header->Origin.Source, Header->Origin.Span);
                    INK_RETURN_IF(!Detail || !Detail->DefaultExprAst || (Detail->TypeSyntax && !Detail->Type.valid()));
                    Init = Detail->DefaultExprAst;
                    Scope = Header->LexicalScope;
                    if (Detail->TypeSyntax)
                    {
                        Expected = Detail->Type;
                    }
                    State = ActiveFuncState::beginFunction(Builder, hir::HirFunctionHeader{.OwnerDef = Def, .Signature = hir::SemFuncSig{.ReturnType = Session.typeTable().builtinVoid()}, .IsComptimeOnly = true, .Source = Header->Origin.Source, .Span = Init->getSourceRange()});
                    State.Progress = &Progress;
                }

                bool finish(SemaSession& Session, std::optional<hir::ConstValId> Value)
                {
                    INK_RETURN_IF(Guard.enterResult() != QueryEnterResult::Entered, Guard.enterResult() == QueryEnterResult::CacheHitCompleted);
                    if (!Value || Session.options().Cancel.isCancelled())
                    {
                        static_cast<void>(Guard.finish(QueryOutcome::Failure));
                        return false;
                    }
                    Session.registerComptimeConstVal(Def, nullptr, *Value);
                    if (!Expected)
                    {
                        SemVarDetail Updated = *Session.findVarDetail(Def);
                        Updated.Type = Session.constValPool().get(*Value).Type;
                        Session.storeVarDetail(Def, std::move(Updated));
                    }
                    return Guard.finish(QueryOutcome::Success) == QueryStatus::Completed;
                }
        };

        const auto* Root = Session.findLoadedDeclHeader(ConstDef);
        INK_RETURN_IF(!Root, false);
        // Deque growth preserves guard and builder addresses. Always pop in
        // query order, including cancellation and failed child lookups.
        std::deque<Frame> Stack;
        Stack.emplace_back(*this, ConstDef, TriggerSource.valid() ? TriggerSource : Root->Origin.Source, TriggerSource.valid() ? TriggerSpan : Root->Origin.Span);
        bool Succeeded = false;
        while (!Stack.empty())
        {
            Frame& Current = Stack.back();
            std::optional<hir::ConstValId> Result;
            if (Current.Init && !Session.options().Cancel.isCancelled())
            {
                const ScopedValue ActiveGuard(Active, &Current.State);
                Result = evaluateConstantValue(Current.Init, Current.Scope, Current.Expected, true);
                if (const auto* Read = Current.Progress.Waiting)
                {
                    Stack.emplace_back(*this, Current.Progress.Dependency, Current.Progress.Source, Read->getSourceRange());
                    continue;
                }
            }
            Succeeded = Current.finish(Session, Result);
            Stack.pop_back();
            if (!Stack.empty() && !Session.options().Cancel.isCancelled())
            {
                Frame& Parent = Stack.back();
                const ScopedValue ActiveGuard(Active, &Parent.State);
                const auto* Read = std::exchange(Parent.Progress.Waiting, nullptr);
                const auto Value = Succeeded ? Session.findComptimeConstVal(Parent.Progress.Dependency, nullptr) : std::nullopt;
                Parent.Progress.Completed.emplace(Read, Value ? buildConstantRvalue(*Value, Read->getSourceRange()) : CheckedExprResult::error(Session.typeTable().builtinError()));
            }
        }
        return Succeeded;
    }

    const SemVarDetail* TypeChecker::requireGlobalDeclType(hir::DefId Def, core::SourceId Source, core::SourceRange Span)
    {
        const auto* Detail = Session.findVarDetail(Def);
        // An explicit type may need rebuilding after subgraph invalidation.
        // The nested query records its own dependency on entry.
        INK_RETURN_IF(Detail != nullptr && Detail->TypeSyntax != nullptr && !Detail->Type.valid(), Types.resolveGlobalDeclType(Def) ? Session.findVarDetail(Def) : nullptr);
        return Session.readGlobalDeclType(Def, Source, Span);
    }

    bool TypeChecker::isNonNullMutablePointer(hir::ConstValId Value) const
    {
        const auto& Constant = Session.constValPool().get(Value);
        INK_RETURN_IF(Constant.Kind == ComptimeValueKind::NullPtr, false);
        const auto& Type = Session.typeTable().get(Constant.Type);
        return Type.Kind == hir::SemTypeKind::Pointer && !Type.IsConstQual;
    }

    std::optional<hir::ConstValId> TypeChecker::evalConstantExpr(const frontend::ast::Expr* Expr, std::optional<hir::TypeId> ExpectedType, ScopeId Scope, core::SourceId Source, bool EmitDiag, ConstantExprMode Mode, bool* Overflow)
    {
        INK_RETURN_IF(Expr == nullptr, std::nullopt);
        hir::HirArena ScratchArena;
        hir::HirBuilder ScratchBuilder(ScratchArena, Session.typeTable());
        const auto ScratchScope = ScratchBuilder.beginFunction(hir::HirFunctionHeader{.Signature = hir::SemFuncSig{.ReturnType = Session.typeTable().builtinVoid()}, .Source = Source, .Span = Expr->getSourceRange()});

        ActiveFuncState State{.OwnerModule = Session.nameResolver().scope(Scope).OwnerModule, .Source = Source, .IsComptimeOnly = true, .ConstantMode = Mode, .CurrentCleanup = ScratchScope, .Builder = &ScratchBuilder};
        if (Mode == ConstantExprMode::General && Active != nullptr)
        {
            State.ComptimeLocals = Active->ComptimeLocals;
            if (ExpectedType == Session.typeTable().builtinMetaType())
            {
                // A parenthesized type expression can ask for a local's
                // static type, without reading that local at compile time.
                State.LocalSlotsByDef = Active->LocalSlotsByDef;
                State.ReceiverSlot = Active->ReceiverSlot;
                State.ReceiverType = Active->ReceiverType;
            }
        }

        const ScopedValue ActiveGuard(Active, &State);
        return evaluateConstantValue(Expr, Scope, ExpectedType, EmitDiag, Overflow);
    }

    std::optional<hir::ConstValId> TypeChecker::evaluateConstantValue(const frontend::ast::Expr* Expr, ScopeId Scope, std::optional<hir::TypeId> ExpectedType, bool EmitDiag, bool* Overflow)
    {
        const auto Mode = Active->ConstantMode;
        auto Res = checkExpr(Expr, Scope, ExpectedType);
        INK_RETURN_IF(Active->Progress && Active->Progress->Waiting, std::nullopt);
        INK_RETURN_IF(Mode == ConstantExprMode::AttributeArgument && ExpectedType && Res.Type != *ExpectedType && (!Res.isUntypedInt() || *ExpectedType == Session.typeTable().builtinString()), std::nullopt);
        if (Overflow && Res.isUntypedInt() && ExpectedType && hir::isIntegerType(Session.typeTable().get(*ExpectedType)))
        {
            // Enum tag overflow is diagnosed by the declaration query, which
            // knows whether the target is an implicit C int or an explicit tag.
            const auto Value = NumEval.narrowUntypedToConcrete(*Res.untyped(), ExpectedType, Active->Source, Expr->getSourceRange(), false);
            *Overflow = !Value;
            return Value;
        }
        Res = finalizeUntypedOrConvert(std::move(Res), ExpectedType, Expr->getSourceRange(), EmitDiag);
        INK_RETURN_IF(Res.isError(), std::nullopt);
        INK_RETURN_IF(Res.ConstValue.has_value(), *Res.ConstValue);
        INK_RETURN_IF(Res.expression() != nullptr && Res.expression()->kind() == hir::HirExprKind::ConstVal, hir::cast<hir::HirConstValExpr>(Res.expression())->Value);
        if (EmitDiag && Mode == ConstantExprMode::General)
        {
            static_cast<void>(requireConstant(Res, Expr->getSourceRange(), "non-constant expression"));
        }
        return std::nullopt;
    }

    bool TypeChecker::requireConstant(const CheckedExprResult& Value, core::SourceRange Span, std::string_view Description)
    {
        INK_RETURN_IF(Value.isError(), false);
        INK_RETURN_IF(Value.ConstValue, true);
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
