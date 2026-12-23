#ifndef INK_CORE_SUPPORT_UNICODE_H
#define INK_CORE_SUPPORT_UNICODE_H

#include <cstddef>
#include <string_view>

namespace ink::core
{
    struct Utf8DecodeResult
    {
            char32_t Value = 0;
            std::size_t Length = 0;
            bool Valid = false;
    };

    Utf8DecodeResult decodeUtf8(std::string_view Source, std::size_t Offset) noexcept;
    // Accepts Unicode code points outside the surrogate range, up to U+10FFFF.
    constexpr bool isUnicodeScalarValue(char32_t Value) noexcept
    {
        return Value <= 0x10FFFF && (Value < 0xD800 || Value > 0xDFFF);
    }
} // namespace ink::core

#endif
