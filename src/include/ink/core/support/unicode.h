#ifndef INK_CORE_SUPPORT_UNICODE_H
#define INK_CORE_SUPPORT_UNICODE_H

#include "ink/core/support/macro_utils.h"

#include <cstddef>
#include <string>
#include <string_view>

namespace ink::core
{
    inline constexpr char32_t MaxUnicodeScalar = 0x10FFFF;
    inline constexpr char32_t FirstSurrogate = 0xD800;
    inline constexpr char32_t LastSurrogate = 0xDFFF;

    constexpr bool isAscii(char32_t Value) noexcept
    {
        return Value <= 0x7F;
    }

    constexpr bool isPrintableAscii(char32_t Value) noexcept
    {
        return Value >= U' ' && Value <= U'~';
    }

    constexpr bool isAllAscii(std::string_view Text) noexcept
    {
        for (const unsigned char Byte : Text)
        {
            INK_RETURN_IF(!isAscii(Byte), false);
        }
        return true;
    }

    constexpr bool isUtf8ContinuationByte(unsigned char Byte) noexcept
    {
        return Byte >= 0x80 && Byte <= 0xBF;
    }

    struct Utf8DecodeResult
    {
            char32_t Value = 0;
            std::size_t Length = 0;
            bool Valid = false;
    };

    namespace detail
    {
        Utf8DecodeResult decodeUtf8Multibyte(std::string_view Source, std::size_t Offset) noexcept;
    } // namespace detail

    inline Utf8DecodeResult decodeUtf8(std::string_view Source, std::size_t Offset) noexcept
    {
        INK_RETURN_IF(Offset >= Source.size(), {});
        const auto First = static_cast<unsigned char>(Source[Offset]);
        INK_RETURN_IF(isAscii(First), {First, 1, true});
        return detail::decodeUtf8Multibyte(Source, Offset);
    }

    // Accepts Unicode code points outside the surrogate range, up to U+10FFFF.
    constexpr bool isUnicodeScalarValue(char32_t Value) noexcept
    {
        return Value <= MaxUnicodeScalar && (Value < FirstSurrogate || Value > LastSurrogate);
    }

    void appendUtf8(std::string& Output, char32_t Value);
} // namespace ink::core

#endif
