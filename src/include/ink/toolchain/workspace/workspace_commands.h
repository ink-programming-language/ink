#ifndef INK_TOOLCHAIN_WORKSPACE_WORKSPACE_COMMANDS_H
#define INK_TOOLCHAIN_WORKSPACE_WORKSPACE_COMMANDS_H

#include "ink/core/diagnostic/diagnostic.h"
#include "ink/toolchain/workspace/workspace_graph.h"

#include <cstddef>
#include <expected>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace ink::toolchain::workspace
{
    struct NewPackageOptions
    {
            bool IsInit = false;
            bool IsBin = false;
            bool NoCore = false;
            std::string Vcs = "none";
            std::optional<std::string> ExplicitName;
            std::optional<std::string> TargetDirArg;
            std::string WorkingDirectory;
    };

    struct NewPackageResult
    {
            std::string PackageName;
            std::string Directory;
            bool IsBin = false;
    };

    std::expected<NewPackageResult, core::Diagnostic> createPackageScaffold(const NewPackageOptions& Options);

    struct DepTreeOptions
    {
            bool Duplicates = false;
            std::optional<std::string> InvertPackage;
            std::optional<std::size_t> MaxDepth;
            bool JsonFormat = false;
    };

    std::expected<std::string, core::Diagnostic> formatDependencyTree(const WorkspaceGraph& Graph, const DepTreeOptions& Options);

    struct ManifestDepEditOptions
    {
            bool IsRemove = false;
            bool IsDev = false;
            bool DryRun = false;
            std::string PackageName;
            std::optional<std::string> LocalPath;
            std::optional<std::string> GitUrl;
            std::optional<std::string> GitRev;
            std::optional<std::string> MetaPath;
            std::optional<std::string> IndexPath;
            std::optional<std::string> VersionReq;
            bool Sysroot = false;
            bool NoDefaultFeatures = false;
            std::vector<std::string> Features;
            std::optional<std::string> ExplicitManifestPath;
            std::string WorkingDirectory;
            std::optional<std::filesystem::path> ExecutablePath;
    };

    struct ManifestDepEditResult
    {
            std::string ManifestPath;
            bool DryRun = false;
    };

    std::expected<ManifestDepEditResult, core::Diagnostic> editManifestDependency(const ManifestDepEditOptions& Options);

    struct VendorOptions
    {
            std::string VendorDir = "vendor";
            bool NoDelete = false;
    };

    struct VendorResult
    {
            std::size_t PackageCount = 0U;
            std::string OutputDir;
    };

    std::expected<VendorResult, core::Diagnostic> vendorWorkspacePackages(const WorkspaceGraph& Graph, const VendorOptions& Options);

    std::expected<std::string, core::Diagnostic> resolveWorkspaceTargetDir(const std::optional<std::string>& TargetDirOverride, const std::optional<std::string>& ManifestOverride, std::string_view WorkingDirectory, const std::optional<std::string>& ResolvedWorkspaceRoot = std::nullopt);

    std::expected<std::vector<std::string>, core::Diagnostic> collectWorkspaceFormatFiles(std::string_view WorkingDirectory, std::span<const std::string> SelectedPackages);
} // namespace ink::toolchain::workspace

#endif
