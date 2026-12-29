#ifndef INK_CORE_SUPPORT_HEX_H
#define INK_CORE_SUPPORT_HEX_H

#include <array>
#include <climits>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace ink::core
{
    inline constexpr unsigned HexDigitBits = 4U;
    inline constexpr unsigned HexDigitMask = (1U << HexDigitBits) - 1U;
    inline constexpr std::size_t HexDigitsPerByte = CHAR_BIT / HexDigitBits;
    inline constexpr std::string_view UpperHexDigits = "0123456789ABCDEF";
    inline constexpr std::string_view LowerHexDigits = "0123456789abcdef";

    constexpr int lowerHexDigitValue(char Ch) noexcept
    {
        if (Ch >= '0' && Ch <= '9')
        {
            return Ch - '0';
        }
        if (Ch >= 'a' && Ch <= 'f')
        {
            return 10 + (Ch - 'a');
        }
        return -1;
    }

    constexpr int hexDigitValue(char Ch) noexcept
    {
        if (Ch >= 'A' && Ch <= 'F')
        {
            return 10 + (Ch - 'A');
        }
        return lowerHexDigitValue(Ch);
    }

    inline void appendUpperHexByte(std::string& Output, std::uint8_t Byte)
    {
        Output.push_back(UpperHexDigits[Byte >> HexDigitBits]);
        Output.push_back(UpperHexDigits[Byte & HexDigitMask]);
    }

    inline void appendLowerHexByte(std::string& Output, std::uint8_t Byte)
    {
        Output.push_back(LowerHexDigits[Byte >> HexDigitBits]);
        Output.push_back(LowerHexDigits[Byte & HexDigitMask]);
    }

    std::string toLowerHex(std::span<const std::uint8_t> Data);

    inline std::string toLowerHex(std::string_view Bytes)
    {
        return toLowerHex(std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(Bytes.data()), Bytes.size()));
    }

    std::optional<std::vector<std::uint8_t>> fromLowerHex(std::string_view Text);
    std::optional<std::vector<std::uint8_t>> fromHex(std::string_view Text);

    template <std::size_t N>
    constexpr std::optional<std::array<std::uint8_t, N>> parseFixedHex(std::string_view Text, bool AllowUpper = true) noexcept
    {
        if (Text.size() != N * HexDigitsPerByte)
        {
            return std::nullopt;
        }
        std::array<std::uint8_t, N> Out{};
        for (std::size_t I = 0U; I < N; ++I)
        {
            const int Hi = AllowUpper ? hexDigitValue(Text[I * HexDigitsPerByte]) : lowerHexDigitValue(Text[I * HexDigitsPerByte]);
            const int Lo = AllowUpper ? hexDigitValue(Text[I * HexDigitsPerByte + 1U]) : lowerHexDigitValue(Text[I * HexDigitsPerByte + 1U]);
            if (Hi < 0 || Lo < 0)
            {
                return std::nullopt;
            }
            Out[I] = static_cast<std::uint8_t>((Hi << HexDigitBits) | Lo);
        }
        return Out;
    }
} // namespace ink::core

#endif
