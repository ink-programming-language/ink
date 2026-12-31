#ifndef INK_CORE_SUPPORT_GENERATION_LEASE_H
#define INK_CORE_SUPPORT_GENERATION_LEASE_H

#include "ink/core/diagnostic/diagnostic.h"

#include <expected>
#include <filesystem>
#include <memory>
#include <string_view>

namespace ink::core
{
    // RAII reader lease pinning an immutable target sysroot generation directory against concurrent GC.
    class SysrootGenerationLease final
    {
        public:
            SysrootGenerationLease() = default;
            ~SysrootGenerationLease();

            SysrootGenerationLease(const SysrootGenerationLease&) = delete;
            SysrootGenerationLease& operator=(const SysrootGenerationLease&) = delete;
            SysrootGenerationLease(SysrootGenerationLease&& Other) noexcept;
            SysrootGenerationLease& operator=(SysrootGenerationLease&& Other) noexcept;

            static std::expected<SysrootGenerationLease, Diagnostic> acquireForDirectory(const std::filesystem::path& TargetDir);

            std::string_view generationDir() const noexcept;
            std::string_view generationId() const noexcept;
            bool isActive() const noexcept;
            void release() noexcept;

        private:
            struct State;
            std::unique_ptr<State> Impl;
    };
} // namespace ink::core

#endif
