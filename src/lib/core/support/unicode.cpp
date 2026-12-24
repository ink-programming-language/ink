#include "ink/core/support/unicode.h"
#include "ink/core/support/core_define.h"

namespace ink::core
{
    namespace
    {
        bool isContinuation(unsigned char Value) noexcept
        {
            return Value >= 0x80 && Value <= 0xBF;
        }

        std::size_t invalidSequenceLength(std::string_view Source, std::size_t Offset, std::size_t Expected) noexcept
        {
            std::size_t Length = 1;
            while (Length < Expected && Length < Source.size() - Offset && isContinuation(static_cast<unsigned char>(Source[Offset + Length])))
            {
                ++Length;
            }
            return Length;
        }
    } // namespace

    Utf8DecodeResult detail::decodeUtf8Multibyte(std::string_view Source, std::size_t Offset) noexcept
    {
        const auto First = static_cast<unsigned char>(Source[Offset]);

        std::size_t Length = 0;
        char32_t Value = 0;
        if (First >= 0xC2 && First <= 0xDF)
        {
            Length = 2;
            Value = First & 0x1F;
        }
        else if (First >= 0xE0 && First <= 0xEF)
        {
            Length = 3;
            Value = First & 0x0F;
        }
        else if (First >= 0xF0 && First <= 0xF4)
        {
            Length = 4;
            Value = First & 0x07;
        }
        else if (First == 0xC0 || First == 0xC1)
        {
            return {0, invalidSequenceLength(Source, Offset, 2), false};
        }
        else if (First >= 0xF5 && First <= 0xF7)
        {
            return {0, invalidSequenceLength(Source, Offset, 4), false};
        }
        else
        {
            return {0, 1, false};
        }

        if (Length > Source.size() - Offset)
        {
            return {0, invalidSequenceLength(Source, Offset, Length), false};
        }
        for (std::size_t Index = 1; Index < Length; ++Index)
        {
            const auto Byte = static_cast<unsigned char>(Source[Offset + Index]);
            if (!isContinuation(Byte))
            {
                return {0, Index, false};
            }
            Value = static_cast<char32_t>((Value << 6U) | (Byte & 0x3F));
        }

        const auto Second = static_cast<unsigned char>(Source[Offset + 1]);
        if ((First == 0xE0 && Second < 0xA0) || (First == 0xF0 && Second < 0x90) || !isUnicodeScalarValue(Value))
        {
            return {0, Length, false};
        }
        return {Value, Length, true};
    }

    void appendUtf8(std::string& Output, char32_t Value)
    {
        INK_CHECK(isUnicodeScalarValue(Value));
        if (Value <= 0x7F)
        {
            Output.push_back(static_cast<char>(Value));
        }
        else if (Value <= 0x7FF)
        {
            Output.push_back(static_cast<char>(0xC0 | (Value >> 6U)));
            Output.push_back(static_cast<char>(0x80 | (Value & 0x3F)));
        }
        else if (Value <= 0xFFFF)
        {
            Output.push_back(static_cast<char>(0xE0 | (Value >> 12U)));
            Output.push_back(static_cast<char>(0x80 | ((Value >> 6U) & 0x3F)));
            Output.push_back(static_cast<char>(0x80 | (Value & 0x3F)));
        }
        else
        {
            Output.push_back(static_cast<char>(0xF0 | (Value >> 18U)));
            Output.push_back(static_cast<char>(0x80 | ((Value >> 12U) & 0x3F)));
            Output.push_back(static_cast<char>(0x80 | ((Value >> 6U) & 0x3F)));
            Output.push_back(static_cast<char>(0x80 | (Value & 0x3F)));
        }
    }
} // namespace ink::core
