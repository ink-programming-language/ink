#ifndef INK_TOOLCHAIN_WORKSPACE_WORKSPACE_GRAPH_H
#define INK_TOOLCHAIN_WORKSPACE_WORKSPACE_GRAPH_H

#include "ink/core/diagnostic/diagnostic.h"
#include "ink/core/name/module_names.h"
#include "ink/core/diagnostic/lint_overrides.h"
#include "ink/core/support/cancellation.h"
#include "ink/core/support/version.h"
#include "ink/toolchain/cli/option_parser.h"
#include "ink/toolchain/driver/arguments.h"
#include "ink/toolchain/workspace/lockfile.h"
#include "ink/toolchain/workspace/manifest.h"
#include "ink/toolchain/workspace/source_discovery.h"

#include <array>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace ink::toolchain::workspace
{
    // Stage 5 lightweight source-check graph types (retained for WorkspaceChecker and IDE).
    struct PackageSourceFile
    {
            std::filesystem::path PhysicalPath;
            std::string CanonicalModulePath;
            bool IsDirectoryMod = false;
            std::optional<std::string> InMemoryContent;
    };

    struct PackageSourceNode
    {
            std::uint32_t NodeIndex = 0;
            std::string PackageName;
            std::string PackageSemVer = std::string(core::DefaultPackageSemVer);
            std::filesystem::path PackageRootDir;
            driver::DriverBootstrapMode BootstrapMode = driver::DriverBootstrapMode::Normal;
            bool IsExecutableRoot = false;
            bool IsUnitTestBuild = false;
            std::vector<PackageSourceFile> SourceFiles;
            std::vector<std::uint32_t> DirectDepIndices;
            PackageFileGrant ComptimeFileRequest;
            std::unordered_map<std::string, std::string> PackageResourceRoots;
    };

    struct WorkspaceCheckGraph
    {
            std::vector<PackageSourceNode> Nodes;
            std::vector<std::uint32_t> TopologicalOrder;
            std::unordered_map<std::string, std::uint32_t> NameToNode;
            std::unordered_map<std::string, PackageFileGrant> BuildFileAccess;

            std::optional<std::uint32_t> findNode(std::string_view PackageName) const noexcept;
            std::vector<std::uint32_t> transitiveClosure(std::uint32_t NodeIndex) const;
    };

    struct PackageSpecInput
    {
            std::string PackageName;
            std::string PackageSemVer = std::string(core::DefaultPackageSemVer);
            std::filesystem::path PackageRootDir;
            driver::DriverBootstrapMode BootstrapMode = driver::DriverBootstrapMode::Normal;
            bool IsExecutableRoot = false;
            bool IsUnitTestBuild = false;
            std::vector<PackageSourceFile> SourceFiles;
            std::vector<std::string> DirectDependencyNames;
            PackageFileGrant ComptimeFileRequest;
            std::unordered_map<std::string, std::string> PackageResourceRoots;
    };

    class WorkspaceModelBuilder final
    {
        public:
            static std::expected<WorkspaceCheckGraph, core::Diagnostic> buildGraph(std::span<const PackageSpecInput> Specs, std::unordered_map<std::string, PackageFileGrant> BuildFileAccess = {});
    };

    // Stage 7 full workspace graph and resolver types.
    struct PackageNode
    {
            std::uint32_t NodeIndex = 0;
            PackageManifestSpec Manifest;
            PackageOriginKind Origin = PackageOriginKind::LocalPath;
            std::string SourceLocator;
            driver::DriverBootstrapMode BootstrapMode = driver::DriverBootstrapMode::Normal;
            std::vector<std::string> SourceFiles;
            std::optional<std::string> IntegrationRootDir;
            std::vector<std::string> IntegrationSourceFiles;
            std::optional<std::string> UiRootDir;
            std::vector<std::string> UiSourceFiles;
            std::vector<UiSourceGroup> UiGroups;
            bool IsSelectedRoot = false;
            bool IsUnitTestBuild = false;
            std::optional<std::string> PrebuiltInkMetaPath;
            std::optional<std::array<std::uint8_t, 16>> PrebuiltBuildUuid;
            std::vector<std::string> PrebuiltCompanionPaths;
            std::optional<std::string> ExplicitResourceRoot;
            std::vector<std::uint32_t> DirectDepIndices;
            std::unordered_map<std::string, bool> FeatureInputs;
            std::unordered_map<std::string, ConfigValue> EffectiveConfig;
            std::string FingerprintHex;

            bool isPrebuilt() const noexcept
            {
                return PrebuiltInkMetaPath.has_value();
            }
    };

    struct WorkspaceGraph;

    struct TestGraphSpec
    {
            std::string OwnerPackageName;
            TestGraphKind Kind = TestGraphKind::Unit;
            std::shared_ptr<const WorkspaceGraph> Graph;
            std::vector<std::uint32_t> DirectDepIndices;
    };

    struct WorkspaceGraph
    {
            WorkspaceManifestSpec RootSpec;
            LockfileDocument Lockfile;
            LockfileBaseline Baseline;
            std::vector<PackageNode> Nodes;
            std::vector<std::uint32_t> TopologicalOrder;
            std::unordered_map<std::string, std::uint32_t> NameToNode;
            std::vector<std::uint32_t> SelectedRootIndices;
            std::vector<TestGraphSpec> TestGraphs;
            ProfileSpec EffectiveProfile;
            driver::ResolvedTargetSpec EffectiveTarget;
            std::optional<driver::ResolvedSysroot> Sysroot;
            std::unordered_map<std::string, PackageFileGrant> BuildFileAccess;

            std::optional<std::uint32_t> findNode(std::string_view PackageName) const noexcept;
            std::vector<std::uint32_t> transitiveClosure(std::uint32_t NodeIndex) const;
            const TestGraphSpec* findTestGraph(std::string_view OwnerPackageName, TestGraphKind Kind) const noexcept;
    };

    struct HttpResponse;

    // Optional registry transport callback used when fetching or publishing over remote HTTP(S) registries (Stage 8.5).
    class RegistryTransport
    {
        public:
            virtual ~RegistryTransport() = default;
            virtual std::expected<std::vector<std::uint8_t>, core::Diagnostic> httpGet(std::string_view Url) const = 0;
            virtual std::expected<HttpResponse, core::Diagnostic> httpPut(std::string_view Url, std::span<const std::uint8_t> Body, std::string_view ContentType) const;
            virtual std::expected<HttpResponse, core::Diagnostic> httpPost(std::string_view Url, std::span<const std::uint8_t> Body, std::string_view ContentType) const;
    };

    struct BuildPlanOptions
    {
            std::string ProfileName = "debug";
            bool HasExplicitProfile = false;
            ProfileOverrides ProfileOptions;
            core::CancellationToken Cancel;
            std::string TargetDir;
            driver::TargetSpecInput TargetSpec;
            std::string ExplicitSysroot;
            std::optional<std::string> EnvInkSysroot;
            std::optional<std::filesystem::path> ExecutablePath;
            std::optional<std::string> NativeToolchainPath;
            std::optional<std::string> ExplicitManifestPath;
            std::vector<std::string> SelectedPackages;
            bool AllWorkspaceMembers = false;
            std::vector<std::string> ExtraFeatures;
            std::vector<std::string> RequiredDisabledFeatures;
            bool AllFeatures = false;
            bool NoDefaultFeatures = false;
            std::unordered_map<std::string, ConfigValue> ConfigOverrides;
            driver::ConfigLimitOverrides LimitOverrides;
            core::ConfigEnvironmentSnapshot Environment = core::ConfigEnvironmentSnapshot::captureCurrentEnvironment();
            std::vector<core::LintOverrideEntry> LintOverrides;
            std::vector<std::string> ExtensionLintNames;
            std::unordered_map<std::string, PackageFileGrant> FileAccessGrants;
            std::uint32_t ParallelJobs = 0;
            bool CheckOnly = false;
            bool BuildUnitTests = false;
            bool DiscoverIntegrationTests = false;
            bool BuildDocTests = false;
            bool DiscoverUiTests = false;
            bool Locked = false;
            bool Frozen = false;
            bool Offline = false;
            bool KeepGoing = false;
            bool Timings = false;
            bool WriteLockfile = true;
            std::string LinkerChoice = "lld";
            std::optional<std::string> VendorDir;
            std::string RegistryCacheDir;
            std::unordered_map<std::string, std::string> RegistryUrls;
            const RegistryTransport* RemoteRegistry = nullptr;
            // Optional override used in tests to simulate supported language versions.
            std::optional<std::vector<core::Version>> SupportedLanguageVersionsOverride;
            // Optional list of package names whose locked versions should be refreshed (ink pkg update).
            std::vector<std::string> ForceUpdatePackages;
            bool ForceUpdateAll = false;
            // Optional in-memory manifest text overrides (canonical forward-slash path -> TOML content) committed atomically alongside ink.lock.
            std::unordered_map<std::string, std::string> ManifestContentOverrides;
            // When false, ManifestContentOverrides are used for in-memory resolution/validation only (e.g., --dry-run) and are not written to disk.
            bool CommitManifestOverrides = true;
    };

    class WorkspaceResolver final
    {
        public:
            static std::span<const core::Version> supportedLanguageVersions() noexcept;
            static std::expected<WorkspaceGraph, core::Diagnostic> resolve(std::string_view StartDir, const BuildPlanOptions& Options);
    };

    struct WorkspacePlanParseState
    {
            bool HasReleaseFlag = false;
            bool HasExplicitProfileFlag = false;
    };

    struct WorkspacePlanRegisterOptions
    {
            bool IncludePackageSelection = true;
            bool IncludeProfile = true;
            bool IncludeFeatures = true;
            bool IncludeBuildControls = true;
            bool IncludeTarget = true;
            bool IncludeTargetCpuAndFeatures = true;
            bool IncludeCodegen = true;
            bool IncludeConfigAndLimits = true;
            bool IncludeLintOverrides = true;
            bool IncludeLinker = true;
            bool IncludeTargetDir = true;
            bool IncludeNativeToolchain = true;
            std::optional<std::string>* OutBinPackage = nullptr;
    };

    void registerWorkspacePlanOptions(cli::OptionParser& Parser, BuildPlanOptions& Plan, WorkspacePlanParseState& State, WorkspacePlanRegisterOptions Options = {});
    std::expected<std::string, core::Diagnostic> resolveWorkspaceTargetDir(const std::optional<std::string>& TargetDirOverride, const std::optional<std::string>& ManifestOverride, std::string_view WorkingDirectory, const std::optional<std::string>& ResolvedWorkspaceRoot = std::nullopt);
} // namespace ink::toolchain::workspace

#endif
