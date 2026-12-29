#include "ink/toolchain/workspace/workspace_graph.h"

#include "ink/core/diagnostic/diagnostic_builder.h"
#include "ink/core/support/expected.h"
#include "ink/core/support/graph_scc.h"
#include "ink/core/support/macro_utils.h"
#include "ink/toolchain/driver/driver_options.h"

#include <algorithm>
#include <unordered_set>

namespace ink::toolchain::workspace
{
    namespace
    {
        template <typename NodeVector>
        std::vector<std::uint32_t> computeTransitiveClosure(const NodeVector& Nodes, std::uint32_t NodeIndex)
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
    } // namespace

    std::optional<std::uint32_t> WorkspaceCheckGraph::findNode(std::string_view PackageName) const noexcept
    {
        const auto It = NameToNode.find(std::string(PackageName));
        INK_RETURN_IF(It == NameToNode.end(), std::nullopt);
        return It->second;
    }

    std::vector<std::uint32_t> WorkspaceCheckGraph::transitiveClosure(std::uint32_t NodeIndex) const
    {
        return computeTransitiveClosure(Nodes, NodeIndex);
    }

    std::optional<std::uint32_t> WorkspaceGraph::findNode(std::string_view PackageName) const noexcept
    {
        const auto It = NameToNode.find(std::string(PackageName));
        INK_RETURN_IF(It == NameToNode.end(), std::nullopt);
        return It->second;
    }

    std::vector<std::uint32_t> WorkspaceGraph::transitiveClosure(std::uint32_t NodeIndex) const
    {
        return computeTransitiveClosure(Nodes, NodeIndex);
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

    void registerWorkspacePlanOptions(cli::OptionParser& Parser, BuildPlanOptions& Plan, WorkspacePlanParseState& State, WorkspacePlanRegisterOptions Options)
    {
        if (Options.IncludePackageSelection)
        {
            Parser.repeatableString("-p,--package", "<PKG>", Plan.SelectedPackages, "Select workspace package");
            Parser.flag("--workspace", Plan.AllWorkspaceMembers, "Select all workspace members");
        }
        Parser.optionalString("--manifest-path", "<PATH>", Plan.ExplicitManifestPath, "Explicit path to ink.toml");
        if (Options.IncludeTargetDir)
        {
            Parser.string("--target-dir", "<DIR>", Plan.TargetDir, "Override build artifact directory");
        }
        Parser.string("--sysroot", "<DIR>", Plan.ExplicitSysroot, "Explicit Ink sysroot directory");
        if (Options.IncludeNativeToolchain)
        {
            Parser.optionalString("--native-toolchain", "<PATH>", Plan.NativeToolchainPath, "Explicit native toolchain configuration");
        }
        if (Options.IncludeLinker)
        {
            Parser.string("--linker", "<lld|system|PATH>", Plan.LinkerChoice, "Native linker selection");
        }
        if (Options.IncludeProfile)
        {
            Parser.flag("--release", [&Plan, &State]() -> std::expected<void, core::Diagnostic>
                        {
                            if (State.HasExplicitProfileFlag && Plan.ProfileName != "release")
                            {
                                return std::unexpected(cli::invalidOption("--release", "conflicts with --profile " + Plan.ProfileName));
                            }
                            State.HasReleaseFlag = true;
                            Plan.ProfileName = "release";
                            Plan.HasExplicitProfile = true;
                            return {};
                        },
                        "Build with the release profile");
            Parser.value("--profile", "<NAME>", [&Plan, &State](std::string_view Value) -> std::expected<void, core::Diagnostic>
                         {
                             if (State.HasReleaseFlag && Value != "release")
                             {
                                 return std::unexpected(cli::invalidOption("--profile", "conflicts with --release"));
                             }
                             if (State.HasExplicitProfileFlag && Plan.ProfileName != Value)
                             {
                                 return std::unexpected(cli::invalidOption("--profile", "conflicting --profile values"));
                             }
                             State.HasExplicitProfileFlag = true;
                             Plan.ProfileName = std::string(Value);
                             Plan.HasExplicitProfile = true;
                             return {};
                         },
                         "Select named build profile");
        }
        if (Options.IncludeFeatures)
        {
            Parser.commaList("--features", "<LIST>", Plan.ExtraFeatures, "Comma-separated features to enable");
            Parser.flag("--all-features", Plan.AllFeatures, "Enable all package features");
            Parser.flag("--no-default-features", Plan.NoDefaultFeatures, "Disable default features");
        }
        if (Options.IncludeBuildControls)
        {
            Parser.uint32("-j,--jobs", "<N>", Plan.ParallelJobs, "Maximum parallel build jobs");
            Parser.flag("--locked", Plan.Locked, "Require ink.lock to remain up to date");
            Parser.flag("--frozen", [&Plan]() -> std::expected<void, core::Diagnostic>
                        {
                            Plan.Frozen = true;
                            Plan.Locked = true;
                            Plan.Offline = true;
                            return {};
                        },
                        "Require --locked and --offline");
            Parser.flag("--offline", Plan.Offline, "Disallow network access");
            Parser.flag("--keep-going", Plan.KeepGoing, "Continue building independent packages after failure");
            Parser.flag("--timings", Plan.Timings, "Report per-package build timings");
            Parser.value("--build-mode", "<debug|release|test>", [&Plan](std::string_view Value) -> std::expected<void, core::Diagnostic>
                         {
                             const auto Parsed = driver::parseDriverBuildMode(Value);
                             if (!Parsed)
                             {
                                 return std::unexpected(cli::invalidOption("--build-mode", "invalid build-mode '" + std::string(Value) + "'"));
                             }
                             Plan.ProfileOptions.BuildModeValue = *Parsed;
                             return {};
                         },
                         "Override build mode");
            Parser.optionalValueFlag("--strip", "[true|false]", [&Plan](std::optional<std::string_view> Value) -> std::expected<void, core::Diagnostic>
                                     {
                                         if (!Value.has_value() || *Value == "true")
                                         {
                                             Plan.ProfileOptions.StripSymbols = true;
                                             return {};
                                         }
                                         if (*Value == "false")
                                         {
                                             Plan.ProfileOptions.StripSymbols = false;
                                             return {};
                                         }
                                         return std::unexpected(cli::invalidOption("--strip", "expected true or false"));
                                     },
                                     "Strip symbols from output artifacts");
            Parser.flag("--no-strip", [&Plan]() -> std::expected<void, core::Diagnostic>
                        {
                            Plan.ProfileOptions.StripSymbols = false;
                            return {};
                        },
                        "Preserve symbols in output artifacts");
        }
        if (Options.IncludeTarget)
        {
            driver::registerTargetSpecOptions(Parser, Plan.TargetSpec, Options.IncludeTargetCpuAndFeatures);
        }
        if (Options.IncludeCodegen)
        {
            driver::CodegenOptionBindings Bindings;
            Bindings.SetOptLevel = [&Plan](codegen::CodeGenOptLevel Level)
            {
                Plan.ProfileOptions.OptLevel = Level;
            };
            Bindings.SetDebugInfo = [&Plan](codegen::DebugInfoLevel Level)
            {
                Plan.ProfileOptions.DebugInfo = Level;
            };
            Bindings.SetRelocModel = [&Plan](codegen::RelocModelKind Model)
            {
                Plan.ProfileOptions.RelocModel = Model;
            };
            Bindings.SetCodeModel = [&Plan](codegen::CodeModelKind Model)
            {
                Plan.ProfileOptions.CodeModel = Model;
            };
            driver::registerCodegenOptions(Parser, std::move(Bindings));
        }
        if (Options.IncludeConfigAndLimits)
        {
            Parser.value("--config", "<KEY=VALUE>", [&Plan](std::string_view Raw) -> std::expected<void, core::Diagnostic>
                         {
                             INK_TRY_ASSIGN(auto Parsed, driver::parseConfigOverride(Raw));
                             Plan.ConfigOverrides.insert_or_assign(std::move(Parsed.Key), std::move(Parsed.Value));
                             return {};
                         },
                         "Override package comptime config value");
            Parser.value("--grant-comptime-abs-io", "<PKG>", [&Plan](std::string_view Value) -> std::expected<void, core::Diagnostic>
                         {
                             if (Value.empty() || Value == "*")
                             {
                                 return std::unexpected(cli::invalidOption("--grant-comptime-abs-io", "wildcard or empty package name is forbidden"));
                             }
                             Plan.FileAccessGrants[std::string(Value)].AllowComptimeAbsIo = true;
                             return {};
                         },
                         "Grant absolute comptime file I/O to package");
            Parser.value("--grant-comptime-outside-io", "<PKG>", [&Plan](std::string_view Value) -> std::expected<void, core::Diagnostic>
                         {
                             if (Value.empty() || Value == "*")
                             {
                                 return std::unexpected(cli::invalidOption("--grant-comptime-outside-io", "wildcard or empty package name is forbidden"));
                             }
                             Plan.FileAccessGrants[std::string(Value)].AllowComptimeOutsideIo = true;
                             return {};
                         },
                         "Grant outside-package comptime file I/O to package");
            Parser.value("--limit,--config-limit", "<KEY=VALUE>", [&Plan](std::string_view Value) -> std::expected<void, core::Diagnostic>
                         {
                             return Plan.LimitOverrides.parseAndAddOverride(Value);
                         },
                         "Override compiler resource limit");
        }
        if (Options.IncludeLintOverrides)
        {
            Parser.value("-A,--allow", "<RULE>", [&Plan](std::string_view Value) -> std::expected<void, core::Diagnostic>
                         {
                             Plan.LintOverrides.push_back({std::string(Value), core::LintOverrideLevel::Allow});
                             return {};
                         },
                         "Allow (suppress) lint rule");
            Parser.value("-W,--warn", "<RULE>", [&Plan](std::string_view Value) -> std::expected<void, core::Diagnostic>
                         {
                             Plan.LintOverrides.push_back({std::string(Value), core::LintOverrideLevel::Warn});
                             return {};
                         },
                         "Warn on lint rule");
            Parser.value("-D,--deny", "<RULE>", [&Plan](std::string_view Value) -> std::expected<void, core::Diagnostic>
                         {
                             Plan.LintOverrides.push_back({std::string(Value), core::LintOverrideLevel::Deny});
                             return {};
                         },
                         "Deny lint rule (error)");
        }
        if (Options.OutBinPackage != nullptr)
        {
            Parser.optionalString("--bin", "<PKG>", *Options.OutBinPackage, "Select binary package to run");
        }
    }
} // namespace ink::toolchain::workspace
