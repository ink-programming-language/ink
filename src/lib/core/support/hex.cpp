#include "ink/core/support/hex.h"

#include "ink/core/support/macro_utils.h"

namespace ink::core
{
    std::string toLowerHex(std::span<const std::uint8_t> Data)
    {
        std::string Out;
        Out.reserve(Data.size() * HexDigitsPerByte);
        for (const std::uint8_t Byte : Data)
        {
            appendLowerHexByte(Out, Byte);
        }
        return Out;
    }

    std::optional<std::vector<std::uint8_t>> fromLowerHex(std::string_view Text)
    {
        INK_RETURN_IF((Text.size() % HexDigitsPerByte) != 0U, std::nullopt);
        std::vector<std::uint8_t> Out;
        Out.reserve(Text.size() / HexDigitsPerByte);
        for (std::size_t I = 0U; I < Text.size(); I += HexDigitsPerByte)
        {
            const int Hi = lowerHexDigitValue(Text[I]);
            const int Lo = lowerHexDigitValue(Text[I + 1U]);
            INK_RETURN_IF(Hi < 0 || Lo < 0, std::nullopt);
            Out.push_back(static_cast<std::uint8_t>((Hi << HexDigitBits) | Lo));
        }
        return Out;
    }
} // namespace ink::core
