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
    };

    struct UnqualifiedLookupResult
    {
            LookupOutcomeKind Kind = LookupOutcomeKind::NotFound;
            std::vector<hir::DefId> Decls;
            const NamespaceTreeNode* ModuleNode = nullptr;
            hir::TypeId SelfType;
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

    struct QualifiedPathResult
    {
            LookupOutcomeKind Kind = LookupOutcomeKind::NotFound;
            std::vector<hir::DefId> Decls;
            std::optional<ModuleId> TargetModule;
            std::size_t FailedSegmentIndex = 0;
            bool WasPrivate = false;
            bool WasInitHook = false;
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
            void registerPendingExpansion(ScopeId Scope, PendingExpansionMask Mask);
            bool bindNamespacePath(ModuleId Importer, std::span<const core::Name> PathSegments, ModuleId TargetModule, core::SourceId Source, core::SourceRange Span);
            bool bindModuleAlias(ModuleId Importer, core::Name Alias, ModuleId TargetModule, core::SourceId Source, core::SourceRange Span);
            void replaceImportBindings(ModuleId Importer, std::unordered_map<core::Name, std::vector<ScopeBindingEntry>> MergedRootSymbols, std::unique_ptr<NamespaceTreeNode> NewRoot);
            bool isHardReservedTopLevelName(core::Name Name) const noexcept;
            bool isOuterTemplateParamName(ScopeId FromScope, core::Name Name) const noexcept;
            bool isInsideSelfRestrictedScope(ScopeId FromScope) const noexcept;

            const std::deque<LexicalScopeNode>& scopes() const noexcept;
            const NamespaceTreeNode* moduleNamespaceTree(ModuleId Module) const noexcept;

            std::expected<UnqualifiedLookupResult, ModuleLoadError> lookupUnqualified(ScopeId UseScope, core::Name Name, HygieneId RefHygiene, std::uint32_t UseOrder);
            std::expected<QualifiedModuleLookupResult, ModuleLoadError> lookupQualifiedInModule(ModuleId TargetModule, core::Name MemberName, const VisibilityAccessContext& Access, core::SourceId UseSource, core::SourceRange UseSpan);
            std::expected<QualifiedPathResult, ModuleLoadError> resolveQualifiedPath(ScopeId UseScope, std::span<const core::Name> Segments, HygieneId RefHygiene, std::uint32_t UseOrder, core::SourceId UseSource, core::SourceRange UseSpan);

        private:
            void bindPreludeNamespace(ModuleId OwnerModule);
            bool bindModulePath(ModuleId Importer, std::span<const core::Name> Path, bool IsAlias, ModuleId TargetModule, core::SourceId Source, core::SourceRange Span);
            bool diagnoseConflict(core::Name Name, core::SourceId Source, core::SourceRange Span, core::SourceId PreviousSource, core::SourceRange PreviousSpan) const;

            SemaSession& Session;
            std::deque<LexicalScopeNode> Scopes;
            std::unordered_map<ModuleId, std::unique_ptr<NamespaceTreeNode>> ModuleNamespaces;
            std::unordered_set<core::Name> HardReservedNames;
    };
} // namespace ink::sema

#endif
