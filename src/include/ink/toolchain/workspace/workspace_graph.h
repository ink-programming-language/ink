#ifndef INK_TOOLCHAIN_WORKSPACE_WORKSPACE_GRAPH_H
#define INK_TOOLCHAIN_WORKSPACE_WORKSPACE_GRAPH_H

#include "ink/core/diagnostic/diagnostic.h"
#include "ink/toolchain/driver/arguments.h"

#include <cstdint>
#include <expected>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace ink::toolchain::workspace
{
    struct PackageSourceFile
    {
            std::filesystem::path PhysicalPath;
            std::string CanonicalModulePath;
            bool IsDirectoryMod = false;
            std::optional<std::string> InMemoryContent;
    };

    struct PackageFileGrant
    {
            bool AllowComptimeAbsIo = false;
            bool AllowComptimeOutsideIo = false;
    };

    struct PackageSourceNode
    {
            std::uint32_t NodeIndex = 0;
            std::string PackageName;
            std::string PackageSemVer = "0.1.0";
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
            std::string PackageSemVer = "0.1.0";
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
} // namespace ink::toolchain::workspace

#endif
