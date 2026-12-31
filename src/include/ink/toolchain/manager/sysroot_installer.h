#ifndef INK_TOOLCHAIN_MANAGER_SYSROOT_INSTALLER_H
#define INK_TOOLCHAIN_MANAGER_SYSROOT_INSTALLER_H

#include "ink/core/diagnostic/diagnostic.h"
#include "ink/core/support/generation_lease.h"
#include "ink/toolchain/manager/toolchain_registry.h"

#include <cstdint>
#include <expected>
#include <filesystem>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace ink::toolchain::manager
{
    // RAII reader lease pinning an immutable installed target sysroot generation directory against concurrent GC.
    class SysrootGenerationLease final
    {
        public:
            SysrootGenerationLease() = default;
            ~SysrootGenerationLease();

            SysrootGenerationLease(const SysrootGenerationLease&) = delete;
            SysrootGenerationLease& operator=(const SysrootGenerationLease&) = delete;
            SysrootGenerationLease(SysrootGenerationLease&& Other) noexcept;
            SysrootGenerationLease& operator=(SysrootGenerationLease&& Other) noexcept;

            static std::expected<SysrootGenerationLease, core::Diagnostic> acquireForDirectory(const std::filesystem::path& TargetDir);
            static std::expected<SysrootGenerationLease, core::Diagnostic> acquire(const ToolchainRegistry& Registry, std::string_view ToolchainName, std::string_view TargetTriple);

            std::string_view generationDir() const noexcept;
            std::string_view generationId() const noexcept;
            bool isActive() const noexcept;
            void release() noexcept;

        private:
            explicit SysrootGenerationLease(core::SysrootGenerationLease Inner) noexcept;

            core::SysrootGenerationLease Inner;
    };

    class SysrootInstaller final
    {
        public:
            explicit SysrootInstaller(ToolchainRegistry& Registry);

            std::expected<void, core::Diagnostic> installTargetSysroot(std::string_view ToolchainName, std::string_view TargetTriple, std::string_view ArchivePathOrDir, std::span<const std::uint8_t, 32> ExpectedSha256);
            std::expected<void, core::Diagnostic> removeTargetSysroot(std::string_view ToolchainName, std::string_view TargetTriple);
            std::expected<std::vector<std::string>, core::Diagnostic> listInstalledTargets(std::string_view ToolchainName) const;
            std::expected<std::size_t, core::Diagnostic> gcUnreferencedGenerations(std::string_view ToolchainName, std::string_view TargetTriple);

        private:
            ToolchainRegistry& Registry;
    };
} // namespace ink::toolchain::manager

#endif
