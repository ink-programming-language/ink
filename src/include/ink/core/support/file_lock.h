#ifndef INK_CORE_SUPPORT_FILE_LOCK_H
#define INK_CORE_SUPPORT_FILE_LOCK_H

#include "ink/core/config.h"

#include <expected>
#include <filesystem>
#include <optional>
#include <system_error>

namespace ink::core
{
    // RAII exclusive cross-process file lock (Win32 LockFileEx / POSIX flock with EINTR retry).
    class ScopedFileLock final
    {
        public:
            ScopedFileLock() noexcept = default;
            ~ScopedFileLock();

            ScopedFileLock(const ScopedFileLock&) = delete;
            ScopedFileLock& operator=(const ScopedFileLock&) = delete;

            ScopedFileLock(ScopedFileLock&& Other) noexcept;
            ScopedFileLock& operator=(ScopedFileLock&& Other) noexcept;

            static std::expected<ScopedFileLock, std::error_code> acquireExclusive(const std::filesystem::path& LockPath);
            static std::expected<std::optional<ScopedFileLock>, std::error_code> tryAcquireExclusive(const std::filesystem::path& LockPath, bool CreateIfMissing = true);

            bool isLocked() const noexcept;
            void release() noexcept;

        private:
            static std::expected<std::optional<ScopedFileLock>, std::error_code> acquireImpl(const std::filesystem::path& LockPath, bool Blocking, bool CreateIfMissing);
#if INK_PLATFORM_WINDOWS
            void* Handle = nullptr;
#else
            int Fd = -1;
#endif
    };
} // namespace ink::core

#endif
