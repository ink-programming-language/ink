#ifndef INK_TOOLCHAIN_MANAGER_TOOLCHAIN_REGISTRY_H
#define INK_TOOLCHAIN_MANAGER_TOOLCHAIN_REGISTRY_H

#include "ink/core/diagnostic/diagnostic.h"
#include "ink/core/support/version.h"

#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace ink::toolchain::manager
{
    struct InstalledToolchain
    {
            std::string Name;
            core::Version InkVersion = core::Version(0U, 1U, 0U);
            std::string HostTriple;
            std::string InstallDir;
            std::vector<std::string> InstalledTargetTriples;
            std::vector<std::string> InstalledComponents;
    };

    struct ToolchainSelection
    {
            std::string ActiveToolchainName;
            std::string Reason; // "env:INK_TOOLCHAIN" | "override:<dir>" | "default"
            std::string BinDir;
    };

    class ToolchainRegistry final
    {
        public:
            explicit ToolchainRegistry(std::string InkHomeDir);

            static std::string defaultInkHomeDir();
            static std::string hostDefaultTriple();

            std::string_view inkHomeDir() const noexcept;
            std::string toolchainInstallDir(std::string_view ToolchainName) const;

            std::expected<std::vector<InstalledToolchain>, core::Diagnostic> listInstalled() const;
            std::expected<ToolchainSelection, core::Diagnostic> resolveActiveToolchain(std::string_view WorkingDir, std::optional<std::string_view> EnvInkToolchainOverride = std::nullopt) const;
            std::expected<std::string, core::Diagnostic> resolveToolBinary(std::string_view WorkingDir, std::string_view ToolName, std::optional<std::string_view> EnvInkToolchainOverride = std::nullopt) const;

            std::expected<void, core::Diagnostic> setDefault(std::string_view ToolchainName);
            std::expected<std::optional<std::string>, core::Diagnostic> getDefault() const;
            std::expected<void, core::Diagnostic> setDirectoryOverride(std::string_view Directory, std::string_view ToolchainName);
            std::expected<void, core::Diagnostic> removeDirectoryOverride(std::string_view Directory);
            std::expected<std::vector<std::pair<std::string, std::string>>, core::Diagnostic> listDirectoryOverrides() const;

            std::expected<void, core::Diagnostic> installToolchainFromDir(std::string_view ToolchainName, std::string_view SourceDir, std::optional<std::span<const std::uint8_t, 32>> ExpectedManifestSha256 = std::nullopt, std::string_view Profile = "default");
            std::expected<void, core::Diagnostic> uninstallToolchain(std::string_view ToolchainName);

            std::expected<void, core::Diagnostic> addComponent(std::string_view ToolchainName, std::string_view ComponentName, std::optional<std::string_view> SourceBinaryPath = std::nullopt);
            std::expected<void, core::Diagnostic> removeComponent(std::string_view ToolchainName, std::string_view ComponentName);
            std::expected<std::vector<std::string>, core::Diagnostic> listComponents(std::string_view ToolchainName) const;

        private:
            std::string InkHomeDir;
    };
} // namespace ink::toolchain::manager

#endif
