#include "ink/sema/check/type_checker.h"
#include <unordered_set>
#include "ink/sema/resolve/operator_protocol.h"

#include "ink/core/diagnostic/diagnostic.h"
#include "ink/core/name/module_names.h"
#include "ink/core/name/name_pool.h"
#include "ink/core/numeric/integer_bits.h"
#include "ink/core/support/macro_utils.h"
#include "ink/hir/hir_builder.h"
#include "ink/sema/check/conversion_checker.h"
#include "ink/sema/comptime/comptime_evaluator.h"
#include "ink/sema/comptime/comptime_value.h"
#include "ink/sema/diagnostics/lint_registry.h"
#include "ink/sema/diagnostics/sema_diag_emitter.h"
#include "ink/sema/expand/attribute_resolver.h"
#include "ink/sema/flow/flow_analyzer.h"
#include "ink/sema/generics/template_instantiator.h"
#include "ink/sema/query/query_engine.h"
#include "ink/sema/resolve/hygiene_table.h"
#include "ink/sema/resolve/name_resolver.h"
#include "ink/sema/session/module_interface.h"
#include "ink/sema/session/sem_decl.h"
#include "ink/sema/session/sema_session.h"
#include "ink/sema/session/type_display.h"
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

    TypeChecker::TypeChecker(SemaSession& Session, TypeResolver& Types, LayoutCalculator& Layouts, FfiValidator& Ffi, AttributeResolver& AttrResolver, ComptimeEvaluator* Evaluator)
        : Session(Session),
          Types(Types),
          Layouts(Layouts),
          AttrResolver(AttrResolver),
          Evaluator(Evaluator),
          NumEval(Session),
          Conv(Session),
          Overloads(Session, Ffi),
          Switches(Session)
    {
        Overloads.setTypeResolver(&Types);
    }

    void TypeChecker::ensureConcreteFuncSignature(hir::DefId Def)
    {
        INK_RETURN_IF(!Def.valid() || Session.findFunctionDetail(Def) != nullptr);
        const SemDeclHeader* Header = Session.findLoadedDeclHeader(Def);
        INK_RETURN_IF(Header == nullptr || Header->IsTemplate || Header->AstDecl == nullptr || Header->AstDecl->getKind() != frontend::ast::DeclKind::Func);
        for (hir::DefId Cur = Header->OwnerDef; Cur.valid();)
        {
            const SemDeclHeader* Owner = Session.findLoadedDeclHeader(Cur);
            if (Owner == nullptr)
            {
                break;
            }
            INK_RETURN_IF(Owner->IsTemplate);
            Cur = Owner->OwnerDef != Cur ? Owner->OwnerDef : hir::DefId{};
        }
        static_cast<void>(Types.resolveFuncSignature(Def));
    }

    bool TypeChecker::isStaticGlobalSource(hir::DefId Def, const hir::MonomorphKey* Instance, core::SourceRange Span)
    {
        INK_RETURN_IF(Session.findMaterializedGlobalInit(Def, Instance).has_value(), true);
        if (Active != nullptr && Active->RequiredSources && !Instance)
        {
            Active->RequiredSources->push_back({Def, Active->Source, Span});
            return true;
        }
        hir::HirGlobalVar Global;
        const hir::HirFuncBody* Dynamic = nullptr;
        return !Instance && checkGlobalVarInit(Def, Global, Dynamic) && Global.InitKind == hir::GlobalInitKind::StaticMaterialized;
    }

    TypeChecker::ActiveFuncState TypeChecker::ActiveFuncState::beginFunction(hir::HirBuilder& Builder, const hir::HirFunctionHeader& Header, std::optional<hir::HirCoroutineInfo> Coroutine)
    {
        const auto ParamCleanup = Builder.beginFunction(Header, Coroutine);
        const auto ReturnType = Coroutine ? Coroutine->BodyResultType : Header.Signature.ReturnType;
        return ActiveFuncState{.OwnerDef = Header.OwnerDef, .InstanceKey = Header.InstanceKey, .OwnerModule = ModuleId{Header.OwnerDef.ModuleIndex}, .Source = Header.Source, .ReturnType = ReturnType, .Coroutine = Coroutine, .IsComptimeOnly = Header.IsComptimeOnly, .CurrentCleanup = ParamCleanup, .Builder = &Builder};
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

    void TypeChecker::enqueueIfInstantiated(hir::DefId FuncDef, const hir::MonomorphKey* InstanceKey, core::SourceRange Span)
    {
        if (InstanceKey != nullptr && EnqueueInstantiation && Active != nullptr && !Active->IsSpeculative && !(Active->Progress && Active->Progress->TypeOnly) && !Session.diagEmitter().inSfinaeTrap())
        {
            EnqueueInstantiation(FuncDef, InstanceKey, Active->Source, Span);
        }
    }

    const hir::HirFuncBody* TypeChecker::checkAndLowerFunctionBody(hir::DefId FuncDef, const hir::MonomorphKey* InstanceKey, core::SourceId TriggerSource, core::SourceRange TriggerSpan)
    {
        const BodyLookupKey LookupKey = Session.functionBodyKey(FuncDef, InstanceKey);

        const SemDeclHeader* Header = Session.findLoadedDeclHeader(FuncDef);
        if (Header != nullptr && Header->AstDecl == nullptr && InstanceKey != nullptr)
        {
            if (Header->IsTemplate)
            {
                static_cast<void>(Session.unwrapModuleLoad(Session.getTemplateSkeleton(FuncDef)));
            }
            for (hir::DefId CurOwner = Header->OwnerDef; Header->AstDecl == nullptr && CurOwner.valid();)
            {
                const SemDeclHeader* OwnerHdr = Session.findLoadedDeclHeader(CurOwner);
                if (OwnerHdr == nullptr)
                {
                    break;
                }
                if (OwnerHdr->IsTemplate)
                {
                    static_cast<void>(Session.unwrapModuleLoad(Session.getTemplateSkeleton(CurOwner)));
                    static_cast<void>(Session.unwrapModuleLoad(Session.getExpandedContainer(CurOwner, nullptr)));
                }
                if (OwnerHdr->OwnerDef == CurOwner)
                {
                    break;
                }
                CurOwner = OwnerHdr->OwnerDef;
            }
            Header = Session.findLoadedDeclHeader(FuncDef);
        }
        const bool IsFuncDecl = Header != nullptr && Header->AstDecl != nullptr && Header->AstDecl->getKind() == frontend::ast::DeclKind::Func;
        const bool IsDecoratorDecl = Header != nullptr && Header->AstDecl != nullptr && Header->AstDecl->getKind() == frontend::ast::DeclKind::Decorator;
        if (!IsFuncDecl && !IsDecoratorDecl)
        {
            if (const auto Loaded = Session.unwrapModuleLoad(Session.getLoweredBody(LookupKey)); Loaded && *Loaded != nullptr)
            {
                return *Loaded;
            }
            return nullptr;
        }

        const auto* FnAst = IsFuncDecl ? frontend::ast::cast<frontend::ast::FuncDecl>(Header->AstDecl) : nullptr;
        const auto* DecoAst = IsDecoratorDecl ? frontend::ast::cast<frontend::ast::DecoratorDecl>(Header->AstDecl) : nullptr;
        const SemaSession::InstanceWrapState* InstWrap = InstanceKey != nullptr ? Session.findInstanceWrapState(FuncDef, InstanceKey) : nullptr;
        const frontend::ast::BlockStmt* WrapBody = InstWrap != nullptr ? InstWrap->ReplacedWrapBody : Header->ReplacedWrapBody;
        const bool EffectiveIsAsync = (InstWrap != nullptr && InstWrap->ClearedGenerator) ? false : Header->IsAsync;
        const bool EffectiveIsGenerator = (InstWrap != nullptr && InstWrap->ClearedGenerator) ? false : Header->IsGenerator;
        const HygieneId EffectiveBodyHygiene = (InstWrap != nullptr && InstWrap->BodyHygiene.valid()) ? InstWrap->BodyHygiene : Header->BodyHygiene;
        const frontend::ast::BlockStmt* EffectiveBody = WrapBody != nullptr ? WrapBody : (FnAst != nullptr ? FnAst->Body : DecoAst->Body);
        INK_RETURN_IF(EffectiveBody == nullptr, nullptr);

        const QueryKey QKey = QueryKey::makeBody(LookupKey);
        QueryGuard Guard(Session.queryEngine(), QKey, TriggerSource.valid() ? TriggerSource : Header->Origin.Source, TriggerSource.valid() ? TriggerSpan : Header->Origin.Span);
        INK_RETURN_IF(Guard.enterResult() != QueryEnterResult::Entered, Guard.enterResult() == QueryEnterResult::CacheHitCompleted ? Session.findLoweredBody(LookupKey) : nullptr);

        if (InstanceKey == nullptr)
        {
            ensureConcreteFuncSignature(FuncDef);
        }
        else if (Session.findFunctionDetail(FuncDef, InstanceKey) == nullptr)
        {
            static_cast<void>(Types.resolveFuncSignature(FuncDef, InstanceKey));
        }
        const SemFunctionDetail* Detail = Session.readFunctionSignature(FuncDef, Header->Origin.Source, Header->Origin.Span, InstanceKey);
        if (Detail == nullptr || !Detail->HasBody)
        {
            static_cast<void>(Guard.finish(QueryOutcome::PendingExpansion));
            return nullptr;
        }
        const std::uint64_t ErrorsBefore = Session.diagEmitter().hardErrorCount();

        LintSnapshotGuard LintGuard(Session.lintScopes(), Header->InheritedAllowLintMask, Session.findExtensionLintScope(InstantiatedDeclKey{FuncDef, InstanceKey}));
        hir::HirBuilder Builder(Session.hirArena(), Session.typeTable(), originRegistrar(Session));

        const auto OriginId = registerDeclOrigin(*Header);

        const auto* Attrs = Types.readDeclarationAttributes(*Header);
        INK_RETURN_IF(Attrs == nullptr && Header->requiresAttributeDecode(), nullptr);
        const hir::InlineHintKind InlineHint = Attrs != nullptr ? Attrs->InlineHint : hir::InlineHintKind::None;
        const bool IsCold = Attrs != nullptr && Attrs->IsCold;

        const frontend::ast::CallExpr* Delegation = nullptr;
        const frontend::ast::SuperCallExpr* SuperCall = nullptr;
        if (Header->Kind == SemDeclKind::Constructor && FnAst != nullptr)
        {
            ScopeId ProbeScope = Header->LexicalScope;
            if (InstanceKey != nullptr)
            {
                if (const auto* OwnerCont = Header->OwnerDef.valid() ? Session.findExpandedContainer(Header->OwnerDef, InstanceKey) : nullptr)
                {
                    ProbeScope = OwnerCont->ContainerScope;
                }
                else if (const auto* Skel = Session.findTemplateSkeleton(FuncDef); Skel != nullptr && Instantiator != nullptr)
                {
                    ProbeScope = Instantiator->createSubstitutionScope(*Skel, *InstanceKey);
                }
            }
            auto& Checker = *this;
            const auto EvalBool = [&Checker, ProbeScope, Source = Header->Origin.Source](const frontend::ast::Expr* Cond) -> std::optional<bool>
            {
                const auto CondVal = Checker.evalConstantExpr(Cond, Checker.Session.typeTable().builtinBool(), ProbeScope, Source, false);
                INK_RETURN_IF(!CondVal.has_value(), std::nullopt);
                return Checker.Session.constValPool().get(*CondVal).boolValue();
            };
            const auto TryBranch = [&EvalBool](auto&& Scan, const frontend::ast::Expr* Cond, const frontend::ast::ComptimeStmtBranch& Branch) -> std::optional<bool>
            {
                const auto CondBool = EvalBool(Cond);
                INK_RETURN_IF(!CondBool.has_value(), std::nullopt);
                if (!*CondBool)
                {
                    return false;
                }
                if (const auto* Blk = Branch.block())
                {
                    return Scan(Blk->Statements);
                }
                if (const auto* SBlk = Branch.spliceBlock())
                {
                    return Scan(SBlk->Statements);
                }
                return true;
            };
            const auto ScanLeading = [&EvalBool, &TryBranch, Header, &SuperCall, &Delegation](this auto&& Self, std::span<const frontend::ast::Stmt* const> Stmts) -> bool
            {
                for (const auto* Statement : Stmts)
                {
                    if (Statement == nullptr)
                    {
                        continue;
                    }
                    if (const auto* Decl = frontend::ast::dynCast<frontend::ast::DeclStmt>(Statement))
                    {
                        const auto* Var = frontend::ast::dynCast<frontend::ast::VarDecl>(Decl->Declaration);
                        if (!Var || Var->modifiers().IsComptime)
                        {
                            continue;
                        }
                    }
                    if (const auto* CIf = frontend::ast::dynCast<frontend::ast::ComptimeIfStmt>(Statement))
                    {
                        bool Matched = false;
                        if (const auto Taken = TryBranch(Self, CIf->Condition, CIf->ThenBranch); Taken.has_value())
                        {
                            if (*Taken)
                            {
                                return true;
                            }
                            if (const auto Val = EvalBool(CIf->Condition); Val.has_value() && *Val)
                            {
                                Matched = true;
                            }
                        }
                        for (const auto& Elif : CIf->ElifBranches)
                        {
                            if (Matched)
                            {
                                break;
                            }
                            if (const auto Taken = TryBranch(Self, Elif.Condition, Elif.Branch); Taken.has_value())
                            {
                                if (*Taken)
                                {
                                    return true;
                                }
                                if (const auto Val = EvalBool(Elif.Condition); Val.has_value() && *Val)
                                {
                                    Matched = true;
                                }
                            }
                        }
                        if (!Matched && CIf->ElseBranch.has_value())
                        {
                            if (const auto* Blk = CIf->ElseBranch->block())
                            {
                                if (Self(Blk->Statements))
                                {
                                    return true;
                                }
                            }
                            else if (const auto* SBlk = CIf->ElseBranch->spliceBlock())
                            {
                                if (Self(SBlk->Statements))
                                {
                                    return true;
                                }
                            }
                        }
                        continue;
                    }
                    const auto* Expression = frontend::ast::dynCast<frontend::ast::ExprStmt>(Statement);
                    if (const auto* Super = Expression ? frontend::ast::dynCast<frontend::ast::SuperCallExpr>(Expression->Expression) : nullptr)
                    {
                        SuperCall = Super;
                        return true;
                    }
                    const auto* Call = Expression ? frontend::ast::dynCast<frontend::ast::CallExpr>(Expression->Expression) : nullptr;
                    const auto* Member = Call ? frontend::ast::dynCast<frontend::ast::MemberAccessExpr>(Call->Callee) : nullptr;
                    if (Member && Member->Base->getKind() == frontend::ast::ExprKind::Self && Member->Member.isIdentifier() && Member->Member.identifier() == Header->Name)
                    {
                        Delegation = Call;
                    }
                    return true;
                }
                return false;
            };
            static_cast<void>(ScanLeading(EffectiveBody->Statements));
        }
        std::optional<hir::HirCoroutineInfo> Coroutine;
        hir::ResolvedMethodRef HandleCtor;
        if (EffectiveIsAsync || EffectiveIsGenerator)
        {
            const auto& Table = Session.typeTable();
            const auto* Key = Table.get(Detail->Signature.CanonicalSig.ReturnType).InstanceKey;
            INK_CHECK(Key && Key->CanonicalArgs.size() == 1U && Key->CanonicalArgs.front().isType());
            const auto Item = Key->CanonicalArgs.front().typeArg();
            const auto Kind = EffectiveIsGenerator ? EffectiveIsAsync ? hir::CoroutineKind::AsyncGenerator : hir::CoroutineKind::Generator : hir::CoroutineKind::Async;
            const auto Entry = EffectiveIsGenerator ? EffectiveIsAsync ? WellKnownItemKind::AsyncGeneratorCtor : WellKnownItemKind::GeneratorCtor : WellKnownItemKind::TaskCtor;
            const auto Ctor = Session.wellKnownItems().tryGet(Entry);
            if (!Ctor)
            {
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaBootstrapItemMissing>(Header->Origin.Source, Header->Origin.Span, protocolName(ProtocolMethod::Construct), EffectiveIsGenerator ? core::IterModulePath : core::TaskModulePath);
                return nullptr;
            }
            HandleCtor = {*Ctor, Key};
            INK_RETURN_IF(!ensureCoroutineConstructor(HandleCtor, Detail->Signature.CanonicalSig.ReturnType, *Header), nullptr);
            Coroutine = hir::HirCoroutineInfo{.Kind = Kind, .BodyResultType = EffectiveIsGenerator ? Table.builtinVoid() : Item, .ElementType = EffectiveIsGenerator ? Item : hir::TypeId{}};
        }
        auto State = ActiveFuncState::beginFunction(Builder, hir::HirFunctionHeader{.OwnerDef = FuncDef, .InstanceKey = InstanceKey, .Signature = Detail->Signature.CanonicalSig, .IsComptimeOnly = Detail->IsComptimeOnly, .IsNoReturn = Detail->IsNoReturn, .IsDelegatingConstructor = Delegation != nullptr, .InheritedAllowLintMask = Header->InheritedAllowLintMask, .Source = Header->Origin.Source, .Span = Header->Origin.Span, .Origin = OriginId, .WrapLayerDepth = Detail->WrapLayerDepth, .SynthTag = Detail->SynthTag, .InlineHint = InlineHint, .IsCold = IsCold}, Coroutine);
        if (Coroutine)
        {
            Builder.setHandleCtor(HandleCtor);
        }

        State.Delegation = Delegation;
        State.SuperCall = SuperCall;
        const ModuleId OwnerMod{FuncDef.ModuleIndex};
        State.CurrentHygiene = EffectiveBodyHygiene.valid() ? EffectiveBodyHygiene : Session.hygieneTable().rootHygieneForModule(OwnerMod);
        State.IsMoveAssignWrapper = WrapBody != nullptr && Header->Name != core::NAME_None && core::NamePool::instance().text(Header->Name) == protocolName(ProtocolMethod::MoveAssign);
        const hir::HirBlockStmt* RootBlock = nullptr;
        {
            const ScopedValue ActiveGuard(Active, &State);

            // Create function parameter scope (parented at template substitution scope when instantiated!)
            ScopeId ParamParentScope = Header->LexicalScope;
            if (InstanceKey != nullptr)
            {
                if (Header->IsTemplate && Instantiator != nullptr)
                {
                    if (const auto SkelRes = Session.unwrapModuleLoad(Session.getTemplateSkeleton(FuncDef)); SkelRes && *SkelRes != nullptr)
                    {
                        ParamParentScope = Instantiator->createSubstitutionScope(**SkelRes, *InstanceKey);
                    }
                }
                else if (Header->OwnerDef.valid() && Session.nameResolver().scope(Header->LexicalScope).Kind != ScopeKind::InstanceAuxiliary)
                {
                    if (const auto* OwnerCont = Session.findExpandedContainer(Header->OwnerDef, InstanceKey))
                    {
                        ParamParentScope = OwnerCont->ContainerScope;
                    }
                    else if (Instantiator != nullptr)
                    {
                        if (const auto OwnerSkelRes = Session.unwrapModuleLoad(Session.getTemplateSkeleton(Header->OwnerDef)); OwnerSkelRes && *OwnerSkelRes != nullptr)
                        {
                            ParamParentScope = Instantiator->createSubstitutionScope(**OwnerSkelRes, *InstanceKey);
                        }
                    }
                }
            }
            const ScopeId ParamScope = Session.nameResolver().createScope(ParamParentScope, State.OwnerModule, ScopeKind::FuncParams, FuncDef);
            if (FnAst != nullptr && FnAst->Receiver && Detail->Signature.HasReceiver)
            {
                State.ReceiverType = Detail->Signature.CanonicalSig.ReceiverType;
                const bool Owned = Detail->Signature.ReceiverIsByValue;
                State.ReceiverSlot = Builder.allocateSlot(hir::HirSlotDesc{.Kind = hir::LocalSlotKind::ReceiverSelf, .Name = core::NamePool::instance().intern("self"), .Type = State.ReceiverType, .Mutability = Owned ? hir::Qualifier::Mut : hir::Qualifier::Const, .BindingKind = Owned ? hir::SlotBindingKind::Value : hir::SlotBindingKind::Reference, .Span = FnAst->Receiver->Span, .DeclarationScope = State.CurrentCleanup});
                INK_RETURN_IF(Session.typeTable().requiresTargetLayout(State.ReceiverType) && !Layouts.computeLayout(State.ReceiverType, State.Source, FnAst->Receiver->Span), nullptr);
                if (Owned)
                {
                    State.LocalBorrowOrigins.emplace(State.ReceiverSlot, FnAst->Receiver->Span);
                    registerSlotDrop(State.ReceiverSlot, State.ReceiverType, State.CurrentCleanup, FnAst->Receiver->Span);
                }
            }
            std::size_t NextForwardIdx = 0U;
            const auto ForwardModes = InstanceKey != nullptr ? InstanceKey->ForwardModes : std::span<const hir::ForwardMode>{};
            std::uint32_t PackOrdinal = 0U;
            std::vector<hir::LocalSlotId> AllocatedParamSlots;
            AllocatedParamSlots.reserve(Detail->Signature.Params.size());
            State.AllocatedParamSlots.reserve(Detail->Signature.Params.size());
            State.AllocatedParamTypes.reserve(Detail->Signature.Params.size());
            State.AllocatedParamForwardModes.reserve(Detail->Signature.Params.size());
            for (const SemParamDetail& Param : Detail->Signature.Params)
            {
                const hir::SemType& ParamTypeInfo = Session.typeTable().get(Param.Type);
                const bool IsRef = ParamTypeInfo.Kind == hir::SemTypeKind::Reference;
                std::optional<hir::ForwardMode> FwdMode;
                if (Param.IsForward && NextForwardIdx < ForwardModes.size())
                {
                    FwdMode = ForwardModes[NextForwardIdx++];
                }
                const hir::LocalSlotId Slot = Builder.allocateSlot(hir::HirSlotDesc{.Kind = hir::LocalSlotKind::Param, .Name = (Param.IsAnonymous || Param.IsPack) ? core::NAME_None : Param.Name, .Type = Param.Type, .Mutability = IsRef ? hir::Qualifier::Const : hir::Qualifier::Mut, .BindingKind = IsRef ? hir::SlotBindingKind::Reference : hir::SlotBindingKind::Value, .Span = Param.Span});
                AllocatedParamSlots.push_back(Slot);
                State.AllocatedParamSlots.push_back(Slot);
                State.AllocatedParamTypes.push_back(Param.Type);
                State.AllocatedParamForwardModes.push_back(FwdMode);

                if (!IsRef)
                {
                    registerSlotDrop(Slot, Param.Type, State.CurrentCleanup, Param.Span);
                }
                if (Param.IsPack && Param.Name != core::NAME_None)
                {
                    auto& PackBind = State.ValuePacks[Param.Name];
                    if (PackBind.PackName == core::NAME_None)
                    {
                        PackBind.DeclaringScope = ParamScope;
                        PackBind.BindingOrdinal = PackOrdinal++;
                        PackBind.PackName = Param.Name;
                    }
                    PackBind.Elements.push_back(ValuePackElement{Slot, Param.Type, std::nullopt, FwdMode});
                    if (!IsRef)
                    {
                        State.LocalBorrowOrigins.emplace(Slot, Param.Span);
                    }
                    continue;
                }
                if (!Param.IsAnonymous && Param.Name != core::NAME_None)
                {
                    SemDeclHeader ParamHdr;
                    ParamHdr.OwnerDef = FuncDef;
                    ParamHdr.LexicalScope = ParamScope;
                    ParamHdr.Kind = SemDeclKind::Param;
                    ParamHdr.Name = Param.Name;
                    const HygieneId ParamHyg = Header->ReplacedWrapBody != nullptr ? Header->Hygiene : Header->BodyHygiene;
                    ParamHdr.Hygiene = ParamHyg;
                    ParamHdr.BodyHygiene = ParamHyg;
                    ParamHdr.Origin.Source = State.Source;
                    ParamHdr.Origin.Span = Param.Span;
                    const hir::DefId ParamDef = Session.allocateDefId(State.OwnerModule, std::move(ParamHdr));

                    SemVarDetail ParamVar;
                    ParamVar.Type = Param.Type;
                    // Per call-param-forward: bare access to an OwnedRvalue forward param is ConstPlace!
                    const bool BareConst = IsRef || (FwdMode.has_value() && *FwdMode == hir::ForwardMode::OwnedRvalue);
                    ParamVar.Mutability = BareConst ? frontend::ast::MutabilityKind::Const : frontend::ast::MutabilityKind::Var;
                    ParamVar.HasInitializer = true;
                    Session.storeVarDetail(ParamDef, std::move(ParamVar));

                    ScopeBindingEntry Entry;
                    Entry.Def = ParamDef;
                    Entry.Hygiene = ParamHyg;
                    Entry.IsValueBinding = true;
                    static_cast<void>(Session.nameResolver().declareSymbol(ParamScope, Param.Name, Entry, State.Source, Param.Span));
                    State.LocalSlotsByDef[ParamDef] = Slot;
                    if (FwdMode.has_value())
                    {
                        State.ForwardParamModes[ParamDef] = *FwdMode;
                    }
                    if (!IsRef)
                    {
                        State.LocalBorrowOrigins.emplace(Slot, Param.Span);
                    }
                }
            }
            // Ensure even a 0-length value parameter pack is registered in State.ValuePacks so packLen(args) works!
            const auto RawParamsSpan = FnAst != nullptr ? FnAst->Params.Params : DecoAst->Params.Params;
            for (const auto& RawP : RawParamsSpan)
            {
                if (const auto* Normal = RawP.normal(); Normal != nullptr && Normal->IsPack && Normal->Name.isIdentifier())
                {
                    auto& PackBind = State.ValuePacks[Normal->Name.identifier()];
                    if (PackBind.PackName == core::NAME_None)
                    {
                        PackBind.DeclaringScope = ParamScope;
                        PackBind.BindingOrdinal = PackOrdinal++;
                        PackBind.PackName = Normal->Name.identifier();
                    }
                }
            }

            if (FnAst != nullptr && Header->ReplacedWrapBody == nullptr && EffectiveBody->Statements.empty() && WellKnownItems::isBuiltinEmptyBodyIntrinsic(Session, FuncDef))
            {
                // Synthesize intrinsic-forwarding HIR body for verified std.builtin reflection methods (arch-sema-builtin-methods).
                std::vector<const hir::HirExpr*> IntrArgs;
                std::vector<std::uint32_t> ParamMap;
                if (State.ReceiverSlot.valid())
                {
                    IntrArgs.push_back(Builder.buildSlotRef(State.ReceiverSlot, State.ReceiverType, hir::PlaceCategory::ConstPlace, Header->Origin.Span));
                    ParamMap.push_back(0U);
                }
                for (std::size_t PIdx = 0U; PIdx < Detail->Signature.Params.size() && PIdx < AllocatedParamSlots.size(); ++PIdx)
                {
                    const hir::LocalSlotId PSlot = AllocatedParamSlots[PIdx];
                    IntrArgs.push_back(Builder.buildSlotRef(PSlot, Detail->Signature.Params[PIdx].Type, hir::PlaceCategory::ConstPlace, Detail->Signature.Params[PIdx].Span));
                    ParamMap.push_back(static_cast<std::uint32_t>(IntrArgs.size() - 1U));
                }
                hir::HirIntrinsicCallTarget Target;
                if (Session.wellKnownItems().identify(FuncDef) == WellKnownItemKind::AttrInfoAsRecordIntrinsic)
                {
                    Target.Kind = hir::HirIntrinsicKind::AttrInfoAsRecord;
                    if (InstanceKey != nullptr && !InstanceKey->CanonicalArgs.empty() && InstanceKey->CanonicalArgs[0].isType())
                    {
                        Target.TargetType = InstanceKey->CanonicalArgs[0].typeArg();
                    }
                }
                else if (const auto CoreOp = WellKnownItems::identifyCoreEmptyBodyIntrinsic(Session, FuncDef))
                {
                    Target.Kind = *CoreOp;
                    Target.DirectCallee = FuncDef;
                    Target.CalleeInstance = InstanceKey;
                    if (InstanceKey != nullptr && !InstanceKey->CanonicalArgs.empty() && InstanceKey->CanonicalArgs[0].isType())
                    {
                        Target.TargetType = InstanceKey->CanonicalArgs[0].typeArg();
                    }
                    if (*CoreOp == hir::HirIntrinsicKind::AtomicOp)
                    {
                        const auto WK = Session.wellKnownItems().identify(FuncDef);
                        std::optional<hir::HirAtomicOpKind> SubOp;
                        std::size_t ExpectedArgs = 0U;
                        bool NeedsTypeArg = true;
                        if (WK == WellKnownItemKind::AtomicLoadIntrinsic)
                        {
                            SubOp = hir::HirAtomicOpKind::Load;
                            ExpectedArgs = 2U;
                        }
                        else if (WK == WellKnownItemKind::AtomicStoreIntrinsic)
                        {
                            SubOp = hir::HirAtomicOpKind::Store;
                            ExpectedArgs = 3U;
                        }
                        else if (WK == WellKnownItemKind::AtomicExchangeIntrinsic)
                        {
                            SubOp = hir::HirAtomicOpKind::Swap;
                            ExpectedArgs = 3U;
                        }
                        else if (WK == WellKnownItemKind::AtomicCompareExchangeIntrinsic)
                        {
                            SubOp = hir::HirAtomicOpKind::CompareExchange;
                            ExpectedArgs = 5U;
                        }
                        else if (WK == WellKnownItemKind::AtomicCompareExchangeWeakIntrinsic)
                        {
                            SubOp = hir::HirAtomicOpKind::CompareExchangeWeak;
                            ExpectedArgs = 5U;
                        }
                        else if (WK == WellKnownItemKind::AtomicFetchAddIntrinsic)
                        {
                            SubOp = hir::HirAtomicOpKind::FetchAdd;
                            ExpectedArgs = 3U;
                        }
                        else if (WK == WellKnownItemKind::AtomicFetchSubIntrinsic)
                        {
                            SubOp = hir::HirAtomicOpKind::FetchSub;
                            ExpectedArgs = 3U;
                        }
                        else if (WK == WellKnownItemKind::AtomicFetchAndIntrinsic)
                        {
                            SubOp = hir::HirAtomicOpKind::FetchAnd;
                            ExpectedArgs = 3U;
                        }
                        else if (WK == WellKnownItemKind::AtomicFetchOrIntrinsic)
                        {
                            SubOp = hir::HirAtomicOpKind::FetchOr;
                            ExpectedArgs = 3U;
                        }
                        else if (WK == WellKnownItemKind::AtomicFetchXorIntrinsic)
                        {
                            SubOp = hir::HirAtomicOpKind::FetchXor;
                            ExpectedArgs = 3U;
                        }
                        else if (WK == WellKnownItemKind::AtomicFetchMaxIntrinsic)
                        {
                            SubOp = hir::HirAtomicOpKind::FetchMax;
                            ExpectedArgs = 3U;
                        }
                        else if (WK == WellKnownItemKind::AtomicFetchMinIntrinsic)
                        {
                            SubOp = hir::HirAtomicOpKind::FetchMin;
                            ExpectedArgs = 3U;
                        }
                        else if (WK == WellKnownItemKind::AtomicFenceIntrinsic)
                        {
                            SubOp = hir::HirAtomicOpKind::Fence;
                            ExpectedArgs = 1U;
                            NeedsTypeArg = false;
                        }
                        const std::size_t ExpectedTypeArgs = NeedsTypeArg ? 1U : 0U;
                        const std::size_t ActualTypeArgs = InstanceKey ? InstanceKey->CanonicalArgs.size() : 0U;
                        if (!SubOp || ActualTypeArgs != ExpectedTypeArgs || (NeedsTypeArg && !Target.TargetType.valid()) || IntrArgs.size() != ExpectedArgs)
                        {
                            Session.diagEmitter().reportError<core::DiagnosticKind::SemaBootstrapMethodSignatureMismatch>(State.Source, Header->Origin.Span, hir::intrinsicKindName(*CoreOp), core::AtomicModulePath, "atomic intrinsic signature mismatch");
                            return nullptr;
                        }
                        Target.SubOp = *SubOp;
                    }
                    if (*CoreOp == hir::HirIntrinsicKind::Swap && Target.TargetType.valid())
                    {
                        const auto& SwapTy = Session.typeTable().get(Target.TargetType);
                        const bool ForbiddenSwap = hir::hasTypeFlag(SwapTy.Flags, hir::TypeFlags::IsNonMovable | hir::TypeFlags::IsInterface | hir::TypeFlags::IsOpaqueFfi);
                        const auto* SwapAttrs = SwapTy.NominalDef.valid() ? Session.effectiveDecodedAttrs(SwapTy.NominalDef, SwapTy.InstanceKey) : nullptr;
                        const bool NonFinalClass = hir::hasTypeFlag(SwapTy.Flags, hir::TypeFlags::IsClass) && !(SwapAttrs && SwapAttrs->IsFinal);
                        std::unordered_set<std::uint32_t> Visited;
                        const auto ContainsRestrictedField = [&, &Session = Session](this auto&& Self, hir::TypeId Type) -> bool
                        {
                            INK_RETURN_IF(!Visited.insert(Type.Index).second, false);
                            const auto& Info = Session.typeTable().get(Type);
                            switch (Info.Kind)
                            {
                            case hir::SemTypeKind::Reference:
                                return true;
                            case hir::SemTypeKind::Array:
                                return Self(Info.ElementType);
                            case hir::SemTypeKind::Tuple:
                                return std::ranges::any_of(Info.TupleElements, Self);
                            case hir::SemTypeKind::Nominal:
                            case hir::SemTypeKind::NominalInstance:
                                if (const auto* Nominal = Session.layoutTable().findNominalInfo(Type))
                                {
                                    INK_RETURN_IF(Nominal->DirectBaseType.valid() && Self(Nominal->DirectBaseType), true);
                                    for (const auto& Field : Nominal->Fields)
                                    {
                                        INK_RETURN_IF(Field.IsRef || Field.IsConst || Self(Field.FieldType), true);
                                    }
                                }
                                return false;
                            default:
                                return false;
                            }
                        };
                        if (ForbiddenSwap || NonFinalClass || ContainsRestrictedField(Target.TargetType))
                        {
                            Session.diagEmitter().reportError<core::DiagnosticKind::SemaInvalidPlaceWriteOrMutBorrow>(State.Source, Header->Origin.Span, "type does not satisfy swap preconditions");
                            return nullptr;
                        }
                    }
                    if (*CoreOp == hir::HirIntrinsicKind::DefaultInitElement && Target.TargetType.valid())
                    {
                        auto BuildDefaultInit = [&](auto& Self, hir::TypeId ElemTy) -> const hir::HirExpr*
                        {
                            const auto& TInfo = Session.typeTable().get(ElemTy);
                            switch (TInfo.Kind)
                            {
                            case hir::SemTypeKind::Int:
                            case hir::SemTypeKind::ISize:
                                return Builder.buildConstVal(Session.constValPool().intern(ComptimeValue::makeSignedInt(ElemTy, *core::IntegerBits::fromSigned(hir::integerBitWidth(TInfo, Session.target()), 0))), ElemTy, hir::PlaceCategory::Rvalue, Header->Origin.Span);
                            case hir::SemTypeKind::UInt:
                            case hir::SemTypeKind::USize:
                                return Builder.buildConstVal(Session.constValPool().intern(ComptimeValue::makeUnsignedInt(ElemTy, *core::IntegerBits::fromUnsigned(hir::integerBitWidth(TInfo, Session.target()), 0U))), ElemTy, hir::PlaceCategory::Rvalue, Header->Origin.Span);
                            case hir::SemTypeKind::Float32:
                                return Builder.buildConstVal(Session.constValPool().intern(ComptimeValue::makeFloat32(ElemTy, 0.0f)), ElemTy, hir::PlaceCategory::Rvalue, Header->Origin.Span);
                            case hir::SemTypeKind::Float64:
                                return Builder.buildConstVal(Session.constValPool().intern(ComptimeValue::makeFloat64(ElemTy, 0.0)), ElemTy, hir::PlaceCategory::Rvalue, Header->Origin.Span);
                            case hir::SemTypeKind::Bool:
                                return Builder.buildConstVal(Session.constValPool().intern(ComptimeValue::makeBool(ElemTy, false)), ElemTy, hir::PlaceCategory::Rvalue, Header->Origin.Span);
                            case hir::SemTypeKind::Char:
                                return Builder.buildConstVal(Session.constValPool().intern(ComptimeValue::makeChar(ElemTy, 0U)), ElemTy, hir::PlaceCategory::Rvalue, Header->Origin.Span);
                            case hir::SemTypeKind::Pointer:
                                return Builder.buildConstVal(Session.constValPool().intern(ComptimeValue::makeNullPtr(ElemTy)), ElemTy, hir::PlaceCategory::Rvalue, Header->Origin.Span);
                            case hir::SemTypeKind::String:
                                return Builder.buildConstVal(Session.constValPool().intern(ComptimeValue::makeString(ElemTy, "")), ElemTy, hir::PlaceCategory::Rvalue, Header->Origin.Span);
                            case hir::SemTypeKind::Slice:
                                return Builder.buildConstVal(Session.constValPool().intern(ComptimeValue::makeSliceView(ElemTy, ConstPtrVal{}, 0U)), ElemTy, hir::PlaceCategory::Rvalue, Header->Origin.Span);
                            case hir::SemTypeKind::Function:
                                if (TInfo.FuncSig != nullptr && hir::isSingleSlotFunction(*TInfo.FuncSig))
                                {
                                    return Builder.buildConstVal(Session.constValPool().intern(ComptimeValue::makeNullPtr(ElemTy)), ElemTy, hir::PlaceCategory::Rvalue, Header->Origin.Span);
                                }
                                Session.diagEmitter().reportError<core::DiagnosticKind::SemaTypeMismatch>(State.Source, Header->Origin.Span, "default-constructible type", formatTypeName(Session, ElemTy));
                                return nullptr;
                            case hir::SemTypeKind::Nominal:
                            case hir::SemTypeKind::NominalInstance:
                                {
                                    const auto* NomHdr = TInfo.NominalDef.valid() ? Session.findLoadedDeclHeader(TInfo.NominalDef) : nullptr;
                                    const bool IsEnum = NomHdr != nullptr && NomHdr->Kind == SemDeclKind::Enum;
                                    if (IsEnum || hir::hasTypeFlag(TInfo.Flags, hir::TypeFlags::IsInterface | hir::TypeFlags::IsOpaqueFfi))
                                    {
                                        Session.diagEmitter().reportError<core::DiagnosticKind::SemaTypeMismatch>(State.Source, Header->Origin.Span, "default-constructible type", formatTypeName(Session, ElemTy));
                                        return nullptr;
                                    }
                                    const auto Built = checkAggregateConstruction(ElemTy, {}, ParamScope, Header->Origin.Span);
                                    return Built.isError() ? nullptr : Built.expression();
                                }
                            case hir::SemTypeKind::Array:
                                {
                                    const hir::HirExpr* Element = Self(Self, TInfo.ElementType);
                                    INK_RETURN_IF(Element == nullptr, nullptr);
                                    hir::ConstructPlan Plan;
                                    Plan.InitKind = hir::ConstructInitKind::ArrayElementsOrRepeat;
                                    Plan.ConstructedType = ElemTy;
                                    return Builder.buildConstruct(Plan, hir::HirDestination::none(), {&Element, 1U}, {}, Header->Origin.Span, hir::ConstructArrayMode::ElementDefault);
                                }
                            case hir::SemTypeKind::Tuple:
                                {
                                    std::vector<const hir::HirExpr*> Elems;
                                    Elems.reserve(TInfo.TupleElements.size());
                                    for (const hir::TypeId Sub : TInfo.TupleElements)
                                    {
                                        const hir::HirExpr* E = Self(Self, Sub);
                                        INK_RETURN_IF(E == nullptr, nullptr);
                                        Elems.push_back(E);
                                    }
                                    hir::ConstructPlan Plan;
                                    Plan.ConstructedType = ElemTy;
                                    return Builder.buildConstruct(Plan, hir::HirDestination::none(), Elems, {}, Header->Origin.Span);
                                }
                            default:
                                Session.diagEmitter().reportError<core::DiagnosticKind::SemaTypeMismatch>(State.Source, Header->Origin.Span, "default-constructible type", formatTypeName(Session, ElemTy));
                                return nullptr;
                            }
                        };
                        const hir::HirExpr* DefInit = BuildDefaultInit(BuildDefaultInit, Target.TargetType);
                        if (DefInit == nullptr)
                        {
                            return nullptr;
                        }
                        Target.ElementInit = DefInit;
                    }
                    if (*CoreOp == hir::HirIntrinsicKind::CopyInitElement && Target.TargetType.valid())
                    {
                        if (!isCopyConstructible(Target.TargetType, Header->Origin.Span))
                        {
                            Session.diagEmitter().reportError<core::DiagnosticKind::SemaNotCopyConstructible>(State.Source, Header->Origin.Span, formatTypeName(Session, Target.TargetType));
                            return nullptr;
                        }
                    }
                }
                else if (const auto Op = WellKnownItems::identifyRuntimeReflectMethod(Session, FuncDef))
                {
                    Target.Kind = hir::HirIntrinsicKind::RuntimeReflectOp;
                    Target.SubOp = *Op;
                    if (InstanceKey != nullptr && !InstanceKey->CanonicalArgs.empty() && InstanceKey->CanonicalArgs[0].isType())
                    {
                        Target.TargetType = InstanceKey->CanonicalArgs[0].typeArg();
                    }
                }
                hir::HirCallDesc CallDesc;
                CallDesc.Target = Target;
                CallDesc.ResultType = Detail->Signature.CanonicalSig.ReturnType;
                CallDesc.OrderedEvalArgs = IntrArgs;
                CallDesc.ParamToEvalOrderMap = ParamMap;
                CallDesc.Span = Header->Origin.Span;
                const hir::HirExpr* CallExpr = Builder.buildCall(CallDesc);
                const hir::HirStmt* RetStmt = Detail->Signature.CanonicalSig.ReturnType == Session.typeTable().builtinVoid() ? static_cast<const hir::HirStmt*>(Builder.buildExprStmt(CallExpr, {}, Header->Origin.Span)) : Builder.buildReturn(State.CurrentCleanup, CallExpr, {}, Header->Origin.Span);
                const hir::CleanupScopeId BodyCleanup = Builder.pushCleanupScope(State.CurrentCleanup);
                RootBlock = Builder.buildBlock(BodyCleanup, std::span(&RetStmt, 1U), EffectiveBody->getSourceRange());
            }
            else
            {
                RootBlock = checkBlockStmt(EffectiveBody, ParamScope, State.CurrentCleanup, true);
            }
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
            const auto* MethodHdr = Session.findLoadedDeclHeader(Method.MethodDef);
            INK_RETURN_IF(MethodHdr == nullptr || MethodHdr->Kind == SemDeclKind::BuiltinIntrinsic, nullptr);
            const auto Key = QueryKey::makeBody({Method.MethodDef, Method.InstanceKey});
            INK_RETURN_IF(Session.queryEngine().isActiveOnStack(Key), nullptr);
            if (!Session.findLoweredBody(Key.Body))
            {
                checkAndLowerFunctionBody(Method.MethodDef, Method.InstanceKey, Source, Span);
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
        AttrResolver.recordAllowScopes(FinalBody, {});
        Session.registerLoweredBody(LookupKey, FinalBody);
        return Guard.finish(QueryOutcome::Success) == QueryStatus::Completed ? FinalBody : nullptr;
    }

    bool TypeChecker::evalComptimeConstDecl(hir::DefId ConstDef, core::SourceId TriggerSource, core::SourceRange TriggerSpan, const hir::MonomorphKey* InstanceKey)
    {
        struct Frame
        {
                hir::DefId Def;
                const hir::MonomorphKey* Instance = nullptr;
                QueryGuard Guard;
                std::optional<LintSnapshotGuard> Lint;
                hir::HirArena Arena;
                hir::HirBuilder Builder;
                ConstProgress Progress;
                ActiveFuncState State;
                const frontend::ast::Expr* Init = nullptr;
                ScopeId Scope;
                std::optional<hir::TypeId> Expected;

                Frame(TypeChecker& Checker, hir::DefId Def, const hir::MonomorphKey* Instance, core::SourceId Source, core::SourceRange Span)
                    : Def(Def),
                      Instance(Instance),
                      Guard(Checker.Session.queryEngine(), QueryKey::makeDecl(QueryKind::ComptimeConstEval, Def, Instance), Source, Span),
                      Builder(Arena, Checker.Session.typeTable())
                {
                    auto& Session = Checker.Session;
                    INK_RETURN_IF(Guard.enterResult() != QueryEnterResult::Entered || Session.options().Cancel.isCancelled());
                    const auto* Header = Session.findLoadedDeclHeader(Def);
                    INK_RETURN_IF(!Header);
                    Lint.emplace(Session.lintScopes(), Header->InheritedAllowLintMask);
                    const auto* Detail = Checker.requireGlobalDeclType(Def, Header->Origin.Source, Header->Origin.Span, Instance);
                    if (!Detail && Instance != nullptr)
                    {
                        Detail = Session.findVarDetail(Def, nullptr);
                    }
                    INK_RETURN_IF(!Detail || !Detail->DefaultExprAst || (Detail->TypeSyntax && !Detail->Type.valid()));
                    Init = Detail->DefaultExprAst;
                    Scope = Detail->DefinitionScope.valid() ? Detail->DefinitionScope : Header->LexicalScope;
                    if (Instance != nullptr && Header->OwnerDef.valid())
                    {
                        if (const auto* OwnerCont = Session.findExpandedContainer(Header->OwnerDef, Instance))
                        {
                            Scope = OwnerCont->ContainerScope;
                        }
                    }
                    if (Detail->TypeSyntax)
                    {
                        Expected = Detail->Type;
                    }
                    State = ActiveFuncState::beginFunction(Builder, hir::HirFunctionHeader{.OwnerDef = Def, .InstanceKey = Instance, .Signature = hir::SemFuncSig{.ReturnType = Session.typeTable().builtinVoid()}, .IsComptimeOnly = true, .Source = Header->Origin.Source, .Span = Init->getSourceRange()});
                    State.CurrentCleanup = Builder.pushCleanupScope(State.CurrentCleanup);
                    State.IsScratchComptimeBuilder = true;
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
                    Session.registerComptimeConstVal(Def, Instance, *Value);
                    if (!Expected)
                    {
                        const auto* BaseDetail = Session.findVarDetail(Def, Instance);
                        if (!BaseDetail && Instance != nullptr)
                        {
                            BaseDetail = Session.findVarDetail(Def, nullptr);
                        }
                        if (BaseDetail != nullptr)
                        {
                            SemVarDetail Updated = *BaseDetail;
                            Updated.Type = Session.constValPool().get(*Value).Type;
                            Session.storeVarDetail(Def, std::move(Updated), Instance);
                        }
                    }
                    return Guard.finish(QueryOutcome::SuccessShareable) == QueryStatus::Completed;
                }
        };

        const auto* Root = Session.findLoadedDeclHeader(ConstDef);
        INK_RETURN_IF(!Root, false);
        std::deque<Frame> Stack;
        Stack.emplace_back(*this, ConstDef, InstanceKey, TriggerSource.valid() ? TriggerSource : Root->Origin.Source, TriggerSource.valid() ? TriggerSpan : Root->Origin.Span);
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
                    Stack.emplace_back(*this, Current.Progress.Dependency, nullptr, Current.Progress.Source, Read->getSourceRange());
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

    const SemVarDetail* TypeChecker::requireGlobalDeclType(hir::DefId Def, core::SourceId Source, core::SourceRange Span, const hir::MonomorphKey* InstanceKey)
    {
        const auto* Detail = Session.findVarDetail(Def, InstanceKey);
        if (Detail == nullptr && InstanceKey != nullptr)
        {
            const auto* Hdr = Session.findLoadedDeclHeader(Def);
            ScopeId OverrideScope;
            if (Hdr != nullptr && Hdr->OwnerDef.valid())
            {
                if (const auto* Cont = Session.findExpandedContainer(Hdr->OwnerDef, InstanceKey))
                {
                    OverrideScope = Cont->ContainerScope;
                }
            }
            if (Types.resolveGlobalDeclType(Def, InstanceKey, OverrideScope))
            {
                return Session.findVarDetail(Def, InstanceKey);
            }
            return Session.findVarDetail(Def, nullptr);
        }
        INK_RETURN_IF(Detail != nullptr && Detail->TypeSyntax != nullptr && !Detail->Type.valid(), Types.resolveGlobalDeclType(Def, InstanceKey) ? Session.findVarDetail(Def, InstanceKey) : nullptr);
        return Session.readGlobalDeclType(Def, Source, Span, InstanceKey);
    }

    bool TypeChecker::isNonNullMutablePointer(hir::ConstValId Value) const
    {
        const auto& Constant = Session.constValPool().get(Value);
        INK_RETURN_IF(Constant.Kind == ComptimeValueKind::NullPtr, false);
        const auto& Type = Session.typeTable().get(Constant.Type);
        return Type.Kind == hir::SemTypeKind::Pointer && !Type.IsConstQual;
    }

    hir::TypeId TypeChecker::checkDefinitionExpression(const frontend::ast::Expr* Expr, ScopeId Scope, core::SourceId Source, hir::TypeId Expected)
    {
        hir::HirArena Arena;
        hir::HirBuilder Builder(Arena, Session.typeTable(), originRegistrar(Session));
        auto State = ActiveFuncState::beginFunction(Builder, {.Signature = {.ReturnType = Session.typeTable().builtinVoid()}, .IsComptimeOnly = true, .Source = Source, .Span = Expr->getSourceRange()});
        State.OwnerModule = Session.nameResolver().scope(Scope).OwnerModule;
        State.IsComptimeOnly = true;
        State.IsSpeculative = true;
        ConstProgress Progress;
        Progress.TypeOnly = true;
        State.Progress = &Progress;
        const ScopedValue Guard(Active, &State);
        const auto Context = Expected.valid() ? std::optional{Expected} : std::nullopt;
        auto Result = checkExpr(Expr, Scope, Context);
        if (!Result.isError() && (Context || Result.untyped()))
        {
            Result = finalizeUntypedOrConvert(std::move(Result), Context, Expr->getSourceRange());
        }
        return Result.isError() ? Session.typeTable().builtinError() : Result.Type;
    }

    std::optional<hir::ConstValId> TypeChecker::evalConstantExpr(const frontend::ast::Expr* Expr, std::optional<hir::TypeId> ExpectedType, ScopeId Scope, core::SourceId Source, bool EmitDiag, ConstantExprMode Mode, bool* Overflow)
    {
        INK_RETURN_IF(Expr == nullptr, std::nullopt);
        hir::HirArena ScratchArena;
        // A template default may be checked in a scratch frame with no callee
        // body. Preserve both the defining scope and the consuming body.
        const auto& Lexical = Session.nameResolver().scope(Scope);
        const auto Owner = Active && Active->OwnerDef.valid() ? Active->OwnerDef : Lexical.OwnerDecl;
        hir::HirBuilder ScratchBuilder(ScratchArena, Session.typeTable(), originRegistrar(Session));
        const auto Origin = Session.registerHirOrigin(HirSourceOrigin{.Source = Source, .Span = Expr->getSourceRange(), .OriginModule = Lexical.OwnerModule});
        const auto ParamScope = ScratchBuilder.beginFunction(hir::HirFunctionHeader{.OwnerDef = Owner, .Signature = hir::SemFuncSig{.ReturnType = Session.typeTable().builtinVoid()}, .Source = Source, .Span = Expr->getSourceRange(), .Origin = Origin});
        const auto ScratchScope = ScratchBuilder.pushCleanupScope(ParamScope);

        ActiveFuncState State{.OwnerModule = Session.nameResolver().scope(Scope).OwnerModule, .Source = Source, .CurrentHygiene = Active != nullptr ? Active->CurrentHygiene : HygieneId{}, .CurrentCallSiteHygiene = Active != nullptr ? Active->CurrentCallSiteHygiene : HygieneId{}, .IsComptimeOnly = true, .IsScratchComptimeBuilder = true, .ConstantMode = Mode, .CurrentCleanup = ScratchScope, .Builder = &ScratchBuilder};
        if (Mode == ConstantExprMode::General && Active != nullptr)
        {
            State.ComptimeLocals = Active->ComptimeLocals;
            State.ControlDepth = Active->ControlDepth;
            if (ExpectedType == Session.typeTable().builtinMetaType())
            {
                // A parenthesized type expression can ask for a local's
                // static type, without reading that local at compile time.
                State.LocalSlotsByDef = Active->LocalSlotsByDef;
                State.ForwardParamModes = Active->ForwardParamModes;
                State.ValuePacks = Active->ValuePacks;
                State.ReceiverSlot = Active->ReceiverSlot;
                State.ReceiverType = Active->ReceiverType;
            }
        }

        const ScopedValue ActiveGuard(Active, &State);
        return evaluateConstantValue(Expr, Scope, ExpectedType, EmitDiag, Overflow);
    }

    std::optional<hir::ConstValId> TypeChecker::evaluateHirWithComptime(const CheckedExprResult& Checked, core::SourceRange Span, bool EmitDiag, bool MaterializeForRuntime, MaterializeTargetKind TargetKind)
    {
        INK_RETURN_IF(Evaluator == nullptr || Checked.expression() == nullptr || !Active->IsScratchComptimeBuilder || Active->Unsupported, std::nullopt);
        if (Active->Progress && Active->Progress->TypeOnly)
        {
            return std::nullopt;
        }
        const auto Temps = statementTemporaries(Checked.expression());
        const hir::HirStmt* RootStmt = Active->Builder->buildExprStmt(Checked.expression(), Temps, Span);
        const hir::HirStmt* RootStmts[] = {RootStmt};
        const auto* RootBlock = Active->Builder->buildBlock(Active->CurrentCleanup, RootStmts, Span);
        auto MutableBody = Active->Builder->sealBeforeFlow(RootBlock);
        const auto Lookup = [this, Owner = Active->OwnerModule](ProtocolOpKind Op, hir::TypeId Type, core::SourceId Site, core::SourceRange Range)
        {
            return queryProtocol(Op, Type, Owner, {}, Site, Range);
        };
        FlowAnalyzer Flow(Session, Lookup);
        INK_RETURN_IF(!Flow.analyzeFunction(MutableBody), std::nullopt);
        const hir::HirFuncBody* Body = Active->Builder->finalizeAfterFlow(std::move(MutableBody));
        bool AlreadyDiagnosed = false;
        const auto PreviousBoundary = Evaluator->replaceExpansionBoundary(Active->ControlDepth);
        ExpansionResult<hir::ConstValId> EvalRes = MaterializeForRuntime
                                                       ? Evaluator->evaluateAndMaterialize(Body, Checked.expression(), Checked.Type, TargetKind, Active->Source, Span, Temps, &AlreadyDiagnosed)
                                                       : Evaluator->evaluateExprToConstVal(Body, Checked.expression(), Checked.Type, Active->Source, Span, Temps);
        Evaluator->replaceExpansionBoundary(PreviousBoundary);
        if (!EvalRes)
        {
            if (EmitDiag && !AlreadyDiagnosed)
            {
                if (auto* Diag = std::get_if<core::Diagnostic>(&EvalRes.error()))
                {
                    static_cast<void>(Session.diagEmitter().emitErrorDiagnostic(*Diag));
                }
            }
            return std::nullopt;
        }
        return *EvalRes;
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
        if (Res.expression() != nullptr && Active->IsScratchComptimeBuilder && Evaluator != nullptr)
        {
            return evaluateHirWithComptime(Res, Expr->getSourceRange(), EmitDiag, false, MaterializeTargetKind::OwnedTargetSlot);
        }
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
