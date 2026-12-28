#ifndef INK_SEMA_RESOLVE_NAME_RESOLVER_H
#define INK_SEMA_RESOLVE_NAME_RESOLVER_H

#include "ink/core/name/name.h"
#include "ink/core/source/source_id.h"
#include "ink/core/source/source_range.h"
#include "ink/hir/types.h"
#include "ink/sema/resolve/visibility_checker.h"
#include "ink/sema/session/module_interface.h"
#include "ink/sema/session/sema_ids.h"

#include <cstdint>
#include <deque>
#include <expected>
#include <memory>
#include <optional>
#include <span>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace ink::sema
{
    class SemaSession;
    enum class SemDeclKind : std::uint8_t;

    enum class ScopeKind : std::uint8_t
    {
        Prelude,
        ModuleRoot,
        TemplateParams,
        BaseClause,
        NominalBody,
        InterfaceBody,
        ExtendBody,
        ComptimeDeclForIter,
        FuncParams,
        LambdaParams,
        HeaderInit,
        LexicalBlock,
        InstanceAuxiliary,
    };

    // A definition-time local has no concrete instance or slot yet.
    struct DefinitionLocal
    {
            hir::TypeId Type;
            bool IsConst = false;
    };

    struct ScopeBindingEntry
    {
            hir::DefId Def;
            HygieneId Hygiene;
            std::uint32_t VisibleFromOrder = 0;
            bool IsImported = false;
            bool IsWildcardImport = false;
            bool IsValueBinding = false;
            bool IsComptimeConst = false;
            bool IsComptimeVar = false;
            bool IsTemplateParam = false;
            std::uint32_t TemplateParamIndex = 0;
            DefinitionLocal Local;
            core::SourceId ImportSource;
            core::SourceRange ImportSpan;
    };

    struct NamespaceTreeNode
    {
            std::optional<ModuleId> BoundModule;
            bool IsAlias = false;
            core::SourceId BoundSource;
            core::SourceRange BoundSpan;
            std::unordered_map<core::Name, std::unique_ptr<NamespaceTreeNode>> Children;
    };

    struct PendingExpansionMask
    {
            std::optional<std::uint32_t> ProducerIndex;
            std::uint32_t VisibleFromOrder = 0;
            std::unordered_set<core::Name> KnownStaticNames;
            bool HasWildcardSpliceOrDynamic = false;
            std::optional<HygieneId> KnownHygiene;
            bool WaitForInstantiation = false;
    };

    struct LexicalScopeNode
    {
            ScopeId Id;
            ScopeId Parent;
            ModuleId OwnerModule;
            ScopeKind Kind = ScopeKind::LexicalBlock;
            hir::DefId OwnerDecl;
            bool IsLocalValueBarrier = false;
            bool AllowOuterComptimeConstOnly = false;
            bool AllowOuterComptimeVarRead = false;
            bool ForbidsSelfUse = false;
            bool ForbidsSelfRedecl = false;
            bool HasDependentBaseOrTarget = false;
            hir::TypeId BoundSelfType;
            const hir::MonomorphKey* ActiveInstance = nullptr;
            const struct TemplateSkeleton* ActiveSkeleton = nullptr;
            std::optional<SyntaxRootId> ActiveSyntaxRoot;
            std::unordered_map<core::Name, hir::GenericArg> BoundTemplateArgs;
            std::uint32_t CurrentOrder = 0;
            std::uint32_t CurrentSegmentScopeMark = 0;
            std::unordered_map<core::Name, std::vector<ScopeBindingEntry>> Symbols;
            std::vector<PendingExpansionMask> PendingExpansions;
    };

    enum class LookupOutcomeKind : std::uint8_t
    {
        NotFound,
        Decls,
        ModuleNamespace,
        SelfType,
        AmbiguousModuleAndSymbol,
        DependsOnPendingExpansion,
        ForbiddenSelfInInterface,
        ForbiddenInitHookRef,
        BlockedOuterLocalCapture,
        HiddenInstanceMemberRequiresSelf,
        PrivateCrossModuleOrigin,
    };

    struct UnqualifiedLookupResult
    {
            LookupOutcomeKind Kind = LookupOutcomeKind::NotFound;
            std::vector<hir::DefId> Decls;
            const NamespaceTreeNode* ModuleNode = nullptr;
            hir::TypeId SelfType;
            DefinitionLocal Local;
            hir::DefId BlockedOrHintDecl;
            bool WaitForInstantiation = false;
            std::vector<std::uint32_t> PendingProducers;
    };

    struct QualifiedModuleLookupResult
    {
            LookupOutcomeKind Kind = LookupOutcomeKind::NotFound;
            std::vector<std::uint32_t> PendingProducers;
            std::vector<hir::DefId> Decls;
            bool WasPrivate = false;
            bool WasInitHook = false;
    };

    struct ModulePendingImportLink
    {
            ModuleId TargetModule;
            core::Name ImportedName = core::NAME_None;
            core::Name LocalName = core::NAME_None;
            bool IsWildcard = false;
    };

    struct SpeculativeLookupObservation
    {
            ScopeId UseScope;
            core::Name Name = core::NAME_None;
            HygieneId RefHygiene;
            std::uint32_t UseOrder = 0;
            std::optional<ModuleId> QualifiedModule;
            LookupOutcomeKind Kind = LookupOutcomeKind::NotFound;
            std::vector<hir::DefId> Decls;
            hir::DefId Selected;
            const hir::MonomorphKey* Instance = nullptr;
    };

    struct QualifiedPathResult
    {
            LookupOutcomeKind Kind = LookupOutcomeKind::NotFound;
            std::vector<std::uint32_t> PendingProducers;
            std::vector<hir::DefId> Decls;
            std::optional<ModuleId> TargetModule;
            std::size_t ConsumedSegments = 0;
            std::size_t FailedSegmentIndex = 0;
            bool WasPrivate = false;
            bool WasInitHook = false;
            bool WasUnimportedModule = false;
            bool RootWasModuleNamespace = false;
    };

    class NameResolver final
    {
        public:
            explicit NameResolver(SemaSession& Session);

            ScopeId createScope(ScopeId Parent, ModuleId OwnerModule, ScopeKind Kind, hir::DefId OwnerDecl = {});
            LexicalScopeNode& scope(ScopeId Id) noexcept;
            const LexicalScopeNode& scope(ScopeId Id) const noexcept;

            bool validateProtocolName(core::Name Name, SemDeclKind Kind, core::SourceId Source, core::SourceRange Span) const;
            bool declareSymbol(ScopeId Scope, core::Name Name, ScopeBindingEntry Entry, core::SourceId Source, core::SourceRange Span);
            void removeDeclFromScope(ScopeId Scope, hir::DefId Def);
            void registerPendingExpansion(ScopeId Scope, PendingExpansionMask Mask);
            void removePendingExpansion(ScopeId Scope, std::uint32_t ProducerIndex);
            void clearPendingExpansions(ScopeId Scope);
            void setPendingImportLinks(ModuleId Importer, std::vector<ModulePendingImportLink> Links);
            void resetImportBindings(ModuleId Importer);
            bool bindNamespacePath(ModuleId Importer, std::span<const core::Name> PathSegments, ModuleId TargetModule, core::SourceId Source, core::SourceRange Span);
            bool bindModuleAlias(ModuleId Importer, core::Name Alias, ModuleId TargetModule, core::SourceId Source, core::SourceRange Span);
            bool isHardReservedTopLevelName(core::Name Name) const noexcept;
            bool isOuterTemplateParamName(ScopeId FromScope, core::Name Name) const noexcept;
            bool isInsideSelfRestrictedScope(ScopeId FromScope) const noexcept;

            const std::deque<LexicalScopeNode>& scopes() const noexcept;
            const NamespaceTreeNode* moduleNamespaceTree(ModuleId Module) const noexcept;

            void recordSelectedOverload(hir::DefId Selected, const hir::MonomorphKey* Instance);
            std::expected<UnqualifiedLookupResult, ModuleLoadError> lookupUnqualified(ScopeId UseScope, core::Name Name, HygieneId RefHygiene, std::uint32_t UseOrder);
            std::expected<QualifiedModuleLookupResult, ModuleLoadError> lookupQualifiedInModule(ModuleId TargetModule, core::Name MemberName, const VisibilityAccessContext& Access, core::SourceId UseSource, core::SourceRange UseSpan);
            std::expected<QualifiedPathResult, ModuleLoadError> resolveQualifiedPath(ScopeId UseScope, std::span<const core::Name> Segments, HygieneId RefHygiene, std::uint32_t UseOrder, core::SourceId UseSource, core::SourceRange UseSpan);

        private:
            friend class SuspendPendingExpansionsGuard;
            friend class SpeculativeLookupObserverGuard;

            void bindPreludeNamespace(ModuleId OwnerModule);
            bool bindModulePath(ModuleId Importer, std::span<const core::Name> Path, bool IsAlias, ModuleId TargetModule, core::SourceId Source, core::SourceRange Span);
            bool diagnoseConflict(core::Name Name, core::SourceId Source, core::SourceRange Span, core::SourceId PreviousSource, core::SourceRange PreviousSpan) const;
            void collectMatchingPendingProducers(const LexicalScopeNode& Node, core::Name Name, HygieneId RefHygiene, std::uint32_t EffectiveOrder, std::vector<std::uint32_t>& OutProducers, bool& OutWaitForInstantiation, std::optional<std::uint32_t> MinOrderExclusive = std::nullopt) const;

            SemaSession& Session;
            std::deque<LexicalScopeNode> Scopes;
            std::unordered_map<ModuleId, std::unique_ptr<NamespaceTreeNode>> ModuleNamespaces;
            std::unordered_map<std::uint32_t, std::vector<ModulePendingImportLink>> PendingImportLinksByModule;
            std::unordered_set<core::Name> HardReservedNames;
            bool SuspendAllPendingMasks = false;
            std::unordered_set<std::uint32_t> SuspendedPendingProducers;
            std::vector<std::vector<SpeculativeLookupObservation>*> SpeculativeObservers;
    };

    class SuspendPendingExpansionsGuard final
    {
        public:
            explicit SuspendPendingExpansionsGuard(NameResolver& Resolver) noexcept
                : Resolver(Resolver),
                  PreviousAll(Resolver.SuspendAllPendingMasks)
            {
                Resolver.SuspendAllPendingMasks = true;
            }

            ~SuspendPendingExpansionsGuard() noexcept
            {
                Resolver.SuspendAllPendingMasks = PreviousAll;
            }

            SuspendPendingExpansionsGuard(const SuspendPendingExpansionsGuard&) = delete;
            SuspendPendingExpansionsGuard& operator=(const SuspendPendingExpansionsGuard&) = delete;

        private:
            NameResolver& Resolver;
            bool PreviousAll = false;
    };

    class SpeculativeLookupObserverGuard final
    {
        public:
            SpeculativeLookupObserverGuard(NameResolver& Resolver, std::vector<SpeculativeLookupObservation>& Sink)
                : Resolver(Resolver),
                  Sink(&Sink)
            {
                Resolver.SpeculativeObservers.push_back(this->Sink);
            }

            ~SpeculativeLookupObserverGuard() noexcept
            {
                if (!Resolver.SpeculativeObservers.empty() && Resolver.SpeculativeObservers.back() == Sink)
                {
                    Resolver.SpeculativeObservers.pop_back();
                }
            }

            SpeculativeLookupObserverGuard(const SpeculativeLookupObserverGuard&) = delete;
            SpeculativeLookupObserverGuard& operator=(const SpeculativeLookupObserverGuard&) = delete;

        private:
            NameResolver& Resolver;
            std::vector<SpeculativeLookupObservation>* Sink = nullptr;
    };
} // namespace ink::sema

#endif
