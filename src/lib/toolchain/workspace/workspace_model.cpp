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

    std::optional<std::uint32_t> WorkspaceGraph::findNode(std::string_view PackageName) const noexcept
    {
        const auto It = NameToNode.find(std::string(PackageName));
        INK_RETURN_IF(It == NameToNode.end(), std::nullopt);
        return It->second;
    }

    std::vector<std::uint32_t> WorkspaceGraph::transitiveClosure(std::uint32_t NodeIndex) const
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

    const TestGraphSpec* WorkspaceGraph::findTestGraph(std::string_view OwnerPackageName, TestGraphKind Kind) const noexcept
    {
        for (const auto& Spec : TestGraphs)
        {
            if (Spec.OwnerPackageName == OwnerPackageName && Spec.Kind == Kind)
            {
                return &Spec;
            }
        }
        return nullptr;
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
                const auto Less = [&](std::size_t A, std::size_t B)
                {
                    return Graph.Nodes[A].PackageName < Graph.Nodes[B].PackageName;
                };
                const auto Start = *std::min_element(Comp.begin(), Comp.end(), Less);
                const std::unordered_set<std::size_t> Members(Comp.begin(), Comp.end());
                std::vector<std::size_t> Parent(Count, Count);
                std::vector<std::size_t> Queue{Start};
                for (std::size_t Head = 0; Head < Queue.size() && Parent[Start] == Count; ++Head)
                {
                    const auto Node = Queue[Head];
                    auto Next = Graph.Nodes[Node].DirectDepIndices;
                    std::sort(Next.begin(), Next.end(), Less);
                    for (const auto Dep : Next)
                    {
                        if (Members.contains(Dep) && Parent[Dep] == Count)
                        {
                            Parent[Dep] = Node;
                            Queue.push_back(Dep);
                        }
                    }
                }
                std::vector<std::size_t> Path{Start};
                for (auto Node = Parent[Start]; Node != Start; Node = Parent[Node])
                {
                    Path.push_back(Node);
                }
                std::string CycleDesc = Graph.Nodes[Start].PackageName;
                for (auto It = Path.rbegin(); It != Path.rend(); ++It)
                {
                    CycleDesc.append(" -> ").append(Graph.Nodes[*It].PackageName);
                }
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
