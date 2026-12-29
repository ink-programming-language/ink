#include "ink/core/support/native_path.h"

#include "ink/core/support/core_define.h"
#include "ink/core/support/expected.h"
#include "ink/core/support/macro_utils.h"
#include "ink/core/support/unicode.h"

#if INK_PLATFORM_WINDOWS
#include <climits>
#include <windows.h>
#else
#include <sys/stat.h>
#endif
#include <optional>

namespace ink::core
{
    namespace
    {
        // Canonical paths do not identify hard links. Each successful OS query contributes
        // one physical identity; fallback comparisons are restricted to unidentifiable files.
        using FileIdentity = std::pair<std::uintmax_t, std::uintmax_t>;

        std::optional<FileIdentity> fileIdentity(const std::filesystem::path& Path)
        {
#if INK_PLATFORM_WINDOWS
            const auto Handle = CreateFileW(Path.c_str(), FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
            INK_RETURN_IF(Handle == INVALID_HANDLE_VALUE, std::nullopt);
            BY_HANDLE_FILE_INFORMATION Info{};
            const auto Ok = GetFileInformationByHandle(Handle, &Info);
            CloseHandle(Handle);
            INK_RETURN_IF(!Ok || (Info.nFileIndexHigh == 0 && Info.nFileIndexLow == 0), std::nullopt);
            return FileIdentity{Info.dwVolumeSerialNumber, (std::uintmax_t(Info.nFileIndexHigh) << 32U) | Info.nFileIndexLow};
#else
            struct stat Info{};
            INK_RETURN_IF(stat(Path.c_str(), &Info) != 0 || Info.st_ino == 0, std::nullopt);
            return FileIdentity{Info.st_dev, Info.st_ino};
#endif
        }
    } // namespace

    std::expected<bool, std::error_code> PhysicalFileSet::insert(const std::filesystem::path& Path)
    {
        const auto Identity = fileIdentity(Path);
        if (Identity && Identities.contains(*Identity))
        {
            return false;
        }
        const auto Count = Identity ? Unidentified.size() : Paths.size();
        for (std::size_t I = 0; I < Count; ++I)
        {
            const auto& Previous = Paths[Identity ? Unidentified[I] : I];
            std::error_code Error;
            if (Previous == Path || std::filesystem::equivalent(Previous, Path, Error))
            {
                return false;
            }
            INK_RETURN_UNEXPECTED_IF(Error, Error);
        }
        if (Identity)
        {
            Identities.insert(*Identity);
        }
        else
        {
            Unidentified.push_back(Paths.size());
        }
        Paths.push_back(Path);
        return true;
    }

#if INK_PLATFORM_WINDOWS
    std::expected<std::wstring, std::errc> wideFromUtf8(std::string_view Text)
    {
        INK_RETURN_IF(Text.empty(), std::wstring{});
        INK_RETURN_UNEXPECTED_IF(Text.size() > INT_MAX, std::errc::value_too_large);
        INK_RETURN_UNEXPECTED_IF(Text.contains('\0'), std::errc::invalid_argument);
        const int Length = static_cast<int>(Text.size());
        const int Count = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, Text.data(), Length, nullptr, 0);
        INK_RETURN_UNEXPECTED_IF(Count <= 0, std::errc::illegal_byte_sequence);
        std::wstring Wide(static_cast<std::size_t>(Count), L'\0');
        INK_RETURN_UNEXPECTED_IF(MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, Text.data(), Length, Wide.data(), Count) != Count, std::errc::illegal_byte_sequence);
        return Wide;
    }

    std::expected<std::string, std::errc> wideToUtf8(std::wstring_view Text)
    {
        INK_RETURN_IF(Text.empty(), std::string{});
        INK_RETURN_UNEXPECTED_IF(Text.size() > INT_MAX, std::errc::value_too_large);
        INK_RETURN_UNEXPECTED_IF(Text.contains(L'\0'), std::errc::invalid_argument);
        const int Length = static_cast<int>(Text.size());
        const int Count = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, Text.data(), Length, nullptr, 0, nullptr, nullptr);
        INK_RETURN_UNEXPECTED_IF(Count <= 0, std::errc::illegal_byte_sequence);
        std::string Utf8(static_cast<std::size_t>(Count), '\0');
        INK_RETURN_UNEXPECTED_IF(WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, Text.data(), Length, Utf8.data(), Count, nullptr, nullptr) != Count, std::errc::illegal_byte_sequence);
        return Utf8;
    }
#else
    namespace
    {
        std::expected<void, std::errc> checkPath(std::string_view Text) noexcept
        {
            for (std::size_t Offset = 0; Offset < Text.size();)
            {
                const auto Codepoint = decodeUtf8(Text, Offset);
                INK_RETURN_UNEXPECTED_IF(!Codepoint.Valid || Codepoint.Value == 0, Codepoint.Valid ? std::errc::invalid_argument : std::errc::illegal_byte_sequence);
                Offset += Codepoint.Length;
            }
            return {};
        }
    } // namespace
#endif

    std::expected<std::filesystem::path, std::errc> pathFromUtf8(std::string_view Text)
    {
#if INK_PLATFORM_WINDOWS
        INK_TRY_ASSIGN(auto Wide, wideFromUtf8(Text));
        return std::filesystem::path(std::move(Wide));
#else
        INK_TRY(checkPath(Text));
        return std::filesystem::path(Text);
#endif
    }

    std::filesystem::path validatedPath(std::string_view Text)
    {
        auto Path = pathFromUtf8(Text);
        INK_PANIC_IF(!Path, "validatedPath requires a prevalidated UTF-8 string without NUL");
        return std::move(*Path);
    }

    std::expected<std::string, std::errc> pathToUtf8(const std::filesystem::path& Path)
    {
#if INK_PLATFORM_WINDOWS
        return wideToUtf8(Path.native());
#else
        INK_TRY(checkPath(Path.native()));
        return Path.native();
#endif
    }
} // namespace ink::core
