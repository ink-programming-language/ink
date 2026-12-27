#include "ink/toolchain/workspace/workspace_graph.h"

#include "ink/core/diagnostic/diagnostic_builder.h"
#include "ink/core/support/graph_scc.h"
#include "ink/core/support/macro_utils.h"

#include <algorithm>
#include <unordered_set>

namespace ink::toolchain::workspace
{
    std::optional<std::uint32_t> WorkspaceCheckGraph::findNode(std::string_view PackageName) const noexcept
    {
        const auto It = NameToNode.find(std::string(PackageName));
        INK_RETURN_IF(It == NameToNode.end(), std::nullopt);
        return It->second;
    }

    std::vector<std::uint32_t> WorkspaceCheckGraph::transitiveClosure(std::uint32_t NodeIndex) const
    {
        std::vector<std::uint32_t> Order;
        INK_RETURN_IF(NodeIndex >= Nodes.size(), Order);
        std::vector<bool> Visited(Nodes.size(), false);
        const auto Visit = [&](const auto& Self, std::uint32_t Cur) -> void
        {
            for (const std::uint32_t Dep : Nodes[Cur].DirectDepIndices)
            {
                if (Dep < Nodes.size() && !Visited[Dep])
                {
                    Visited[Dep] = true;
                    Self(Self, Dep);
                    Order.push_back(Dep);
                }
            }
        };
        Visit(Visit, NodeIndex);
        return Order;
    }

    std::expected<WorkspaceCheckGraph, core::Diagnostic> WorkspaceModelBuilder::buildGraph(std::span<const PackageSpecInput> Specs, std::unordered_map<std::string, PackageFileGrant> BuildFileAccess)
    {
        WorkspaceCheckGraph Graph;
        Graph.BuildFileAccess = std::move(BuildFileAccess);
        Graph.Nodes.reserve(Specs.size());

        // Validate unique non-empty package names and populate node table.
        for (std::size_t I = 0U; I < Specs.size(); ++I)
        {
            const auto& Spec = Specs[I];
            INK_RETURN_UNEXPECTED_IF(Spec.PackageName.empty(), core::makeDiagnostic<core::DiagnosticKind::WorkspaceManifestParseFailed>(core::SourceRange{}, "", "package name cannot be empty"));
            INK_RETURN_UNEXPECTED_IF(Graph.NameToNode.contains(Spec.PackageName), core::makeDiagnostic<core::DiagnosticKind::WorkspaceDuplicatePackageName>(core::SourceRange{}, Spec.PackageName, "duplicate package entry in workspace graph"));

            PackageSourceNode Node;
            Node.NodeIndex = static_cast<std::uint32_t>(I);
            Node.PackageName = Spec.PackageName;
            Node.PackageSemVer = Spec.PackageSemVer;
            Node.PackageRootDir = Spec.PackageRootDir;
            Node.BootstrapMode = Spec.BootstrapMode;
            Node.IsExecutableRoot = Spec.IsExecutableRoot;
            Node.IsUnitTestBuild = Spec.IsUnitTestBuild;
            Node.SourceFiles = Spec.SourceFiles;
            Node.ComptimeFileRequest = Spec.ComptimeFileRequest;
            Node.PackageResourceRoots = Spec.PackageResourceRoots;
            Graph.NameToNode.emplace(Node.PackageName, Node.NodeIndex);
            Graph.Nodes.push_back(std::move(Node));
        }

        // Resolve direct dependency indices and build Dep -> Consumer adjacency for topological ordering.
        const std::size_t Count = Graph.Nodes.size();
        std::vector<std::vector<std::size_t>> Adj(Count);
        for (std::size_t I = 0U; I < Count; ++I)
        {
            std::unordered_set<std::uint32_t> SeenDeps;
            for (const std::string& DepName : Specs[I].DirectDependencyNames)
            {
                const auto DepIt = Graph.NameToNode.find(DepName);
                INK_RETURN_UNEXPECTED_IF(DepIt == Graph.NameToNode.end(), core::makeDiagnostic<core::DiagnosticKind::WorkspaceDependencyResolutionFailed>(core::SourceRange{}, DepName, "dependency package not found in workspace graph"));
                const std::uint32_t DepIdx = DepIt->second;
                if (DepIdx == static_cast<std::uint32_t>(I))
                {
                    return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::WorkspacePackageCycle>(core::SourceRange{}, Graph.Nodes[I].PackageName + " -> " + Graph.Nodes[I].PackageName));
                }
                if (SeenDeps.insert(DepIdx).second)
                {
                    Graph.Nodes[I].DirectDepIndices.push_back(DepIdx);
                    Adj[DepIdx].push_back(I);
                }
            }
        }

        const core::CondensationGraph Condensation = core::computeCondensationGraph(Count, Adj);
        for (const auto& Comp : Condensation.Components)
        {
            if (Comp.size() > 1U)
            {
                std::string CycleDesc;
                for (std::size_t J = 0U; J < Comp.size(); ++J)
                {
                    if (J > 0U)
                    {
                        CycleDesc.append(" -> ");
                    }
                    CycleDesc.append(Graph.Nodes[Comp[J]].PackageName);
                }
                CycleDesc.append(" -> ");
                CycleDesc.append(Graph.Nodes[Comp.front()].PackageName);
                return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::WorkspacePackageCycle>(core::SourceRange{}, CycleDesc));
            }
        }

        const std::vector<std::size_t> Order = core::topologicalOrderCondensation(Condensation, [&](std::size_t Left, std::size_t Right)
                                                                                  {
                                                                                      return Graph.Nodes[Condensation.Components[Left].front()].PackageName < Graph.Nodes[Condensation.Components[Right].front()].PackageName;
                                                                                  });
        Graph.TopologicalOrder.reserve(Order.size());
        for (const std::size_t Cid : Order)
        {
            Graph.TopologicalOrder.push_back(static_cast<std::uint32_t>(Condensation.Components[Cid].front()));
        }
        return Graph;
    }
} // namespace ink::toolchain::workspace
