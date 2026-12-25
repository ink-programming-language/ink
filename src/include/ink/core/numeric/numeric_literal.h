#ifndef INK_CORE_NUMERIC_NUMERIC_LITERAL_H
#define INK_CORE_NUMERIC_NUMERIC_LITERAL_H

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
        if (Ch >= '0' && Ch <= '9')
        {
            return Ch - '0';
        }
        if (Ch >= 'a' && Ch <= 'f')
        {
            return Ch - 'a' + 10;
        }
        if (Ch >= 'A' && Ch <= 'F')
        {
            return Ch - 'A' + 10;
        }
        return -1;
    }

    constexpr NumericBase numericBase(std::string_view Text) noexcept
    {
        if (Text.size() < NumericBasePrefixLength || Text[0] != '0')
        {
            return NumericBase::Decimal;
        }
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
        if (Base != numericBase(Text))
        {
            return {};
        }
        return Base == NumericBase::Decimal ? Text : Text.substr(NumericBasePrefixLength);
    }

    namespace detail
    {
        template <UnsignedInteger T>
        constexpr std::expected<T, std::errc> parseUnsignedDigits(std::string_view Digits, int Radix) noexcept
        {
            if (Digits.empty())
            {
                return std::unexpected(std::errc::invalid_argument);
            }
            T Value = 0;
            const char* End = Digits.data() + Digits.size();
            const auto Result = std::from_chars(Digits.data(), End, Value, Radix);
            if (Result.ptr != End)
            {
                return std::unexpected(std::errc::invalid_argument);
            }
            if (Result.ec != std::errc{})
            {
                return std::unexpected(Result.ec);
            }
            return Value;
        }
    } // namespace detail

    template <UnsignedInteger T>
    constexpr std::expected<T, std::errc> parseUnsignedDecimal(std::string_view Text) noexcept
    {
        return detail::parseUnsignedDigits<T>(Text, 10);
    }

    template <UnsignedInteger T>
    constexpr std::expected<T, std::errc> parseUnsigned(std::string_view Text, NumericBase Base) noexcept
    {
        Text = numericDigits(Text, Base);
        return detail::parseUnsignedDigits<T>(Text, static_cast<int>(Base));
    }
} // namespace ink::core

#endif
