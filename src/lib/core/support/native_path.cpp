#include "ink/core/support/native_path.h"

#include "ink/core/support/unicode.h"

#if defined(_WIN32)
#include <climits>
#include <windows.h>
#endif

namespace ink::core
{
#if defined(_WIN32)
    std::expected<std::wstring, std::errc> wideFromUtf8(std::string_view Text)
    {
        if (Text.empty())
        {
            return std::wstring{};
        }
        if (Text.size() > INT_MAX)
        {
            return std::unexpected(std::errc::value_too_large);
        }
        if (Text.contains('\0'))
        {
            return std::unexpected(std::errc::invalid_argument);
        }
        const int Length = static_cast<int>(Text.size());
        const int Count = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, Text.data(), Length, nullptr, 0);
        if (Count <= 0)
        {
            return std::unexpected(std::errc::illegal_byte_sequence);
        }
        std::wstring Wide(static_cast<std::size_t>(Count), L'\0');
        if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, Text.data(), Length, Wide.data(), Count) != Count)
        {
            return std::unexpected(std::errc::illegal_byte_sequence);
        }
        return Wide;
    }

    std::expected<std::string, std::errc> wideToUtf8(std::wstring_view Text)
    {
        if (Text.empty())
        {
            return std::string{};
        }
        if (Text.size() > INT_MAX)
        {
            return std::unexpected(std::errc::value_too_large);
        }
        if (Text.contains(L'\0'))
        {
            return std::unexpected(std::errc::invalid_argument);
        }
        const int Length = static_cast<int>(Text.size());
        const int Count = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, Text.data(), Length, nullptr, 0, nullptr, nullptr);
        if (Count <= 0)
        {
            return std::unexpected(std::errc::illegal_byte_sequence);
        }
        std::string Utf8(static_cast<std::size_t>(Count), '\0');
        if (WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, Text.data(), Length, Utf8.data(), Count, nullptr, nullptr) != Count)
        {
            return std::unexpected(std::errc::illegal_byte_sequence);
        }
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
                if (!Codepoint.Valid || Codepoint.Value == 0)
                {
                    return std::unexpected(Codepoint.Valid ? std::errc::invalid_argument : std::errc::illegal_byte_sequence);
                }
                Offset += Codepoint.Length;
            }
            return {};
        }
    } // namespace
#endif

    std::expected<std::filesystem::path, std::errc> pathFromUtf8(std::string_view Text)
    {
#if defined(_WIN32)
        auto Wide = wideFromUtf8(Text);
        if (!Wide)
        {
            return std::unexpected(Wide.error());
        }
        return std::filesystem::path(std::move(*Wide));
#else
        if (const auto Status = checkPath(Text); !Status)
        {
            return std::unexpected(Status.error());
        }
        return std::filesystem::path(Text);
#endif
    }

    std::expected<std::string, std::errc> pathToUtf8(const std::filesystem::path& Path)
    {
#if defined(_WIN32)
        return wideToUtf8(Path.native());
#else
        if (const auto Status = checkPath(Path.native()); !Status)
        {
            return std::unexpected(Status.error());
        }
        return Path.native();
#endif
    }
} // namespace ink::core
