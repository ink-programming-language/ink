#ifndef INK_LEXICAL_UNICODE_H
#define INK_LEXICAL_UNICODE_H

#include "ink/core/support/macro_utils.h"
#include "ink/core/support/unicode.h"

#include <string>
#include <string_view>

namespace ink::lexical
{
    namespace detail
    {
        bool isNonAsciiXidStart(char32_t Value) noexcept;
        bool isNonAsciiXidContinue(char32_t Value) noexcept;
    } // namespace detail

    inline bool isXidStart(char32_t Value) noexcept
    {
        INK_RETURN_IF(core::isAscii(Value), (Value >= U'A' && Value <= U'Z') || (Value >= U'a' && Value <= U'z'));
        return detail::isNonAsciiXidStart(Value);
    }

    inline bool isXidContinue(char32_t Value) noexcept
    {
        INK_RETURN_IF(core::isAscii(Value), isXidStart(Value) || (Value >= U'0' && Value <= U'9') || Value == U'_');
        return detail::isNonAsciiXidContinue(Value);
    }

    bool normalizeNfc(std::string_view Source, std::string& Output);
} // namespace ink::lexical

#endif
