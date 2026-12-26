#ifndef INK_CORE_SUPPORT_HEX_H
#define INK_CORE_SUPPORT_HEX_H

#include <climits>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace ink::core
{
    inline constexpr unsigned HexDigitBits = 4U;
    inline constexpr unsigned HexDigitMask = (1U << HexDigitBits) - 1U;
    inline constexpr std::size_t HexDigitsPerByte = CHAR_BIT / HexDigitBits;
    inline constexpr std::string_view UpperHexDigits = "0123456789ABCDEF";

    inline void appendUpperHexByte(std::string& Output, std::uint8_t Byte)
    {
        Output.push_back(UpperHexDigits[Byte >> HexDigitBits]);
        Output.push_back(UpperHexDigits[Byte & HexDigitMask]);
    }
} // namespace ink::core

#endif
