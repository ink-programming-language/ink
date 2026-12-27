#include "ink/sema/generics/template_instantiator.h"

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

#include <algorithm>
#include <string>
#include <utility>
#include <vector>

namespace ink::sema
{
    namespace
    {
        namespace ast = frontend::ast;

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
        core::hashCombine(Seed, reinterpret_cast<std::uintptr_t>(Key.InstanceOrEnclosingKey));
        return Seed;
    }

    TemplateInstantiator::TemplateInstantiator(SemaSession& Session, TypeResolver& Types, LayoutCalculator& Layouts, const SemaServices& Services)
        : Session(Session),
          Types(Types),
          Layouts(Layouts),
          Services(Services),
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

    std::expected<const InstantiationTraceNode*, core::Diagnostic> TemplateInstantiator::pushAliasDepthFrame(hir::DefId AliasDef, const hir::MonomorphKey* Key, core::SourceId UseSource, core::SourceRange UseSpan)
    {
        return pushDepthFrame(AliasDef, Key, UseSource, UseSpan);
    }

    std::expected<const InstantiationTraceNode*, core::Diagnostic> TemplateInstantiator::pushDelegationDepthFrame(hir::DefId CtorDef, const hir::MonomorphKey* Key, core::SourceId UseSource, core::SourceRange UseSpan)
    {
        return pushDepthFrame(CtorDef, Key, UseSource, UseSpan);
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
        if (const auto* OutermostSkel = !Chain.empty() ? Session.findTemplateSkeleton(Chain.front()->TemplateDef) : nullptr)
        {
            ParentScope = OutermostSkel->DefinitionScope;
        }

        ScopeId CurrentScope = ParentScope;
        for (const hir::MonomorphKey* Frame : Chain)
        {
            const TemplateSkeleton* FrameSkel = Session.findTemplateSkeleton(Frame->TemplateDef);
            const ModuleId OwnerMod{Frame->TemplateDef.ModuleIndex};
            const ScopeId NextScope = Session.nameResolver().createScope(CurrentScope, OwnerMod, ScopeKind::TemplateParams, Frame->TemplateDef);
            auto& Node = Session.nameResolver().scope(NextScope);
            Node.ActiveInstance = Frame;
            Node.ActiveSkeleton = FrameSkel;
            Node.ActiveSyntaxRoot = SyntaxRootId{0U};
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

    ExpansionResult<hir::TypeId> TemplateInstantiator::instantiateNominalType(hir::DefId NominalDef, const hir::MonomorphKey& Key, ModuleId RequestorModule, core::SourceId UseSource, core::SourceRange UseSpan, bool IsSfinaeContext)
    {
        static_cast<void>(RequestorModule);
        const hir::MonomorphKey* InternedKey = Session.internMonomorphKey(Key);
        const NominalInstanceCacheKey CacheKey{NominalDef, InternedKey};
        if (const auto It = InstantiatedTypes.find(CacheKey); It != InstantiatedTypes.end())
        {
            return It->second;
        }
        if (const auto Existing = Session.typeTable().findNominal(NominalDef, InternedKey); Existing.has_value() && Session.layoutTable().findNominalInfo(*Existing) != nullptr && Session.findExpandedContainer(NominalDef, InternedKey) != nullptr)
        {
            InstantiatedTypes.emplace(CacheKey, *Existing);
            return *Existing;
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

        auto DepthGuard = pushDepthFrame(NominalDef, InternedKey, UseSource, UseSpan);
        if (!DepthGuard.has_value())
        {
            // Depth overflow is ALWAYS a hard error (never SFINAE!).
            SfinaeSuspendGuard Suspend(Session.diagEmitter());
            Session.diagEmitter().emitErrorDiagnostic(DepthGuard.error());
            return std::unexpected(std::variant<core::Diagnostic, PendingExpansionWait>(std::move(DepthGuard.error())));
        }
        struct DepthPopper
        {
                TemplateInstantiator& Self;
                const InstantiationTraceNode* Saved;
                ~DepthPopper() noexcept
                {
                    Self.popDepthFrame(Saved);
                }
        } Popper{*this, *DepthGuard};

        const ScopeId SubstScope = createSubstitutionScope(Skeleton, *InternedKey);

        // 1. Check where clause (SFINAE-eligible if IsSfinaeContext == true).
        WhereCursor Cursor;
        bool HardWhereErr = false;
        const auto WhereRes = Deducer.whereEvaluator().evaluateWhereClause(Skeleton, *InternedKey, SubstScope, Cursor, IsSfinaeContext, HardWhereErr, UseSource, UseSpan);
        if (!WhereRes.has_value())
        {
            return std::unexpected(std::variant<core::Diagnostic, PendingExpansionWait>(WhereRes.error()));
        }
        if (!*WhereRes)
        {
            const std::string_view Sym = DeclHdr->Name != core::NAME_None ? core::NamePool::instance().text(DeclHdr->Name) : "<nominal>";
            auto Diag = core::makeDiagnosticBuilder<core::DiagnosticKind::SemaWhereConstraintUnsatisfied>(UseSpan, Sym, "constraint evaluated to false").source(UseSource).build();
            if (!HardWhereErr && !IsSfinaeContext)
            {
                Session.diagEmitter().emitErrorDiagnostic(Diag);
            }
            return std::unexpected(std::variant<core::Diagnostic, PendingExpansionWait>(std::move(Diag)));
        }

        // 2. Where passed! Suspend any outer SFINAE trap & candidate scope: nominal instantiation is shared and nominal body errors are ALWAYS hard errors!
        SfinaeSuspendGuard Suspend(Session.diagEmitter());
        CandidateSuspendGuard SuspendCandidate(Session.diagEmitter());

        // 3. Pre-reserve NominalInstance TypeId immediately to break recursive generic cycles (e.g. A[T] <-> B[T]).
        const hir::TypeId InstType = Session.typeTable().internNominalInstance(NominalDef, *InternedKey, initialFlagsForNominal(*DeclHdr));
        InstantiatedTypes.emplace(CacheKey, InstType);

        const LintSnapshotGuard Lint(Session.lintScopes(), DeclHdr->InheritedAllowLintMask);

        // 4. Expand container members & bases in SubstScope.
        if (Hooks.ExpandContainer)
        {
            if (!Hooks.ExpandContainer(NominalDef, InternedKey, SubstScope, Skeleton))
            {
                return InstType;
            }
        }

        // 5. Run decoupled NominalInfo / Hierarchy / Member signatures / Static comptime const checks.
        if (Hooks.CheckNominalInstance)
        {
            static_cast<void>(Hooks.CheckNominalInstance(NominalDef, InternedKey));
        }

        return InstType;
    }

    ExpansionResult<hir::TypeId> TemplateInstantiator::instantiateTypeAlias(hir::DefId AliasDef, const hir::MonomorphKey& Key, ModuleId RequestorModule, core::SourceId UseSource, core::SourceRange UseSpan, bool IsSfinaeContext)
    {
        static_cast<void>(RequestorModule);
        const hir::MonomorphKey* InternedKey = Session.internMonomorphKey(Key);
        const InstantiatedDeclKey CacheKey{AliasDef, InternedKey};
        if (const auto It = InstantiatedAliases.find(CacheKey); It != InstantiatedAliases.end())
        {
            return It->second;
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

        auto DepthGuard = pushAliasDepthFrame(AliasDef, InternedKey, UseSource, UseSpan);
        if (!DepthGuard.has_value())
        {
            SfinaeSuspendGuard Suspend(Session.diagEmitter());
            Session.diagEmitter().emitErrorDiagnostic(DepthGuard.error());
            return std::unexpected(std::variant<core::Diagnostic, PendingExpansionWait>(std::move(DepthGuard.error())));
        }
        struct DepthPopper
        {
                TemplateInstantiator& Self;
                const InstantiationTraceNode* Saved;
                ~DepthPopper() noexcept
                {
                    Self.popDepthFrame(Saved);
                }
        } Popper{*this, *DepthGuard};

        const ScopeId SubstScope = createSubstitutionScope(Skeleton, *InternedKey);

        WhereCursor Cursor;
        bool HardWhereErr = false;
        const auto WhereRes = Deducer.whereEvaluator().evaluateWhereClause(Skeleton, *InternedKey, SubstScope, Cursor, IsSfinaeContext, HardWhereErr, UseSource, UseSpan);
        if (!WhereRes.has_value())
        {
            return std::unexpected(std::variant<core::Diagnostic, PendingExpansionWait>(WhereRes.error()));
        }
        if (!*WhereRes)
        {
            const std::string_view Sym = DeclHdr->Name != core::NAME_None ? core::NamePool::instance().text(DeclHdr->Name) : "<alias>";
            auto Diag = core::makeDiagnosticBuilder<core::DiagnosticKind::SemaWhereConstraintUnsatisfied>(UseSpan, Sym, "constraint evaluated to false").source(UseSource).build();
            if (!HardWhereErr && !IsSfinaeContext)
            {
                Session.diagEmitter().emitErrorDiagnostic(Diag);
            }
            return std::unexpected(std::variant<core::Diagnostic, PendingExpansionWait>(std::move(Diag)));
        }

        const auto* AliasAst = ast::cast<ast::TypeAliasDecl>(DeclHdr->AstDecl);
        const LintSnapshotGuard Lint(Session.lintScopes(), DeclHdr->InheritedAllowLintMask);
        const hir::TypeId Resolved = Types.resolveTypeExpr(AliasAst->AliasedExpr, SubstScope, DeclHdr->Hygiene, TypePositionKind::GeneralTypeExpr, InternedKey, DeclHdr->IsComptime);
        if (!Resolved.valid() || Resolved == Session.typeTable().builtinError())
        {
            return std::unexpected(std::variant<core::Diagnostic, PendingExpansionWait>(core::makeDiagnosticBuilder<core::DiagnosticKind::SemaGenericArgBindOrDeduceFailed>(UseSpan, core::NamePool::instance().text(DeclHdr->Name), "alias substitution failed").source(UseSource).build()));
        }

        SemTypeAliasDetail Detail;
        Detail.TargetExprSyntax = AliasAst->AliasedExpr;
        Detail.DefinitionScope = SubstScope;
        Detail.ResolvedTargetType = Resolved;
        Session.storeTypeAliasDetail(AliasDef, std::move(Detail), InternedKey);
        InstantiatedAliases.emplace(CacheKey, Resolved);
        return Resolved;
    }

    ExpansionResult<const ExpandedContainer*> TemplateInstantiator::instantiateExtend(hir::DefId ExtendDef, const hir::MonomorphKey& Key, hir::TypeId ConcreteHostType, ModuleId RequestorModule, core::SourceId UseSource, core::SourceRange UseSpan, bool IsSfinaeContext)
    {
        static_cast<void>(RequestorModule);
        const hir::MonomorphKey* InternedKey = Session.internMonomorphKey(Key);
        const InstantiatedDeclKey CacheKey{ExtendDef, InternedKey};
        if (const auto It = InstantiatedExtends.find(CacheKey); It != InstantiatedExtends.end())
        {
            return It->second;
        }
        if (const ExpandedContainer* Existing = Session.findExpandedContainer(ExtendDef, InternedKey))
        {
            InstantiatedExtends.emplace(CacheKey, Existing);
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

        auto DepthGuard = pushDepthFrame(ExtendDef, InternedKey, UseSource, UseSpan);
        if (!DepthGuard.has_value())
        {
            SfinaeSuspendGuard Suspend(Session.diagEmitter());
            Session.diagEmitter().emitErrorDiagnostic(DepthGuard.error());
            return std::unexpected(std::variant<core::Diagnostic, PendingExpansionWait>(std::move(DepthGuard.error())));
        }
        struct DepthPopper
        {
                TemplateInstantiator& Self;
                const InstantiationTraceNode* Saved;
                ~DepthPopper() noexcept
                {
                    Self.popDepthFrame(Saved);
                }
        } Popper{*this, *DepthGuard};

        const ScopeId SubstScope = createSubstitutionScope(Skeleton, *InternedKey);

        // Evaluate conditional extend where-clause in SFINAE context if requested.
        WhereCursor Cursor;
        bool HardWhereErr = false;
        const auto WhereRes = Deducer.whereEvaluator().evaluateWhereClause(Skeleton, *InternedKey, SubstScope, Cursor, IsSfinaeContext, HardWhereErr, UseSource, UseSpan);
        if (!WhereRes.has_value())
        {
            return std::unexpected(std::variant<core::Diagnostic, PendingExpansionWait>(WhereRes.error()));
        }
        if (!*WhereRes)
        {
            auto Diag = core::makeDiagnosticBuilder<core::DiagnosticKind::SemaWhereConstraintUnsatisfied>(UseSpan, "extend", "constraint evaluated to false").source(UseSource).build();
            return std::unexpected(std::variant<core::Diagnostic, PendingExpansionWait>(std::move(Diag)));
        }

        // Where passed! Suspend SFINAE & candidate scope for member expansion inside the extend body.
        SfinaeSuspendGuard Suspend(Session.diagEmitter());
        CandidateSuspendGuard SuspendCandidate(Session.diagEmitter());
        const LintSnapshotGuard Lint(Session.lintScopes(), DeclHdr->InheritedAllowLintMask);
        if (Hooks.ExpandContainer)
        {
            static_cast<void>(Hooks.ExpandContainer(ExtendDef, InternedKey, SubstScope, Skeleton));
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
            }
            InstantiatedExtends.emplace(CacheKey, Container);
        }
        return Container;
    }

    ExpansionResult<const SemFunctionDetail*> TemplateInstantiator::instantiateFunctionSignature(hir::DefId FuncDef, const hir::MonomorphKey& Key, ModuleId RequestorModule, core::SourceId UseSource, core::SourceRange UseSpan, bool IsSfinaeContext)
    {
        static_cast<void>(RequestorModule);
        const hir::MonomorphKey* InternedKey = Session.internMonomorphKey(Key);
        if (const SemFunctionDetail* Existing = Session.findFunctionDetail(FuncDef, InternedKey))
        {
            return Existing;
        }

        auto DepthGuard = pushDepthFrame(FuncDef, InternedKey, UseSource, UseSpan);
        if (!DepthGuard.has_value())
        {
            SfinaeSuspendGuard Suspend(Session.diagEmitter());
            Session.diagEmitter().emitErrorDiagnostic(DepthGuard.error());
            return std::unexpected(std::variant<core::Diagnostic, PendingExpansionWait>(std::move(DepthGuard.error())));
        }
        struct DepthPopper
        {
                TemplateInstantiator& Self;
                const InstantiationTraceNode* Saved;
                ~DepthPopper() noexcept
                {
                    Self.popDepthFrame(Saved);
                }
        } Popper{*this, *DepthGuard};

        std::optional<SfinaeDiagTrap> Trap;
        if (IsSfinaeContext)
        {
            Trap.emplace(Session.diagEmitter());
        }
        if (Hooks.ResolveFuncSignature)
        {
            if (!Hooks.ResolveFuncSignature(FuncDef, InternedKey))
            {
                return std::unexpected(std::variant<core::Diagnostic, PendingExpansionWait>(core::makeDiagnosticBuilder<core::DiagnosticKind::SemaGenericArgBindOrDeduceFailed>(UseSpan, "<func>", "function signature instantiation failed").source(UseSource).build()));
            }
        }
        return Session.findFunctionDetail(FuncDef, InternedKey);
    }

    ExpansionResult<const hir::HirFuncBody*> TemplateInstantiator::instantiateFunction(hir::DefId FuncDef, const hir::MonomorphKey& Key, ModuleId RequestorModule, std::uint32_t BaseDepth, const InstantiationTraceNode* BaseTrace, core::SourceId UseSource, core::SourceRange UseSpan)
    {
        const hir::MonomorphKey* InternedKey = Session.internMonomorphKey(Key);
        const InstantiatedDeclKey CacheKey{FuncDef, InternedKey};
        if (const auto It = InstantiatedFunctions.find(CacheKey); It != InstantiatedFunctions.end())
        {
            return It->second;
        }
        if (const hir::HirFuncBody* Existing = Session.findLoweredBody({FuncDef, InternedKey}))
        {
            InstantiatedFunctions.emplace(CacheKey, Existing);
            return Existing;
        }

        auto SigRes = instantiateFunctionSignature(FuncDef, *InternedKey, RequestorModule, UseSource, UseSpan, false);
        if (!SigRes.has_value())
        {
            return std::unexpected(std::move(SigRes.error()));
        }

        auto DepthGuard = pushDepthFrame(FuncDef, InternedKey, UseSource, UseSpan, BaseDepth, BaseTrace);
        if (!DepthGuard.has_value())
        {
            SfinaeSuspendGuard Suspend(Session.diagEmitter());
            Session.diagEmitter().emitErrorDiagnostic(DepthGuard.error());
            return std::unexpected(std::variant<core::Diagnostic, PendingExpansionWait>(std::move(DepthGuard.error())));
        }
        struct DepthPopper
        {
                TemplateInstantiator& Self;
                const InstantiationTraceNode* Saved;
                ~DepthPopper() noexcept
                {
                    Self.popDepthFrame(Saved);
                }
        } Popper{*this, *DepthGuard};

        // Function body errors of a selected instantiation are ALWAYS hard errors!
        SfinaeSuspendGuard Suspend(Session.diagEmitter());
        CandidateSuspendGuard SuspendCandidate(Session.diagEmitter());

        const hir::HirFuncBody* Body = nullptr;
        if (Hooks.LowerFunctionBody)
        {
            Body = Hooks.LowerFunctionBody(FuncDef, InternedKey, UseSource, UseSpan);
        }
        if (Body != nullptr)
        {
            InstantiatedFunctions.emplace(CacheKey, Body);
        }
        return Body;
    }

    void TemplateInstantiator::invalidateInstanceCaches(const QueryKey& ChangedRoot) noexcept
    {
        std::erase_if(InstantiatedTypes, [&](const auto& Entry)
                      {
                          return Entry.first.NominalDef == ChangedRoot.TargetDef || (Entry.first.InstanceOrEnclosingKey != nullptr && Entry.first.InstanceOrEnclosingKey == ChangedRoot.InstanceKey);
                      });
        std::erase_if(InstantiatedAliases, [&](const auto& Entry)
                      {
                          return Entry.first.Def == ChangedRoot.TargetDef || (Entry.first.Instance != nullptr && Entry.first.Instance == ChangedRoot.InstanceKey);
                      });
        std::erase_if(InstantiatedFunctions, [&](const auto& Entry)
                      {
                          return Entry.first.Def == ChangedRoot.TargetDef || (Entry.first.Instance != nullptr && Entry.first.Instance == ChangedRoot.InstanceKey);
                      });
        std::erase_if(InstantiatedExtends, [&](const auto& Entry)
                      {
                          return Entry.first.Def == ChangedRoot.TargetDef || (Entry.first.Instance != nullptr && Entry.first.Instance == ChangedRoot.InstanceKey);
                      });
    }
} // namespace ink::sema
