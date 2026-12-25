#include "ink/sema/session/session_runtime.h"

#include "ink/sema/query/query_engine.h"
#include "ink/sema/resolve/extend_registry.h"
#include "ink/sema/resolve/hygiene_table.h"
#include "ink/sema/resolve/module_graph.h"
#include "ink/sema/resolve/name_resolver.h"
#include "ink/sema/session/sema_session.h"

#include <utility>

namespace ink::sema
{
    namespace
    {
        class DefaultSemaSessionRuntime final : public SemaSessionRuntime
        {
            public:
                explicit DefaultSemaSessionRuntime(SemaSession& Session)
                    : Hygiene(std::make_unique<HygieneTable>()),
                      Resolver(std::make_unique<NameResolver>(Session)),
                      ModulesGraph(std::make_unique<ModuleGraph>()),
                      Extensions(std::make_unique<ExtendRegistry>(Session)),
                      Queries(std::make_unique<QueryEngine>(Session, Session.diagEmitter()))
                {
                }

                QueryEngine& queryEngine() noexcept override
                {
                    return *Queries;
                }

                const QueryEngine& queryEngine() const noexcept override
                {
                    return *Queries;
                }

                HygieneTable& hygieneTable() noexcept override
                {
                    return *Hygiene;
                }

                const HygieneTable& hygieneTable() const noexcept override
                {
                    return *Hygiene;
                }

                NameResolver& nameResolver() noexcept override
                {
                    return *Resolver;
                }

                const NameResolver& nameResolver() const noexcept override
                {
                    return *Resolver;
                }

                ModuleGraph& moduleGraph() noexcept override
                {
                    return *ModulesGraph;
                }

                const ModuleGraph& moduleGraph() const noexcept override
                {
                    return *ModulesGraph;
                }

                ExtendRegistry& extendRegistry() noexcept override
                {
                    return *Extensions;
                }

                const ExtendRegistry& extendRegistry() const noexcept override
                {
                    return *Extensions;
                }

                void resetQueries() noexcept override
                {
                    Queries.reset();
                }

                std::size_t currentWriteVersion() const noexcept override
                {
                    return Queries != nullptr ? Queries->currentWriteVersion() : 0U;
                }

                std::size_t visibleVersion(const QueryKey& Key) const noexcept override
                {
                    return Queries != nullptr ? Queries->visibleVersion(Key) : 0U;
                }

                bool isActiveOnStack(const QueryKey& Key) const noexcept override
                {
                    return Queries != nullptr && Queries->isActiveOnStack(Key);
                }

                void recordDependency(const QueryKey& Target, core::SourceId UseSource, core::SourceRange UseSpan, bool Complete) override
                {
                    if (Queries != nullptr)
                    {
                        Queries->recordDependency(Target, UseSource, UseSpan, Complete);
                    }
                }

                void registerModuleInGraph(ModuleId Id, std::string PackageName) override
                {
                    ModulesGraph->registerModule(Id, std::move(PackageName));
                }

                std::unique_ptr<SourceModuleProvider> createSourceModule(SemaSession& Session, ModuleId Id, std::string PackageName, std::string CanonicalPath, std::string PhysicalFileKey, bool IsDirectoryMod, core::SourceId Source, const frontend::ast::TranslationUnit* AstRoot) override
                {
                    return std::make_unique<SourceModuleProvider>(Session, Id, std::move(PackageName), std::move(CanonicalPath), std::move(PhysicalFileKey), IsDirectoryMod, Source, AstRoot);
                }

            private:
                std::unique_ptr<HygieneTable> Hygiene;
                std::unique_ptr<NameResolver> Resolver;
                std::unique_ptr<ModuleGraph> ModulesGraph;
                std::unique_ptr<ExtendRegistry> Extensions;
                std::unique_ptr<QueryEngine> Queries;
        };
    } // namespace

    std::unique_ptr<SemaSessionRuntime> createDefaultSemaSessionRuntime(SemaSession& Session)
    {
        return std::make_unique<DefaultSemaSessionRuntime>(Session);
    }
} // namespace ink::sema
