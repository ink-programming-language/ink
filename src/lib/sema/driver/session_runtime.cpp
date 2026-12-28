#include "ink/sema/comptime/sandbox_file_reader.h"
#include "ink/sema/diagnostics/sema_diag_emitter.h"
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
                : Hygiene(),
                  Resolver(Session),
                  ModulesGraph(),
                  Extensions(Session),
                  FileReader(Session),
                  Queries(std::make_unique<QueryEngine>(Session, Session.diagEmitter()))
            {
            }

            HygieneTable Hygiene;
            NameResolver Resolver;
            ModuleGraph ModulesGraph;
            ExtendRegistry Extensions;
            SandboxFileReader FileReader;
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

    void SemaSession::runtimeInvalidateSubgraph(const QueryKey& Root)
    {
        if (diagEmitter().currentCandidate() == nullptr)
        {
            queryEngine().invalidateSubgraph(Root);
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
        return Runtime->Hygiene;
    }

    const HygieneTable& SemaSession::hygieneTable() const noexcept
    {
        return Runtime->Hygiene;
    }

    SemaSession::HygieneIdentity SemaSession::hygieneIdentity(HygieneId Id) const
    {
        const auto& Entry = hygieneTable().get(Id);
        return {Entry.OriginModule, Entry.IsCallSite, Entry.LastExpansionMark, hygieneTable().marksOf(Id)};
    }

    NameResolver& SemaSession::nameResolver() noexcept
    {
        return Runtime->Resolver;
    }

    const NameResolver& SemaSession::nameResolver() const noexcept
    {
        return Runtime->Resolver;
    }

    ModuleGraph& SemaSession::moduleGraph() noexcept
    {
        return Runtime->ModulesGraph;
    }

    const ModuleGraph& SemaSession::moduleGraph() const noexcept
    {
        return Runtime->ModulesGraph;
    }

    ExtendRegistry& SemaSession::extendRegistry() noexcept
    {
        return Runtime->Extensions;
    }

    const ExtendRegistry& SemaSession::extendRegistry() const noexcept
    {
        return Runtime->Extensions;
    }

    bool QueryEngine::fileReadUnchanged(FileReadRef Read)
    {
        return Session.sandboxFileReader().dependencyUnchanged(Read.ConsumingModule, Read.Index);
    }

    SandboxFileReader& SemaSession::sandboxFileReader() noexcept
    {
        return Runtime->FileReader;
    }

    const SandboxFileReader& SemaSession::sandboxFileReader() const noexcept
    {
        return Runtime->FileReader;
    }

    std::size_t SemaSession::runtimeCurrentWriteVersion() const noexcept
    {
        return MetadataHydrationDepth > 0U ? 0U : (Runtime != nullptr && Runtime->Queries != nullptr ? Runtime->Queries->currentWriteVersion() : 0U);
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
        Runtime->ModulesGraph.registerModule(Id, std::move(PackageName));
    }

    std::unique_ptr<SourceModuleProvider> SemaSession::runtimeCreateSourceModule(ModuleId Id, std::string PackageName, std::string CanonicalPath, std::string PhysicalFileKey, bool IsDirectoryMod, core::SourceId Source, const frontend::ast::TranslationUnit* AstRoot)
    {
        return std::make_unique<SourceModuleProvider>(*this, Id, std::move(PackageName), std::move(CanonicalPath), std::move(PhysicalFileKey), IsDirectoryMod, Source, AstRoot);
    }
} // namespace ink::sema
