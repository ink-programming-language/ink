#ifndef INK_TOOLCHAIN_WORKSPACE_SOURCE_DISCOVERY_H
#define INK_TOOLCHAIN_WORKSPACE_SOURCE_DISCOVERY_H

#include "ink/core/diagnostic/diagnostic.h"
#include "ink/toolchain/workspace/manifest.h"

#include <expected>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace ink::toolchain::workspace
{
    struct UiSourceGroup
    {
            std::string PackageName;
            std::string RootDir;
            std::vector<std::string> SourceFiles;

            bool operator==(const UiSourceGroup&) const noexcept = default;
    };

    struct PackageSourceDiscoveryResult
    {
            std::vector<std::string> SourceFiles;
            std::optional<std::string> IntegrationRootDir;
            std::vector<std::string> IntegrationSourceFiles;
            std::optional<std::string> UiRootDir;
            std::vector<std::string> UiSourceFiles;
            std::vector<UiSourceGroup> UiGroups;
    };

    struct PhysicalSourceEntry
    {
            std::string OwnerLabel;
            std::string CanonicalModulePath;
            std::string PhysicalPath;
    };

    class PackageSourceDiscovery final
    {
        public:
            static std::expected<PackageSourceDiscoveryResult, core::Diagnostic> discoverAllForPackage(const PackageManifestSpec& Package, bool IsUnitTestBuild, bool DiscoverIntegration, bool DiscoverUi);
            static std::expected<std::vector<UiSourceGroup>, core::Diagnostic> groupUiSources(std::string_view OwnerPackageName, std::string_view UiRootDir, std::span<const std::string> UiSourceFiles);
            static std::expected<void, core::Diagnostic> verifyCrossPackagePhysicalIdentity(std::span<const PhysicalSourceEntry> Entries);
    };
} // namespace ink::toolchain::workspace

#endif
