#include "ink/sema/generics/template_instantiator.h"

#include "ink/sema/resolve/visibility_checker.h"
#include "ink/core/diagnostic/diagnostic_builder.h"
#include "ink/core/name/name_pool.h"
#include "ink/core/support/hash.h"
#include "ink/core/support/macro_utils.h"
#include "ink/frontend/ast/ast_decl.h"
#include "ink/sema/diagnostics/lint_registry.h"
#include "ink/sema/diagnostics/sema_diag_emitter.h"
#include "ink/sema/diagnostics/sfinae_trap.h"
#include "ink/sema/query/query_engine.h"
#include "ink/sema/resolve/name_resolver.h"
#include "ink/sema/session/module_interface.h"
#include "ink/sema/session/sem_decl.h"
#include "ink/sema/session/sema_session.h"
#include "ink/sema/types/type_resolver.h"
#include "ink/sema/types/nominal_checker.h"

#include <algorithm>
#include <string>
#include <utility>
#include <vector>

namespace ink::sema
{
    namespace
    {
        namespace ast = frontend::ast;

        struct DepthPopper
        {
                TemplateInstantiator& Self;
                const InstantiationTraceNode* Saved;
                ~DepthPopper() noexcept
                {
                    Self.popDepthFrame(Saved);
                }
        };

        hir::TypeFlags initialFlagsForNominal(const SemDeclHeader& Header) noexcept
        {
            hir::TypeFlags Flags = Header.IsOpaqueFfi ? hir::TypeFlags::IsOpaqueFfi : hir::TypeFlags::None;
            if (Header.Kind == SemDeclKind::Class)
            {
                Flags |= hir::TypeFlags::IsClass;
            }
            else if (Header.Kind == SemDeclKind::Interface)
            {
                Flags |= hir::TypeFlags::IsInterface;
            }
            return Flags;
        }
    } // namespace

    std::size_t NominalInstanceCacheKeyHash::operator()(const NominalInstanceCacheKey& Key) const noexcept
    {
        std::size_t Seed = hir::DefIdHash{}(Key.NominalDef);
        return core::hashCombine(Seed, reinterpret_cast<std::uintptr_t>(Key.InstanceOrEnclosingKey));
    }

    TemplateInstantiator::TemplateInstantiator(SemaSession& Session, TypeResolver& Types, const SemaServices& Services)
        : Session(Session),
          Types(Types),
          Deducer(Session, Types, Services)
    {
    }

    void TemplateInstantiator::setHooks(InstantiatorHooks NewHooks)
    {
        Hooks = std::move(NewHooks);
    }

    const hir::MonomorphKey* TemplateInstantiator::internMonomorphKey(const hir::MonomorphKey* ParentInstance, hir::DefId TemplateDef, std::span<const hir::GenericArg> CanonicalArgs, std::span<const hir::ForwardMode> ForwardModes)
    {
        hir::MonomorphKey Raw;
        Raw.ParentInstance = ParentInstance;
        Raw.TemplateDef = TemplateDef;
        Raw.CanonicalArgs = CanonicalArgs;
        Raw.ForwardModes = ForwardModes;
        return Session.internMonomorphKey(Raw);
    }

    std::uint32_t TemplateInstantiator::currentDepth() const noexcept
    {
        return ActiveTraceNode != nullptr ? ActiveTraceNode->Depth : 0U;
    }

    const InstantiationTraceNode* TemplateInstantiator::currentTraceNode() const noexcept
    {
        return ActiveTraceNode;
    }

    void TemplateInstantiator::attachTraceNotes(core::Diagnostic& Diag, const InstantiationTraceNode* Node) const
    {
        std::uint32_t Count = 0U;
        for (const InstantiationTraceNode* Cur = Node; Cur != nullptr && Count < 16U; Cur = Cur->Parent, ++Count)
        {
            if (Cur->UseSource.valid())
            {
                Diag.Related.push_back(core::DiagnosticRelatedInformation{core::DiagnosticRelatedKind::InstantiationSite, Cur->UseSource, Cur->UseSpan, {}});
            }
        }
    }

    std::expected<const InstantiationTraceNode*, core::Diagnostic> TemplateInstantiator::pushDepthFrame(hir::DefId TemplateDef, const hir::MonomorphKey* Key, core::SourceId UseSource, core::SourceRange UseSpan, std::uint32_t BaseDepthOverride, const InstantiationTraceNode* BaseParentOverride)
    {
        const std::uint32_t Limit = Session.context().limits().TemplateMaxInstantiationDepth;
        const std::uint32_t BaseDepth = BaseParentOverride != nullptr ? BaseDepthOverride : currentDepth();
        const InstantiationTraceNode* Parent = BaseParentOverride != nullptr ? BaseParentOverride : ActiveTraceNode;

        if (BaseDepth >= Limit)
        {
            auto Diag = core::makeDiagnosticBuilder<core::DiagnosticKind::SemaTemplateInstantiationDepthExceeded>(UseSpan, static_cast<std::uint64_t>(Limit)).source(UseSource).build();
            attachTraceNotes(Diag, Parent);
            return std::unexpected(std::move(Diag));
        }

        const InstantiationTraceNode* Saved = ActiveTraceNode;
        TraceNodes.push_back(InstantiationTraceNode{
            .TemplateDef = TemplateDef,
            .Key = Key,
            .Depth = BaseDepth + 1U,
            .Parent = Parent,
            .UseSource = UseSource,
            .UseSpan = UseSpan,
        });
        ActiveTraceNode = &TraceNodes.back();
        return Saved;
    }

    void TemplateInstantiator::popDepthFrame(const InstantiationTraceNode* SavedParent) noexcept
    {
        ActiveTraceNode = SavedParent;
    }

    ScopeId TemplateInstantiator::createSubstitutionScope(const TemplateSkeleton& Skeleton, const hir::MonomorphKey& Key) const
    {
        // Collect chain from outermost ParentInstance down to Key.
        std::vector<const hir::MonomorphKey*> Chain;
        for (const hir::MonomorphKey* Cur = &Key; Cur != nullptr; Cur = Cur->ParentInstance)
        {
            Chain.push_back(Cur);
        }
        std::reverse(Chain.begin(), Chain.end());

        ScopeId ParentScope = Skeleton.DefinitionScope;
        if (!Chain.empty())
        {
            if (const auto OutermostRes = Session.unwrapModuleLoad(Session.getTemplateSkeleton(Chain.front()->TemplateDef)); OutermostRes && *OutermostRes != nullptr)
            {
                ParentScope = (*OutermostRes)->DefinitionScope;
            }
        }

        ScopeId CurrentScope = ParentScope;
        for (const hir::MonomorphKey* Frame : Chain)
        {
            const auto FrameSkelRes = Session.unwrapModuleLoad(Session.getTemplateSkeleton(Frame->TemplateDef));
            const TemplateSkeleton* FrameSkel = FrameSkelRes ? *FrameSkelRes : nullptr;
            const ModuleId OwnerMod{Frame->TemplateDef.ModuleIndex};
            const ScopeId NextScope = Session.nameResolver().createScope(CurrentScope, OwnerMod, ScopeKind::TemplateParams, Frame->TemplateDef);
            auto& Node = Session.nameResolver().scope(NextScope);
            Node.ActiveInstance = Frame;
            Node.ActiveSkeleton = FrameSkel;
            Node.ActiveSyntaxRoot = SyntaxRootId{0U};
            if (const auto* Cont = Session.findExpandedContainer(Frame->TemplateDef, Frame); Cont != nullptr && Cont->ContainerScope.valid())
            {
                Node.BoundSelfType = Session.nameResolver().scope(Cont->ContainerScope).BoundSelfType;
            }
            else if (const auto InstTy = Session.typeTable().findNominal(Frame->TemplateDef, Frame))
            {
                Node.BoundSelfType = *InstTy;
            }
            if (FrameSkel != nullptr)
            {
                for (std::size_t I = 0U; I < FrameSkel->Params.size() && I < Frame->CanonicalArgs.size(); ++I)
                {
                    Node.BoundTemplateArgs[FrameSkel->Params[I].Name] = Frame->CanonicalArgs[I];
                }
            }
            CurrentScope = NextScope;
        }
        return CurrentScope;
    }

    std::expected<const InstantiationTraceNode*, core::Diagnostic> TemplateInstantiator::enterInstantiation(hir::DefId Def, const hir::MonomorphKey* Key, core::SourceId Source, core::SourceRange Span, std::uint32_t BaseDepth, const InstantiationTraceNode* BaseTrace)
    {
        auto Depth = pushDepthFrame(Def, Key, Source, Span, BaseDepth, BaseTrace);
        if (!Depth)
        {
            // Exhausted depth is a hard error even within candidate deduction.
            SfinaeSuspendGuard Suspend(Session.diagEmitter());
            Session.diagEmitter().emitErrorDiagnostic(Depth.error());
        }
        return Depth;
    }

    ExpansionResult<ScopeId> TemplateInstantiator::checkSubstitution(const TemplateSkeleton& Skeleton, const hir::MonomorphKey& Key, const SemDeclHeader& Header, core::SourceId Source, core::SourceRange Span, bool IsSfinaeContext)
    {
        const ScopeId Scope = createSubstitutionScope(Skeleton, Key);
        WhereCursor Cursor;
        bool HardError = false;
        const auto Result = Deducer.whereEvaluator().evaluateWhereClause(Skeleton, Key, Scope, Cursor, IsSfinaeContext, HardError, Source, Span);
        INK_RETURN_IF(!Result, std::unexpected(Result.error()));
        INK_RETURN_IF(*Result, Scope);
        const auto Name = Header.Name != core::NAME_None ? core::NamePool::instance().text(Header.Name) : "extend";
        auto Diag = core::makeDiagnosticBuilder<core::DiagnosticKind::SemaWhereConstraintUnsatisfied>(Span, Name, "constraint evaluated to false").source(Source).build();
        if (!HardError && !IsSfinaeContext && Header.Kind != SemDeclKind::Extend)
        {
            Session.diagEmitter().emitErrorDiagnostic(Diag);
        }
        return std::unexpected(std::move(Diag));
    }

    ExpansionResult<hir::TypeId> TemplateInstantiator::instantiateNominalType(hir::DefId NominalDef, const hir::MonomorphKey& Key, ModuleId RequestorModule, core::SourceId UseSource, core::SourceRange UseSpan, bool IsSfinaeContext)
    {
        static_cast<void>(RequestorModule);
        const hir::MonomorphKey* InternedKey = Session.internMonomorphKey(Key);
        const NominalInstanceCacheKey CacheKey{NominalDef, InternedKey};
        if (const auto Existing = Session.typeTable().findNominal(NominalDef, InternedKey))
        {
            const auto Pending = PendingTypes.find(CacheKey);
            if (Pending != PendingTypes.end())
            {
                INK_RETURN_IF(Pending->second == NominalProgress::Checking, *Existing);
                if (Pending->second == NominalProgress::Failed)
                {
                    return std::unexpected(core::makeDiagnosticBuilder<core::DiagnosticKind::SemaGenericArgBindOrDeduceFailed>(UseSpan, "<nominal>", "nominal instance validation failed").source(UseSource).build());
                }
            }
            else if (Session.layoutTable().findNominalInfo(*Existing) && Session.findExpandedContainer(NominalDef, InternedKey))
            {
                Session.queryEngine().recordDependency(QueryKey::makeDecl(QueryKind::ExpandDeclScope, NominalDef, InternedKey), UseSource, UseSpan);
                return *Existing;
            }
        }

        const auto LoadedSkel = Session.unwrapModuleLoad(Session.getTemplateSkeleton(NominalDef));
        if (!LoadedSkel || *LoadedSkel == nullptr)
        {
            return std::unexpected(std::variant<core::Diagnostic, PendingExpansionWait>(core::makeDiagnosticBuilder<core::DiagnosticKind::SemaGenericArgBindOrDeduceFailed>(UseSpan, "<nominal>", "missing template skeleton").source(UseSource).build()));
        }
        const TemplateSkeleton& Skeleton = **LoadedSkel;
        const SemDeclHeader* DeclHdr = Session.findLoadedDeclHeader(NominalDef);
        if (DeclHdr == nullptr)
        {
            return std::unexpected(std::variant<core::Diagnostic, PendingExpansionWait>(core::makeDiagnosticBuilder<core::DiagnosticKind::SemaGenericArgBindOrDeduceFailed>(UseSpan, "<nominal>", "missing declaration header").source(UseSource).build()));
        }

        // Hydrated cross-package signatures can deliver nominal instances whose nested generic type
        // arguments (e.g. List[u8] inside Result[List[u8], IoError]) have not yet been instantiated.
        const auto EnsureNestedNominalArg = [&](auto&& Self, hir::TypeId ArgTy) -> void
        {
            if (!ArgTy.valid() || !Session.typeTable().contains(ArgTy))
            {
                return;
            }
            const hir::SemType& Info = Session.typeTable().get(ArgTy);
            if (Info.Kind == hir::SemTypeKind::NominalInstance && Info.NominalDef.valid() && Info.InstanceKey != nullptr)
            {
                const NominalInstanceCacheKey NestedKey{Info.NominalDef, Info.InstanceKey};
                if (!PendingTypes.contains(NestedKey) && (Session.layoutTable().findNominalInfo(ArgTy) == nullptr || Session.findExpandedContainer(Info.NominalDef, Info.InstanceKey) == nullptr))
                {
                    const auto* NestedHdr = Session.findLoadedDeclHeader(Info.NominalDef);
                    if (NestedHdr != nullptr && NestedHdr->IsTemplate && (NestedHdr->AstDecl != nullptr || Session.getSourceModule(ModuleId{NestedHdr->Def.ModuleIndex}) == nullptr || Session.findTemplateSkeleton(NestedHdr->Def) != nullptr))
                    {
                        static_cast<void>(instantiateNominalType(Info.NominalDef, *Info.InstanceKey, RequestorModule, UseSource, UseSpan, IsSfinaeContext));
                    }
                }
            }
            else if (Info.Kind == hir::SemTypeKind::Array || Info.Kind == hir::SemTypeKind::Slice || Info.Kind == hir::SemTypeKind::Pointer || Info.Kind == hir::SemTypeKind::Reference)
            {
                Self(Self, Info.ElementType);
            }
            else if (Info.Kind == hir::SemTypeKind::Tuple)
            {
                for (const hir::TypeId Elem : Info.TupleElements)
                {
                    Self(Self, Elem);
                }
            }
        };
        const auto EnsureGenericArg = [&](auto&& Self, const hir::GenericArg& Arg) -> void
        {
            if (Arg.isType())
            {
                EnsureNestedNominalArg(EnsureNestedNominalArg, Arg.typeArg());
            }
            else if (Arg.isPack())
            {
                for (const hir::GenericArg& Elem : Arg.packElements())
                {
                    Self(Self, Elem);
                }
            }
        };
        for (const hir::GenericArg& Arg : InternedKey->CanonicalArgs)
        {
            EnsureGenericArg(EnsureGenericArg, Arg);
        }

        auto DepthGuard = enterInstantiation(NominalDef, InternedKey, UseSource, UseSpan);
        INK_RETURN_IF(!DepthGuard, std::unexpected(std::move(DepthGuard.error())));
        const DepthPopper Popper{*this, *DepthGuard};

        const auto Substitution = checkSubstitution(Skeleton, *InternedKey, *DeclHdr, UseSource, UseSpan, IsSfinaeContext);
        INK_RETURN_IF(!Substitution, std::unexpected(Substitution.error()));
        const ScopeId SubstScope = *Substitution;

        // 2. Where passed! Suspend any outer SFINAE trap & candidate scope: nominal instantiation is shared and nominal body errors are ALWAYS hard errors!
        SfinaeSuspendGuard Suspend(Session.diagEmitter());
        CandidateSuspendGuard SuspendCandidate(Session.diagEmitter());

        // 3. Pre-reserve NominalInstance TypeId immediately to break recursive generic cycles (e.g. A[T] <-> B[T]).
        const hir::TypeId InstType = Session.typeTable().internNominalInstance(NominalDef, *InternedKey, initialFlagsForNominal(*DeclHdr));
        PendingTypes.insert_or_assign(CacheKey, NominalProgress::Checking);

        const LintSnapshotGuard Lint(Session.lintScopes(), DeclHdr->InheritedAllowLintMask);

        if ((Hooks.ExpandContainer && !Hooks.ExpandContainer(NominalDef, InternedKey, SubstScope, Skeleton)) || (Hooks.CheckNominalInstance && !Hooks.CheckNominalInstance(NominalDef, InternedKey)))
        {
            if (Session.queryEngine().hasPendingExpansionWait())
            {
                PendingTypes.insert_or_assign(CacheKey, NominalProgress::Retry);
                return std::unexpected(PendingExpansionWait{});
            }
            PendingTypes.insert_or_assign(CacheKey, NominalProgress::Failed);
            return std::unexpected(core::makeDiagnosticBuilder<core::DiagnosticKind::SemaGenericArgBindOrDeduceFailed>(UseSpan, core::NamePool::instance().text(DeclHdr->Name), "nominal instance validation failed").source(UseSource).build());
        }
        PendingTypes.erase(CacheKey);
        return InstType;
    }

    ExpansionResult<hir::TypeId> TemplateInstantiator::instantiateTypeAlias(hir::DefId AliasDef, const hir::MonomorphKey& Key, ModuleId RequestorModule, core::SourceId UseSource, core::SourceRange UseSpan, bool IsSfinaeContext)
    {
        static_cast<void>(RequestorModule);
        const hir::MonomorphKey* InternedKey = Session.internMonomorphKey(Key);
        QueryGuard Guard(Session.queryEngine(), QueryKey::makeDecl(QueryKind::TypeAliasExpand, AliasDef, InternedKey), UseSource, UseSpan);
        if (Guard.enterResult() != QueryEnterResult::Entered)
        {
            if (Guard.enterResult() == QueryEnterResult::CacheHitCompleted)
            {
                if (const auto* Alias = Session.findTypeAliasDetail(AliasDef, InternedKey); Alias && Alias->ResolvedTargetType.valid())
                {
                    return Alias->ResolvedTargetType;
                }
            }
            return std::unexpected(core::makeDiagnosticBuilder<core::DiagnosticKind::SemaGenericArgBindOrDeduceFailed>(UseSpan, "<alias>", "alias expansion failed").source(UseSource).build());
        }

        const auto LoadedSkel = Session.unwrapModuleLoad(Session.getTemplateSkeleton(AliasDef));
        if (!LoadedSkel || *LoadedSkel == nullptr)
        {
            return std::unexpected(std::variant<core::Diagnostic, PendingExpansionWait>(core::makeDiagnosticBuilder<core::DiagnosticKind::SemaGenericArgBindOrDeduceFailed>(UseSpan, "<alias>", "missing template skeleton").source(UseSource).build()));
        }
        const TemplateSkeleton& Skeleton = **LoadedSkel;
        const SemDeclHeader* DeclHdr = Session.findLoadedDeclHeader(AliasDef);
        if (DeclHdr == nullptr || DeclHdr->AstDecl == nullptr || DeclHdr->AstDecl->getKind() != ast::DeclKind::TypeAlias)
        {
            return std::unexpected(std::variant<core::Diagnostic, PendingExpansionWait>(core::makeDiagnosticBuilder<core::DiagnosticKind::SemaGenericArgBindOrDeduceFailed>(UseSpan, "<alias>", "invalid alias declaration").source(UseSource).build()));
        }

        auto DepthGuard = enterInstantiation(AliasDef, InternedKey, UseSource, UseSpan);
        INK_RETURN_IF(!DepthGuard, std::unexpected(std::move(DepthGuard.error())));
        const DepthPopper Popper{*this, *DepthGuard};

        const auto Substitution = checkSubstitution(Skeleton, *InternedKey, *DeclHdr, UseSource, UseSpan, IsSfinaeContext);
        INK_RETURN_IF(!Substitution, std::unexpected(Substitution.error()));
        const ScopeId SubstScope = *Substitution;

        const auto* AliasAst = ast::cast<ast::TypeAliasDecl>(DeclHdr->AstDecl);
        const LintSnapshotGuard Lint(Session.lintScopes(), DeclHdr->InheritedAllowLintMask);
        const hir::TypeId Resolved = Types.resolveTypeExpr(AliasAst->AliasedExpr, SubstScope, DeclHdr->Hygiene, TypePositionKind::GeneralTypeExpr, InternedKey, DeclHdr->IsComptime);
        if (!Resolved.valid() || Resolved == Session.typeTable().builtinError())
        {
            return std::unexpected(std::variant<core::Diagnostic, PendingExpansionWait>(core::makeDiagnosticBuilder<core::DiagnosticKind::SemaGenericArgBindOrDeduceFailed>(UseSpan, core::NamePool::instance().text(DeclHdr->Name), "alias substitution failed").source(UseSource).build()));
        }

        if (!VisibilityChecker(Session).checkPublicType({AliasDef, InternedKey}, Resolved, DeclHdr->Origin.Source, DeclHdr->Origin.Span))
        {
            return std::unexpected(std::variant<core::Diagnostic, PendingExpansionWait>(core::makeDiagnosticBuilder<core::DiagnosticKind::SemaGenericArgBindOrDeduceFailed>(UseSpan, core::NamePool::instance().text(DeclHdr->Name), "alias exposes a private type").source(UseSource).build()));
        }
        SemTypeAliasDetail Detail;
        Detail.TargetExprSyntax = AliasAst->AliasedExpr;
        Detail.DefinitionScope = SubstScope;
        Detail.ResolvedTargetType = Resolved;
        Session.storeTypeAliasDetail(AliasDef, std::move(Detail), InternedKey);
        if (Guard.finish(QueryOutcome::SuccessShareable) != QueryStatus::Completed)
        {
            INK_RETURN_IF(Session.queryEngine().hasPendingExpansionWait(), std::unexpected(PendingExpansionWait{}));
            return std::unexpected(core::makeDiagnosticBuilder<core::DiagnosticKind::SemaGenericArgBindOrDeduceFailed>(UseSpan, "<alias>", "alias expansion failed").source(UseSource).build());
        }
        return Resolved;
    }

    ExpansionResult<const ExpandedContainer*> TemplateInstantiator::instantiateExtend(hir::DefId ExtendDef, const hir::MonomorphKey& Key, hir::TypeId ConcreteHostType, ModuleId RequestorModule, core::SourceId UseSource, core::SourceRange UseSpan, bool IsSfinaeContext)
    {
        static_cast<void>(RequestorModule);
        const hir::MonomorphKey* InternedKey = Session.internMonomorphKey(Key);
        if (const ExpandedContainer* Existing = Session.findExpandedContainer(ExtendDef, InternedKey))
        {
            Session.queryEngine().recordDependency(QueryKey::makeDecl(QueryKind::ExpandDeclScope, ExtendDef, InternedKey), UseSource, UseSpan);
            return Existing;
        }

        const auto LoadedSkel = Session.unwrapModuleLoad(Session.getTemplateSkeleton(ExtendDef));
        if (!LoadedSkel || *LoadedSkel == nullptr)
        {
            return std::unexpected(std::variant<core::Diagnostic, PendingExpansionWait>(core::makeDiagnosticBuilder<core::DiagnosticKind::SemaGenericArgBindOrDeduceFailed>(UseSpan, "<extend>", "missing template skeleton").source(UseSource).build()));
        }
        const TemplateSkeleton& Skeleton = **LoadedSkel;
        const SemDeclHeader* DeclHdr = Session.findLoadedDeclHeader(ExtendDef);
        if (DeclHdr == nullptr)
        {
            return std::unexpected(std::variant<core::Diagnostic, PendingExpansionWait>(core::makeDiagnosticBuilder<core::DiagnosticKind::SemaGenericArgBindOrDeduceFailed>(UseSpan, "<extend>", "missing declaration header").source(UseSource).build()));
        }

        auto DepthGuard = enterInstantiation(ExtendDef, InternedKey, UseSource, UseSpan);
        INK_RETURN_IF(!DepthGuard, std::unexpected(std::move(DepthGuard.error())));
        const DepthPopper Popper{*this, *DepthGuard};

        const auto Substitution = checkSubstitution(Skeleton, *InternedKey, *DeclHdr, UseSource, UseSpan, IsSfinaeContext);
        INK_RETURN_IF(!Substitution, std::unexpected(Substitution.error()));
        const ScopeId SubstScope = *Substitution;

        // Where passed! Suspend SFINAE & candidate scope for member expansion inside the extend body.
        SfinaeSuspendGuard Suspend(Session.diagEmitter());
        CandidateSuspendGuard SuspendCandidate(Session.diagEmitter());
        const LintSnapshotGuard Lint(Session.lintScopes(), DeclHdr->InheritedAllowLintMask);
        if (!ConcreteHostType.valid())
        {
            const ast::Decl* ExtNode = DeclHdr->AstDecl != nullptr ? DeclHdr->AstDecl : Skeleton.AstDecl;
            if (ExtNode != nullptr && ExtNode->getKind() == ast::DeclKind::Extend)
            {
                const auto* ExtAst = ast::cast<ast::ExtendDecl>(ExtNode);
                if (ExtAst->TargetType != nullptr)
                {
                    const hir::TypeId ResolvedTarget = Types.resolveTypeNode(ExtAst->TargetType, SubstScope, DeclHdr->Hygiene, TypePositionKind::GeneralTypeExpr, InternedKey, false);
                    if (ResolvedTarget.valid() && ResolvedTarget != Session.typeTable().builtinError())
                    {
                        ConcreteHostType = ResolvedTarget;
                    }
                }
            }
        }
        if (Hooks.ExpandContainer && !Hooks.ExpandContainer(ExtendDef, InternedKey, SubstScope, Skeleton))
        {
            INK_RETURN_IF(Session.queryEngine().hasPendingExpansionWait(), std::unexpected(PendingExpansionWait{}));
            return std::unexpected(core::makeDiagnosticBuilder<core::DiagnosticKind::SemaGenericArgBindOrDeduceFailed>(UseSpan, "extend", "member expansion failed").source(UseSource).build());
        }
        const ExpandedContainer* Container = Session.findExpandedContainer(ExtendDef, InternedKey);
        if (Container != nullptr)
        {
            if (ConcreteHostType.valid())
            {
                Session.nameResolver().scope(Container->ContainerScope).BoundSelfType = ConcreteHostType;
            }
            for (const hir::DefId MemberDef : Container->OrderedDecls)
            {
                const SemDeclHeader* MHdr = Session.findLoadedDeclHeader(MemberDef);
                if (MHdr == nullptr || MHdr->IsTemplate)
                {
                    continue;
                }
                if (MHdr->AstDecl != nullptr && MHdr->AstDecl->getKind() == ast::DeclKind::Func)
                {
                    static_cast<void>(Types.resolveFuncSignature(MemberDef, InternedKey, Container->ContainerScope));
                }
                else if (MHdr->Kind == SemDeclKind::TypeAlias && MHdr->AstDecl != nullptr && MHdr->AstDecl->getKind() == ast::DeclKind::TypeAlias)
                {
                    const auto* AliasAst = ast::cast<ast::TypeAliasDecl>(MHdr->AstDecl);
                    const hir::TypeId Resolved = Types.resolveTypeExpr(AliasAst->AliasedExpr, Container->ContainerScope, MHdr->Hygiene, TypePositionKind::GeneralTypeExpr, InternedKey, MHdr->IsComptime);
                    if (Resolved != Session.typeTable().builtinError())
                    {
                        SemTypeAliasDetail Detail;
                        Detail.TargetExprSyntax = AliasAst->AliasedExpr;
                        Detail.DefinitionScope = Container->ContainerScope;
                        Detail.ResolvedTargetType = Resolved;
                        Session.storeTypeAliasDetail(MemberDef, std::move(Detail), InternedKey);
                    }
                }
                else if (MHdr->Kind == SemDeclKind::StaticField)
                {
                    static_cast<void>(Types.resolveGlobalDeclType(MemberDef, InternedKey, Container->ContainerScope));
                }
                if (MHdr->Kind == SemDeclKind::StaticField || MHdr->Kind == SemDeclKind::TypeAlias)
                {
                    VisibilityChecker(Session).checkPublicSignatureConsistency({MemberDef, InternedKey});
                }
            }
            if (ConcreteHostType.valid() && !NominalChecker(Session, Types).checkExtensionMembers(*Container, ConcreteHostType))
            {
                return std::unexpected(core::makeDiagnosticBuilder<core::DiagnosticKind::SemaGenericArgBindOrDeduceFailed>(UseSpan, "extend", "member conflict").source(UseSource).build());
            }
        }
        return Container;
    }

    ExpansionResult<const SemFunctionDetail*> TemplateInstantiator::instantiateFunctionSignature(hir::DefId FuncDef, const hir::MonomorphKey& Key, ModuleId RequestorModule, core::SourceId UseSource, core::SourceRange UseSpan, bool IsSfinaeContext)
    {
        static_cast<void>(RequestorModule);
        const hir::MonomorphKey* InternedKey = Session.internMonomorphKey(Key);
        if (Session.findFunctionDetail(FuncDef, InternedKey))
        {
            return Session.readFunctionSignature(FuncDef, UseSource, UseSpan, InternedKey);
        }

        auto DepthGuard = enterInstantiation(FuncDef, InternedKey, UseSource, UseSpan);
        INK_RETURN_IF(!DepthGuard, std::unexpected(std::move(DepthGuard.error())));
        const DepthPopper Popper{*this, *DepthGuard};

        std::optional<SfinaeDiagTrap> Trap;
        if (IsSfinaeContext)
        {
            Trap.emplace(Session.diagEmitter());
        }
        if (Hooks.ResolveFuncSignature)
        {
            if (!Hooks.ResolveFuncSignature(FuncDef, InternedKey))
            {
                if (Session.queryEngine().hasPendingExpansionWait())
                {
                    return std::unexpected(PendingExpansionWait{});
                }
                return std::unexpected(std::variant<core::Diagnostic, PendingExpansionWait>(core::makeDiagnosticBuilder<core::DiagnosticKind::SemaGenericArgBindOrDeduceFailed>(UseSpan, "<func>", "function signature instantiation failed").source(UseSource).build()));
            }
        }
        if (Trap && Trap->encounteredHardError())
        {
            return std::unexpected(std::variant<core::Diagnostic, PendingExpansionWait>(core::makeDiagnosticBuilder<core::DiagnosticKind::SemaGenericArgBindOrDeduceFailed>(UseSpan, "<func>", "function signature instantiation failed").source(UseSource).build()));
        }
        return Session.findFunctionDetail(FuncDef, InternedKey);
    }

    ExpansionResult<const hir::HirFuncBody*> TemplateInstantiator::instantiateFunction(hir::DefId FuncDef, const hir::MonomorphKey& Key, ModuleId RequestorModule, std::uint32_t BaseDepth, const InstantiationTraceNode* BaseTrace, core::SourceId UseSource, core::SourceRange UseSpan)
    {
        const hir::MonomorphKey* InternedKey = Session.internMonomorphKey(Key);
        if (Session.findLoweredBody(Session.functionBodyKey(FuncDef, InternedKey)))
        {
            return Session.readFunctionBody({FuncDef, InternedKey}, UseSource, UseSpan);
        }

        auto SigRes = instantiateFunctionSignature(FuncDef, *InternedKey, RequestorModule, UseSource, UseSpan, false);
        if (!SigRes.has_value())
        {
            return std::unexpected(std::move(SigRes.error()));
        }

        auto DepthGuard = enterInstantiation(FuncDef, InternedKey, UseSource, UseSpan, BaseDepth, BaseTrace);
        INK_RETURN_IF(!DepthGuard, std::unexpected(std::move(DepthGuard.error())));
        const DepthPopper Popper{*this, *DepthGuard};

        // Function body errors of a selected instantiation are ALWAYS hard errors!
        SfinaeSuspendGuard Suspend(Session.diagEmitter());
        CandidateSuspendGuard SuspendCandidate(Session.diagEmitter());

        const hir::HirFuncBody* Body = nullptr;
        if (Hooks.LowerFunctionBody)
        {
            Body = Hooks.LowerFunctionBody(FuncDef, InternedKey, UseSource, UseSpan);
        }
        return Body;
    }

    void TemplateInstantiator::invalidateInstanceCaches(const QueryKey& ChangedRoot) noexcept
    {
        std::erase_if(PendingTypes, [&](const auto& Entry)
                      {
                          return Entry.second == NominalProgress::Retry && (Entry.first.NominalDef == ChangedRoot.TargetDef || (Entry.first.InstanceOrEnclosingKey && Entry.first.InstanceOrEnclosingKey == ChangedRoot.InstanceKey));
                      });
    }
} // namespace ink::sema
