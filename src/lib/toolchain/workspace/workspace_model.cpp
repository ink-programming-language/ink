#include "ink/toolchain/workspace/workspace_graph.h"
#include "ink/toolchain/workspace/workspace_path.h"

#include "ink/core/diagnostic/diagnostic_builder.h"
#include "ink/core/support/env.h"
#include "ink/core/support/expected.h"
#include "ink/core/support/graph_scc.h"
#include "ink/core/support/macro_utils.h"
#include "ink/core/support/native_path.h"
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

        auto Sorted = core::topologicalSortAcyclic(Count, Adj, [&](std::size_t Node) -> const auto&
                                                   {
                                                       return Graph.Nodes[Node].DirectDepIndices;
                                                   },
                                                   [&](std::size_t A, std::size_t B)
                                                   {
                                                       return Graph.Nodes[A].PackageName < Graph.Nodes[B].PackageName;
                                                   },
                                                   [&](std::size_t Node) -> std::string_view
                                                   {
                                                       return Graph.Nodes[Node].PackageName;
                                                   });
        if (!Sorted)
        {
            return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::WorkspacePackageCycle>(core::SourceRange{}, Sorted.error()));
        }
        Graph.TopologicalOrder = std::move(*Sorted);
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
            Parser.optionalBoolFlag("--strip", "[true|false]", Plan.ProfileOptions.StripSymbols, "Strip symbols from output artifacts");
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
            driver::registerCodegenOptions(Parser, driver::OptionalCodegenOptionTargets{&Plan.ProfileOptions.OptLevel, &Plan.ProfileOptions.DebugInfo, &Plan.ProfileOptions.RelocModel, &Plan.ProfileOptions.CodeModel, true});
        }
        if (Options.IncludeConfigAndLimits)
        {
            Parser.value("--ink-version", "<X.Y.Z>", [&Plan](std::string_view Value) -> std::expected<void, core::Diagnostic>
                         {
                             if (Value.empty())
                             {
                                 return std::unexpected(cli::invalidOption("--ink-version", "option requires a value"));
                             }
                             Plan.Environment.setRaw(core::ConfigKind::InkVersion, std::string(Value));
                             return {};
                         },
                         "Override preprocessor ink.version");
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
#define INK_CONFIG_LIMIT(Group, Kind, EnvironmentName, SnakeKey, CliFlag, TomlKey, Type, DefaultValue, Minimum)  \
    Parser.value("--" CliFlag, "<N>", [&Plan](std::string_view Value) -> std::expected<void, core::Diagnostic> { \
        if (Value.empty())                                                                                       \
        {                                                                                                        \
            return std::unexpected(cli::invalidOption("--" CliFlag, "option requires a value"));                 \
        }                                                                                                        \
        return Plan.LimitOverrides.set(core::ConfigKind::Kind, std::string(Value));                              \
    },                                                                                                           \
                 "Override " CliFlag " resource limit");
#include "ink/core/config/config.def"
#undef INK_CONFIG_LIMIT
        }
        if (Options.IncludeLintOverrides)
        {
            cli::registerLintOverrideOptions(Parser, Plan.LintOverrides, true);
        }
        if (Options.OutBinPackage != nullptr)
        {
            Parser.optionalString("--bin", "<PKG>", *Options.OutBinPackage, "Select binary package to run");
        }
    }

    std::expected<std::string, core::Diagnostic> resolveWorkspaceTargetDir(const std::optional<std::string>& TargetDirOverride, const std::optional<std::string>& ManifestOverride, std::string_view WorkingDirectory, const std::optional<std::string>& ResolvedWorkspaceRoot)
    {
        if (TargetDirOverride.has_value() && !TargetDirOverride->empty())
        {
            return *TargetDirOverride;
        }
        if (auto EnvDir = core::readEnvUtf8("INK_TARGET_DIR"); EnvDir.has_value())
        {
            return std::move(*EnvDir);
        }
        std::string RootDir;
        if (ResolvedWorkspaceRoot.has_value() && !ResolvedWorkspaceRoot->empty())
        {
            RootDir = *ResolvedWorkspaceRoot;
        }
        else if (ManifestOverride.has_value() && !ManifestOverride->empty())
        {
            RootDir = utf8Path(core::validatedPath(*ManifestOverride).parent_path());
        }
        else
        {
            INK_TRY_ASSIGN(RootDir, ManifestLoader::discoverWorkspaceRoot(WorkingDirectory));
        }
        return utf8Path(core::validatedPath(RootDir) / "target");
    }
} // namespace ink::toolchain::workspace
