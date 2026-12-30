#include "ink/core/support/file_io.h"

#include "ink/core/config.h"
#include "ink/core/support/expected.h"
#include "ink/core/support/macro_utils.h"
#include "ink/core/support/native_path.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>
#include <fstream>

#if INK_PLATFORM_WINDOWS
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#if defined(__APPLE__)
#include <mach-o/dyld.h>
#endif
#include <unistd.h>
#endif

namespace ink::core
{
    namespace fs = std::filesystem;

    namespace
    {
        template <typename Container>
        std::expected<Container, std::error_code> readFileImpl(const fs::path& Path)
        {
            std::error_code Ec;
            const auto Size = fs::file_size(Path, Ec);
            std::ifstream In(Path, std::ios::binary);
            if (!In.is_open())
            {
                return std::unexpected(Ec ? Ec : std::make_error_code(std::errc::no_such_file_or_directory));
            }
            Container Out;
            if (!Ec)
            {
                Out.resize(static_cast<std::size_t>(Size));
                if (Size > 0U)
                {
                    In.read(reinterpret_cast<char*>(Out.data()), static_cast<std::streamsize>(Size));
                    if (!In || static_cast<std::uintmax_t>(In.gcount()) != Size)
                    {
                        return std::unexpected(std::make_error_code(std::errc::io_error));
                    }
                }
                return Out;
            }
            const std::string Raw((std::istreambuf_iterator<char>(In)), std::istreambuf_iterator<char>());
            if (In.bad())
            {
                return std::unexpected(std::make_error_code(std::errc::io_error));
            }
            if constexpr (std::is_same_v<Container, std::string>)
            {
                return Raw;
            }
            else
            {
                Out.assign(reinterpret_cast<const std::uint8_t*>(Raw.data()), reinterpret_cast<const std::uint8_t*>(Raw.data()) + Raw.size());
                return Out;
            }
        }
    } // namespace

    unsigned long currentProcessId() noexcept
    {
#if INK_PLATFORM_WINDOWS
        return static_cast<unsigned long>(GetCurrentProcessId());
#else
        return static_cast<unsigned long>(::getpid());
#endif
    }

    std::optional<fs::path> resolveExecutablePath(std::string_view FallbackArgv0)
    {
#if INK_PLATFORM_WINDOWS
        constexpr std::size_t PathBufferGrowthLimit = 32768U;
        std::wstring Buffer(MAX_PATH, L'\0');
        for (;;)
        {
            const DWORD Written = GetModuleFileNameW(nullptr, Buffer.data(), static_cast<DWORD>(Buffer.size()));
            if (Written == 0U)
            {
                break;
            }
            if (Written < Buffer.size())
            {
                Buffer.resize(Written);
                return fs::path(std::move(Buffer));
            }
            if (Buffer.size() >= PathBufferGrowthLimit)
            {
                break;
            }
            Buffer.resize(Buffer.size() * 2U, L'\0');
        }
#elif defined(__APPLE__)
        std::uint32_t Size = 0U;
        _NSGetExecutablePath(nullptr, &Size);
        if (Size > 0U)
        {
            std::string Buffer(Size, '\0');
            if (_NSGetExecutablePath(Buffer.data(), &Size) == 0)
            {
                return fs::path(Buffer.c_str());
            }
        }
#else
        std::error_code Ec;
        if (auto Exe = fs::read_symlink("/proc/self/exe", Ec); !Ec && !Exe.empty())
        {
            return Exe;
        }
#endif
        if (!FallbackArgv0.empty())
        {
            if (auto Fallback = pathFromUtf8(FallbackArgv0); Fallback)
            {
                return std::move(*Fallback);
            }
        }
        return std::nullopt;
    }

    std::string normalizeForwardSlashes(std::string Text)
    {
        std::replace(Text.begin(), Text.end(), '\\', '/');
        return Text;
    }

    std::expected<std::string, std::error_code> readFileText(const fs::path& Path)
    {
        return readFileImpl<std::string>(Path);
    }

    std::expected<std::vector<std::uint8_t>, std::error_code> readFileBytes(const fs::path& Path)
    {
        return readFileImpl<std::vector<std::uint8_t>>(Path);
    }

    std::expected<void, std::error_code> writeFileBytes(const fs::path& Path, std::span<const std::uint8_t> Data)
    {
        std::error_code Ec;
        if (Path.has_parent_path())
        {
            fs::create_directories(Path.parent_path(), Ec);
            INK_RETURN_UNEXPECTED_IF(Ec, Ec);
        }
        std::ofstream Out(Path, std::ios::binary | std::ios::trunc);
        if (!Out.is_open())
        {
            return std::unexpected(std::make_error_code(std::errc::io_error));
        }
        if (!Data.empty())
        {
            Out.write(reinterpret_cast<const char*>(Data.data()), static_cast<std::streamsize>(Data.size()));
        }
        Out.close();
        if (!Out.good())
        {
            return std::unexpected(std::make_error_code(std::errc::io_error));
        }
        return {};
    }

    std::expected<void, std::error_code> writeFileText(const fs::path& Path, std::string_view Text)
    {
        return writeFileBytes(Path, std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(Text.data()), Text.size()));
    }

    bool atomicReplaceFile(const fs::path& Source, const fs::path& Destination, std::error_code& Ec) noexcept
    {
        Ec.clear();
#if INK_PLATFORM_WINDOWS
        // Prefer NTFS POSIX-semantics atomic rename so open FILE_SHARE_DELETE readers of the previous generation
        // never block publishing a new generation on Windows.
        {
            const std::wstring& DestWide = Destination.native();
            HANDLE RenameHandle = CreateFileW(Source.native().c_str(), DELETE | SYNCHRONIZE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
            if (RenameHandle != INVALID_HANDLE_VALUE)
            {
                const std::size_t NameBytes = DestWide.size() * sizeof(wchar_t);
                const std::size_t InfoBytes = sizeof(FILE_RENAME_INFO) + NameBytes;
                std::vector<std::uint8_t> Buf(InfoBytes, 0U);
                auto* Info = reinterpret_cast<FILE_RENAME_INFO*>(Buf.data());
                Info->Flags = FILE_RENAME_FLAG_REPLACE_IF_EXISTS | FILE_RENAME_FLAG_POSIX_SEMANTICS;
                Info->RootDirectory = nullptr;
                Info->FileNameLength = static_cast<DWORD>(NameBytes);
                std::memcpy(Info->FileName, DestWide.data(), NameBytes);
                const BOOL Renamed = SetFileInformationByHandle(RenameHandle, FileRenameInfoEx, Info, static_cast<DWORD>(InfoBytes));
                CloseHandle(RenameHandle);
                if (Renamed != 0)
                {
                    return true;
                }
            }
        }
        if (MoveFileExW(Source.c_str(), Destination.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0)
        {
            return true;
        }
        Ec = std::error_code(static_cast<int>(GetLastError()), std::system_category());
        return false;
#else
        fs::rename(Source, Destination, Ec);
        return !Ec;
#endif
    }

    std::expected<void, std::error_code> writeFileAtomic(const fs::path& Path, std::span<const std::uint8_t> Data)
    {
        static std::atomic<std::uint64_t> Sequence{0U};
        std::error_code Ec;
        const fs::path Parent = Path.has_parent_path() ? Path.parent_path() : fs::path(".");
        fs::create_directories(Parent, Ec);
        INK_RETURN_UNEXPECTED_IF(Ec, Ec);

        constexpr unsigned MaxTempCreateAttempts = 64U;
        const auto Stamp = std::chrono::steady_clock::now().time_since_epoch().count();
        fs::path TempPath;
        std::ofstream Out;
        for (unsigned Attempt = 0U; Attempt < MaxTempCreateAttempts; ++Attempt)
        {
            const std::uint64_t Seq = Sequence.fetch_add(1U, std::memory_order_relaxed);
            TempPath = Parent / (".ink-tmp-" + std::to_string(currentProcessId()) + "-" + std::to_string(Stamp) + "-" + std::to_string(Seq));
            Out.open(TempPath, std::ios::binary | std::ios::noreplace);
            if (Out.is_open())
            {
                break;
            }
        }
        if (!Out.is_open())
        {
            return std::unexpected(std::make_error_code(std::errc::io_error));
        }
        if (!Data.empty())
        {
            Out.write(reinterpret_cast<const char*>(Data.data()), static_cast<std::streamsize>(Data.size()));
        }
        Out.flush();
        Out.close();
        if (!Out.good())
        {
            std::error_code Ignored;
            fs::remove(TempPath, Ignored);
            return std::unexpected(std::make_error_code(std::errc::io_error));
        }
        if (!atomicReplaceFile(TempPath, Path, Ec))
        {
            std::error_code Ignored;
            fs::remove(TempPath, Ignored);
            return std::unexpected(Ec ? Ec : std::make_error_code(std::errc::io_error));
        }
        return {};
    }

    std::expected<void, std::error_code> writeFileAtomic(const fs::path& Path, std::string_view Text)
    {
        return writeFileAtomic(Path, std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(Text.data()), Text.size()));
    }
} // namespace ink::core
