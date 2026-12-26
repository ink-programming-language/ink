#include "ink/core/support/native_path.h"

#include "ink/core/support/expected.h"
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
        if (Text.empty())
        {
            return std::string{};
        }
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
#if defined(_WIN32)
        INK_TRY_ASSIGN(auto Wide, wideFromUtf8(Text));
        return std::filesystem::path(std::move(Wide));
#else
        INK_TRY(checkPath(Text));
        return std::filesystem::path(Text);
#endif
    }

    std::expected<std::string, std::errc> pathToUtf8(const std::filesystem::path& Path)
    {
#if defined(_WIN32)
        return wideToUtf8(Path.native());
#else
        INK_TRY(checkPath(Path.native()));
        return Path.native();
#endif
    }
} // namespace ink::core
