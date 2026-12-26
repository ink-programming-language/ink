#include "ink/sema/query/query_engine.h"
#include "ink/sema/resolve/extend_registry.h"
#include "ink/sema/resolve/hygiene_table.h"
#include "ink/sema/resolve/module_graph.h"
#include "ink/sema/resolve/name_resolver.h"
#include "ink/sema/session/sema_session.h"

#include <utility>

namespace ink::sema
{
    struct SemaSession::RuntimeState
    {
            explicit RuntimeState(SemaSession& Session)
                : Hygiene(std::make_unique<HygieneTable>()),
                  Resolver(std::make_unique<NameResolver>(Session)),
                  ModulesGraph(std::make_unique<ModuleGraph>()),
                  Extensions(std::make_unique<ExtendRegistry>(Session)),
                  Queries(std::make_unique<QueryEngine>(Session, Session.diagEmitter()))
            {
            }

            std::unique_ptr<HygieneTable> Hygiene;
            std::unique_ptr<NameResolver> Resolver;
            std::unique_ptr<ModuleGraph> ModulesGraph;
            std::unique_ptr<ExtendRegistry> Extensions;
            std::unique_ptr<QueryEngine> Queries;
    };

    void SemaSession::RuntimeDeleter::operator()(RuntimeState* State) const noexcept
    {
        delete State;
    }

    std::unique_ptr<SemaSession::RuntimeState, SemaSession::RuntimeDeleter> SemaSession::createRuntime()
    {
        return std::unique_ptr<RuntimeState, RuntimeDeleter>(new RuntimeState(*this));
    }

    void SemaSession::resetRuntimeQueries() noexcept
    {
        if (Runtime != nullptr)
        {
            Runtime->Queries.reset();
        }
    }

    QueryEngine& SemaSession::queryEngine() noexcept
    {
        return *Runtime->Queries;
    }

    const QueryEngine& SemaSession::queryEngine() const noexcept
    {
        return *Runtime->Queries;
    }

    HygieneTable& SemaSession::hygieneTable() noexcept
    {
        return *Runtime->Hygiene;
    }

    const HygieneTable& SemaSession::hygieneTable() const noexcept
    {
        return *Runtime->Hygiene;
    }

    NameResolver& SemaSession::nameResolver() noexcept
    {
        return *Runtime->Resolver;
    }

    const NameResolver& SemaSession::nameResolver() const noexcept
    {
        return *Runtime->Resolver;
    }

    ModuleGraph& SemaSession::moduleGraph() noexcept
    {
        return *Runtime->ModulesGraph;
    }

    const ModuleGraph& SemaSession::moduleGraph() const noexcept
    {
        return *Runtime->ModulesGraph;
    }

    ExtendRegistry& SemaSession::extendRegistry() noexcept
    {
        return *Runtime->Extensions;
    }

    const ExtendRegistry& SemaSession::extendRegistry() const noexcept
    {
        return *Runtime->Extensions;
    }

    std::size_t SemaSession::runtimeCurrentWriteVersion() const noexcept
    {
        return Runtime != nullptr && Runtime->Queries != nullptr ? Runtime->Queries->currentWriteVersion() : 0U;
    }

    std::size_t SemaSession::runtimeVisibleVersion(const QueryKey& Key) const noexcept
    {
        return Runtime != nullptr && Runtime->Queries != nullptr ? Runtime->Queries->visibleVersion(Key) : 0U;
    }

    bool SemaSession::runtimeIsActiveOnStack(const QueryKey& Key) const noexcept
    {
        return Runtime != nullptr && Runtime->Queries != nullptr && Runtime->Queries->isActiveOnStack(Key);
    }

    void SemaSession::runtimeRecordDependency(const QueryKey& TargetKey, core::SourceId UseSource, core::SourceRange UseSpan, bool Complete) const
    {
        if (Runtime != nullptr && Runtime->Queries != nullptr)
        {
            Runtime->Queries->recordDependency(TargetKey, UseSource, UseSpan, Complete);
        }
    }

    void SemaSession::runtimeRegisterModuleInGraph(ModuleId Id, std::string PackageName)
    {
        Runtime->ModulesGraph->registerModule(Id, std::move(PackageName));
    }

    std::unique_ptr<SourceModuleProvider> SemaSession::runtimeCreateSourceModule(ModuleId Id, std::string PackageName, std::string CanonicalPath, std::string PhysicalFileKey, bool IsDirectoryMod, core::SourceId Source, const frontend::ast::TranslationUnit* AstRoot)
    {
        return std::make_unique<SourceModuleProvider>(*this, Id, std::move(PackageName), std::move(CanonicalPath), std::move(PhysicalFileKey), IsDirectoryMod, Source, AstRoot);
    }
} // namespace ink::sema
