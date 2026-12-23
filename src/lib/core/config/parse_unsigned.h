#ifndef INK_LIB_CORE_CONFIG_PARSE_UNSIGNED_H
#define INK_LIB_CORE_CONFIG_PARSE_UNSIGNED_H

#include <charconv>
#include <concepts>
#include <expected>
#include <string_view>
#include <system_error>

namespace ink::core::detail
{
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
} // namespace ink::core::detail

#endif
