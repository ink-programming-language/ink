#ifndef INK_SEMA_RESOLVE_MODULE_GRAPH_H
#define INK_SEMA_RESOLVE_MODULE_GRAPH_H

#include "ink/core/diagnostic/diagnostic.h"
#include "ink/core/name/name.h"
#include "ink/core/source/source_id.h"
#include "ink/core/source/source_range.h"
#include "ink/frontend/ast/ast_decl.h"
#include "ink/sema/session/module_interface.h"
#include "ink/sema/session/sema_ids.h"

#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace ink::sema
{
    class SemaSession;
    struct ModuleScc;

    enum class ModuleDepKind : std::uint8_t
    {
        ConservativeCandidate,
        ExplicitImport,
        ImplicitBuiltin,
        ImplicitCore,
        DisambiguationProbe,
    };

    struct ModuleDepEdge
    {
            ModuleId Target;
            ModuleDepKind Kind = ModuleDepKind::ExplicitImport;
            core::SourceId Source;
            core::SourceRange Span;
    };

    class ModuleGraph final
    {
        public:
            void registerModule(ModuleId Id, std::string PackageName);
            void addDependency(ModuleId From, ModuleDepEdge Edge);
            void replaceDependencies(ModuleId From, std::vector<ModuleDepEdge> FinalEdges);

            std::span<const ModuleDepEdge> dependenciesOf(ModuleId From) const noexcept;
            std::string_view packageOf(ModuleId Id) const noexcept;
            bool hasPackageCycle(std::vector<std::string>& OutCyclePackages) const;

        private:
            std::unordered_map<std::uint32_t, std::string> PackageByModule;
            std::unordered_map<std::uint32_t, std::vector<ModuleDepEdge>> EdgesByModule;
    };

    struct ResolvedModuleTarget
    {
            bool IsConcreteModule = false;
            std::optional<ModuleId> Module;
            std::string CanonicalPath;
            std::string DirectoryPath;
    };

    class ModulePathResolver final
    {
        public:
            explicit ModulePathResolver(SemaSession& Session);

            std::expected<ResolvedModuleTarget, core::Diagnostic> resolveAbsolutePath(std::span<const core::Name> Segments, core::SourceId Source, core::SourceRange Span) const;
            std::expected<ResolvedModuleTarget, core::Diagnostic> resolveRelativePath(ModuleId CurrentModule, std::uint32_t DotCount, std::span<const core::Name> TailSegments, core::SourceId Source, core::SourceRange Span) const;
            std::expected<std::optional<ModuleId>, ModuleLoadError> probeSubmodule(const ResolvedModuleTarget& Parent, core::Name Segment, core::SourceId Source, core::SourceRange Span) const;

        private:
            SemaSession& Session;
    };

    struct ResolvedImport
    {
            ModuleId Importer;
            core::SourceId Source;
            core::SourceRange Span;
            ResolvedModuleTarget Target;
            const frontend::ast::DottedAsName* Direct = nullptr;
            const frontend::ast::ImportAsName* Item = nullptr;
            std::optional<ModuleId> Submodule;
    };

    // A read-only view for test selection before the SCC has registered its declarations.
    struct BuiltinImportAliases
    {
            std::unordered_set<core::Name> Modules;
            std::unordered_map<core::Name, core::Name> Members;

            void expandAlias(std::vector<core::Name>& Path) const;
    };

    class ImportBinder final
    {
        public:
            ImportBinder(SemaSession& Session, ModulePathResolver& PathResolver);

            bool collectModuleImports(ModuleId Module, std::span<const frontend::ast::Decl* const> TopLevelItems);
            BuiltinImportAliases builtinAliases(ModuleId Module) const;
            bool bindModuleImports(ModuleId Module, std::span<const frontend::ast::Decl* const> TopLevelItems, std::span<const ModuleId> Scc = {});
            bool rebindDeferredSameSccImports(std::span<const ModuleId> Scc, bool IsFinalPass);
            bool rebindModuleSccImports(std::span<const ModuleId> Scc, bool IsFinalPass);

        private:
            bool bindImport(const ResolvedImport& Import, bool AllowDefer, bool SuppressMissingForSpeculation = false);
            SemaSession& Session;
            ModulePathResolver& PathResolver;
            std::unordered_map<std::uint32_t, std::vector<ResolvedImport>> ResolvedImports;
            std::vector<ResolvedImport> PendingSameSccImports;
    };
} // namespace ink::sema

#endif
