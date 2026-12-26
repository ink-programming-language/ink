#ifndef INK_CORE_NUMERIC_NUMERIC_LITERAL_H
#define INK_CORE_NUMERIC_NUMERIC_LITERAL_H

#include "ink/core/support/expected.h"
#include "ink/core/support/macro_utils.h"

#include <charconv>
#include <concepts>
#include <cstddef>
#include <expected>
#include <string_view>
#include <system_error>

namespace ink::core
{
    enum class NumericBase : unsigned
    {
        Binary = 2,
        Octal = 8,
        Decimal = 10,
        Hexadecimal = 16,
    };

    // Binary, octal and hexadecimal literals start with a two-byte ASCII prefix.
    inline constexpr std::size_t NumericBasePrefixLength = 2;

    template <typename T>
    concept UnsignedInteger = std::unsigned_integral<T> && !std::same_as<T, bool> && !std::same_as<T, char> && !std::same_as<T, wchar_t> && !std::same_as<T, char8_t> && !std::same_as<T, char16_t> && !std::same_as<T, char32_t>;

    constexpr int digitValue(char Ch) noexcept
    {
        INK_RETURN_IF(Ch >= '0' && Ch <= '9', Ch - '0');
        INK_RETURN_IF(Ch >= 'a' && Ch <= 'f', Ch - 'a' + 10);
        INK_RETURN_IF(Ch >= 'A' && Ch <= 'F', Ch - 'A' + 10);
        return -1;
    }

    constexpr NumericBase numericBase(std::string_view Text) noexcept
    {
        INK_RETURN_IF(Text.size() < NumericBasePrefixLength || Text[0] != '0', NumericBase::Decimal);
        switch (Text[1])
        {
        case 'b':
        case 'B':
            return NumericBase::Binary;
        case 'o':
        case 'O':
            return NumericBase::Octal;
        case 'x':
        case 'X':
            return NumericBase::Hexadecimal;
        default:
            return NumericBase::Decimal;
        }
    }

    constexpr std::string_view numericDigits(std::string_view Text, NumericBase Base) noexcept
    {
        INK_RETURN_IF(Base != numericBase(Text), {});
        return Base == NumericBase::Decimal ? Text : Text.substr(NumericBasePrefixLength);
    }

    namespace detail
    {
        template <UnsignedInteger T>
        constexpr std::expected<T, std::errc> parseUnsignedDigits(std::string_view Digits, int Radix) noexcept
        {
            INK_RETURN_UNEXPECTED_IF(Digits.empty(), std::errc::invalid_argument);
            T Value = 0;
            const char* End = Digits.data() + Digits.size();
            const auto Result = std::from_chars(Digits.data(), End, Value, Radix);
            INK_RETURN_UNEXPECTED_IF(Result.ptr != End, std::errc::invalid_argument);
            INK_RETURN_UNEXPECTED_IF(Result.ec != std::errc{}, Result.ec);
            return Value;
        }
    } // namespace detail

    template <UnsignedInteger T>
    constexpr std::expected<T, std::errc> parseUnsignedDecimal(std::string_view Text) noexcept
    {
        return detail::parseUnsignedDigits<T>(Text, static_cast<int>(NumericBase::Decimal));
    }

    template <UnsignedInteger T>
    constexpr std::expected<T, std::errc> parseUnsigned(std::string_view Text, NumericBase Base) noexcept
    {
        Text = numericDigits(Text, Base);
        return detail::parseUnsignedDigits<T>(Text, static_cast<int>(Base));
    }
} // namespace ink::core

#endif
