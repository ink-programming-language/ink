#ifndef INK_FRONTEND_TOKENIZER_UNICODE_H
#define INK_FRONTEND_TOKENIZER_UNICODE_H

#include <optional>
#include <string>
#include <string_view>

namespace ink::frontend::tokenizer::unicode
{
    namespace detail
    {
        bool isNonAsciiXidStart(char32_t Value) noexcept;
        bool isNonAsciiXidContinue(char32_t Value) noexcept;
    } // namespace detail

    inline bool isXidStart(char32_t Value) noexcept
    {
        if (Value < 0x80)
        {
            return (Value >= U'A' && Value <= U'Z') || (Value >= U'a' && Value <= U'z');
        }
        return detail::isNonAsciiXidStart(Value);
    }

    inline bool isXidContinue(char32_t Value) noexcept
    {
        if (Value < 0x80)
        {
            return (Value >= U'A' && Value <= U'Z') || (Value >= U'a' && Value <= U'z') || (Value >= U'0' && Value <= U'9') || Value == U'_';
        }
        return detail::isNonAsciiXidContinue(Value);
    }

    bool normalizeNfc(std::string_view Source, std::string& Output);
    // ASCII case-insensitive, but spaces and hyphens must match exactly.
    std::optional<char32_t> lookupName(std::string_view Name);
} // namespace ink::frontend::tokenizer::unicode

#endif
