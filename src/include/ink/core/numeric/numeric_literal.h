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

    template <std::unsigned_integral T>
    constexpr std::expected<T, std::errc> parseUnsignedDecimal(std::string_view Text) noexcept
    {
        if (Text.empty())
        {
            return std::unexpected(std::errc::invalid_argument);
        }
        T Value = 0;
        const char* End = Text.data() + Text.size();
        const auto Result = std::from_chars(Text.data(), End, Value, 10);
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

    template <std::unsigned_integral T>
    constexpr std::expected<T, std::errc> parseUnsigned(std::string_view Text, NumericBase Base) noexcept
    {
        if (Base != NumericBase::Decimal)
        {
            if (Text.size() <= NumericBasePrefixLength)
            {
                return std::unexpected(std::errc::invalid_argument);
            }
            Text.remove_prefix(NumericBasePrefixLength);
        }
        if (Text.empty())
        {
            return std::unexpected(std::errc::invalid_argument);
        }
        T Value = 0;
        const char* End = Text.data() + Text.size();
        const auto Result = std::from_chars(Text.data(), End, Value, static_cast<int>(Base));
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
} // namespace ink::core

#endif
