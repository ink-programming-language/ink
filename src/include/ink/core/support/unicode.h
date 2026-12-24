#ifndef INK_CORE_SUPPORT_UNICODE_H
#define INK_CORE_SUPPORT_UNICODE_H

#include <cstddef>
#include <string>
#include <string_view>

namespace ink::core
{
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
        if (Offset >= Source.size())
        {
            return {};
        }
        const auto First = static_cast<unsigned char>(Source[Offset]);
        if (First <= 0x7F)
        {
            return {First, 1, true};
        }
        return detail::decodeUtf8Multibyte(Source, Offset);
    }

    // Accepts Unicode code points outside the surrogate range, up to U+10FFFF.
    constexpr bool isUnicodeScalarValue(char32_t Value) noexcept
    {
        return Value <= 0x10FFFF && (Value < 0xD800 || Value > 0xDFFF);
    }

    void appendUtf8(std::string& Output, char32_t Value);
} // namespace ink::core

#endif
