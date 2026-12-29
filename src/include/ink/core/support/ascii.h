#ifndef INK_CORE_SUPPORT_ASCII_H
#define INK_CORE_SUPPORT_ASCII_H

#include <string>
#include <string_view>

namespace ink::core
{
    constexpr bool isAsciiAlpha(char Ch) noexcept
    {
        return (Ch >= 'a' && Ch <= 'z') || (Ch >= 'A' && Ch <= 'Z');
    }

    constexpr bool isAsciiDigit(char Ch) noexcept
    {
        return Ch >= '0' && Ch <= '9';
    }

    constexpr bool isAsciiWordChar(char Ch) noexcept
    {
        return isAsciiAlpha(Ch) || isAsciiDigit(Ch) || Ch == '_';
    }

    constexpr char asciiToLower(char Ch) noexcept
    {
        return (Ch >= 'A' && Ch <= 'Z') ? static_cast<char>(Ch - 'A' + 'a') : Ch;
    }

    constexpr char asciiToUpper(char Ch) noexcept
    {
        return (Ch >= 'a' && Ch <= 'z') ? static_cast<char>(Ch - 'a' + 'A') : Ch;
    }

    inline std::string asciiToLower(std::string_view Text)
    {
        std::string Out;
        Out.reserve(Text.size());
        for (const char Ch : Text)
        {
            Out.push_back(asciiToLower(Ch));
        }
        return Out;
    }

    constexpr bool asciiCaseInsensitiveEquals(std::string_view Left, std::string_view Right) noexcept
    {
        if (Left.size() != Right.size())
        {
            return false;
        }
        for (std::size_t I = 0U; I < Left.size(); ++I)
        {
            if (asciiToLower(Left[I]) != asciiToLower(Right[I]))
            {
                return false;
            }
        }
        return true;
    }

    constexpr std::string_view trimLeftAsciiSpaces(std::string_view Text) noexcept
    {
        while (!Text.empty() && (Text.front() == ' ' || Text.front() == '\t'))
        {
            Text.remove_prefix(1U);
        }
        return Text;
    }

    constexpr std::string_view trimRightAsciiWhitespace(std::string_view Text) noexcept
    {
        while (!Text.empty() && (Text.back() == ' ' || Text.back() == '\t' || Text.back() == '\r' || Text.back() == '\n'))
        {
            Text.remove_suffix(1U);
        }
        return Text;
    }

    constexpr std::string_view trimAscii(std::string_view Text) noexcept
    {
        while (!Text.empty() && (Text.front() == ' ' || Text.front() == '\t' || Text.front() == '\r' || Text.front() == '\n' || Text.front() == '\f' || Text.front() == '\v'))
        {
            Text.remove_prefix(1U);
        }
        while (!Text.empty() && (Text.back() == ' ' || Text.back() == '\t' || Text.back() == '\r' || Text.back() == '\n' || Text.back() == '\f' || Text.back() == '\v'))
        {
            Text.remove_suffix(1U);
        }
        return Text;
    }
} // namespace ink::core

#endif
