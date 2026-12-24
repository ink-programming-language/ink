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

    namespace detail
    {
        constexpr bool hasValidNumericPrefix(std::string_view Text, NumericBase Base) noexcept
        {
            if (Text.size() <= NumericBasePrefixLength || Text[0] != '0')
            {
                return false;
            }
            const char Tag = Text[1];
            switch (Base)
            {
            case NumericBase::Binary:
                return Tag == 'b' || Tag == 'B';
            case NumericBase::Octal:
                return Tag == 'o' || Tag == 'O';
            case NumericBase::Hexadecimal:
                return Tag == 'x' || Tag == 'X';
            case NumericBase::Decimal:
                return false;
            }
            return false;
        }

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
        if (Base != NumericBase::Decimal)
        {
            if (!detail::hasValidNumericPrefix(Text, Base))
            {
                return std::unexpected(std::errc::invalid_argument);
            }
            Text.remove_prefix(NumericBasePrefixLength);
        }
        return detail::parseUnsignedDigits<T>(Text, static_cast<int>(Base));
    }
} // namespace ink::core

#endif
