#ifndef INK_SEMA_SESSION_SESSION_RUNTIME_H
#define INK_SEMA_SESSION_SESSION_RUNTIME_H

#include "ink/core/source/source_id.h"
#include "ink/core/source/source_range.h"
#include "ink/frontend/ast/ast_decl.h"
#include "ink/sema/session/module_interface.h"
#include "ink/sema/session/query_key.h"
#include "ink/sema/session/sema_ids.h"

#include <cstddef>
#include <memory>
#include <string>
#include <string_view>

namespace ink::sema
{
    class SemaSession;
    class QueryEngine;
    class HygieneTable;
    class NameResolver;
    class ModuleGraph;
    class ExtendRegistry;

    // Inversion-of-control bridge so sema/session owns its higher-layer services without reverse #includes.
    class SemaSessionRuntime
    {
        public:
            virtual ~SemaSessionRuntime() = default;

            virtual QueryEngine& queryEngine() noexcept = 0;
            virtual const QueryEngine& queryEngine() const noexcept = 0;
            virtual HygieneTable& hygieneTable() noexcept = 0;
            virtual const HygieneTable& hygieneTable() const noexcept = 0;
            virtual NameResolver& nameResolver() noexcept = 0;
            virtual const NameResolver& nameResolver() const noexcept = 0;
            virtual ModuleGraph& moduleGraph() noexcept = 0;
            virtual const ModuleGraph& moduleGraph() const noexcept = 0;
            virtual ExtendRegistry& extendRegistry() noexcept = 0;
            virtual const ExtendRegistry& extendRegistry() const noexcept = 0;

            virtual void resetQueries() noexcept = 0;
            virtual std::size_t currentWriteVersion() const noexcept = 0;
            virtual std::size_t visibleVersion(const QueryKey& Key) const noexcept = 0;
            virtual bool isActiveOnStack(const QueryKey& Key) const noexcept = 0;
            virtual void recordDependency(const QueryKey& Target, core::SourceId UseSource, core::SourceRange UseSpan, bool Complete) = 0;
            virtual void registerModuleInGraph(ModuleId Id, std::string PackageName) = 0;
            virtual std::unique_ptr<SourceModuleProvider> createSourceModule(SemaSession& Session, ModuleId Id, std::string PackageName, std::string CanonicalPath, std::string PhysicalFileKey, bool IsDirectoryMod, core::SourceId Source, const frontend::ast::TranslationUnit* AstRoot) = 0;
    };

    std::unique_ptr<SemaSessionRuntime> createDefaultSemaSessionRuntime(SemaSession& Session);
} // namespace ink::sema

#endif
