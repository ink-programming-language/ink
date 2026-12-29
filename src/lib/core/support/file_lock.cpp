#include "ink/core/support/file_lock.h"

#include "ink/core/support/expected.h"
#include "ink/core/support/macro_utils.h"

#include <utility>

#if INK_PLATFORM_WINDOWS
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <cerrno>
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>
#endif

namespace ink::core
{
    namespace fs = std::filesystem;

    ScopedFileLock::~ScopedFileLock()
    {
        release();
    }

    ScopedFileLock::ScopedFileLock(ScopedFileLock&& Other) noexcept
#if INK_PLATFORM_WINDOWS
        : Handle(std::exchange(Other.Handle, nullptr))
#else
        : Fd(std::exchange(Other.Fd, -1))
#endif
    {
    }

    ScopedFileLock& ScopedFileLock::operator=(ScopedFileLock&& Other) noexcept
    {
        if (this != &Other)
        {
            release();
#if INK_PLATFORM_WINDOWS
            Handle = std::exchange(Other.Handle, nullptr);
#else
            Fd = std::exchange(Other.Fd, -1);
#endif
        }
        return *this;
    }

    bool ScopedFileLock::isLocked() const noexcept
    {
#if INK_PLATFORM_WINDOWS
        return Handle != nullptr;
#else
        return Fd >= 0;
#endif
    }

    void ScopedFileLock::release() noexcept
    {
#if INK_PLATFORM_WINDOWS
        if (Handle != nullptr)
        {
            OVERLAPPED Ov{};
            UnlockFileEx(Handle, 0U, 1U, 0U, &Ov);
            CloseHandle(Handle);
            Handle = nullptr;
        }
#else
        if (Fd >= 0)
        {
            ::flock(Fd, LOCK_UN);
            ::close(Fd);
            Fd = -1;
        }
#endif
    }

    std::expected<ScopedFileLock, std::error_code> ScopedFileLock::acquireExclusive(const fs::path& LockPath)
    {
        std::error_code Ec;
        if (LockPath.has_parent_path())
        {
            fs::create_directories(LockPath.parent_path(), Ec);
            INK_RETURN_UNEXPECTED_IF(Ec, Ec);
        }
        ScopedFileLock Lock;
#if INK_PLATFORM_WINDOWS
        HANDLE RawHandle = CreateFileW(LockPath.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (RawHandle == INVALID_HANDLE_VALUE)
        {
            return std::unexpected(std::error_code(static_cast<int>(GetLastError()), std::system_category()));
        }
        OVERLAPPED Ov{};
        if (!LockFileEx(RawHandle, LOCKFILE_EXCLUSIVE_LOCK, 0U, 1U, 0U, &Ov))
        {
            const DWORD Err = GetLastError();
            CloseHandle(RawHandle);
            return std::unexpected(std::error_code(static_cast<int>(Err), std::system_category()));
        }
        Lock.Handle = RawHandle;
#else
        const int RawFd = ::open(LockPath.c_str(), O_CREAT | O_RDWR | O_CLOEXEC, 0666);
        if (RawFd < 0)
        {
            return std::unexpected(std::error_code(errno, std::generic_category()));
        }
        while (::flock(RawFd, LOCK_EX) != 0)
        {
            if (errno == EINTR)
            {
                continue;
            }
            const int Saved = errno;
            ::close(RawFd);
            return std::unexpected(std::error_code(Saved, std::generic_category()));
        }
        Lock.Fd = RawFd;
#endif
        return Lock;
    }

    std::expected<std::optional<ScopedFileLock>, std::error_code> ScopedFileLock::tryAcquireExclusive(const fs::path& LockPath, bool CreateIfMissing)
    {
        if (CreateIfMissing && LockPath.has_parent_path())
        {
            std::error_code Ec;
            fs::create_directories(LockPath.parent_path(), Ec);
            INK_RETURN_UNEXPECTED_IF(Ec, Ec);
        }
        ScopedFileLock Lock;
#if INK_PLATFORM_WINDOWS
        const DWORD Disposition = CreateIfMissing ? OPEN_ALWAYS : OPEN_EXISTING;
        HANDLE RawHandle = CreateFileW(LockPath.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, Disposition, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (RawHandle == INVALID_HANDLE_VALUE)
        {
            const DWORD Err = GetLastError();
            if (!CreateIfMissing && (Err == ERROR_FILE_NOT_FOUND || Err == ERROR_PATH_NOT_FOUND))
            {
                return std::unexpected(std::make_error_code(std::errc::no_such_file_or_directory));
            }
            return std::unexpected(std::error_code(static_cast<int>(Err), std::system_category()));
        }
        OVERLAPPED Ov{};
        if (!LockFileEx(RawHandle, LOCKFILE_EXCLUSIVE_LOCK | LOCKFILE_FAIL_IMMEDIATELY, 0U, 1U, 0U, &Ov))
        {
            const DWORD Err = GetLastError();
            CloseHandle(RawHandle);
            if (Err == ERROR_LOCK_VIOLATION || Err == ERROR_IO_PENDING)
            {
                return std::optional<ScopedFileLock>{};
            }
            return std::unexpected(std::error_code(static_cast<int>(Err), std::system_category()));
        }
        Lock.Handle = RawHandle;
#else
        const int Flags = O_RDWR | O_CLOEXEC | (CreateIfMissing ? O_CREAT : 0);
        const int RawFd = ::open(LockPath.c_str(), Flags, 0666);
        if (RawFd < 0)
        {
            return std::unexpected(std::error_code(errno, std::generic_category()));
        }
        while (::flock(RawFd, LOCK_EX | LOCK_NB) != 0)
        {
            if (errno == EINTR)
            {
                continue;
            }
            const int Saved = errno;
            ::close(RawFd);
            if (Saved == EWOULDBLOCK || Saved == EAGAIN)
            {
                return std::optional<ScopedFileLock>{};
            }
            return std::unexpected(std::error_code(Saved, std::generic_category()));
        }
        Lock.Fd = RawFd;
#endif
        return std::optional<ScopedFileLock>(std::move(Lock));
    }
} // namespace ink::core
