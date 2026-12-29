#include "ink/toolchain/lsp/coordinate_mapper.h"

#include <cstddef>

namespace ink::toolchain::lsp
{
    namespace
    {
        // Decode one UTF-8 scalar value starting at Pos; returns (codepoint, byte_len) or (0, 0) on invalid UTF-8.
        std::pair<std::uint32_t, std::size_t> decodeUtf8At(std::string_view Text, std::size_t Pos) noexcept
        {
            if (Pos >= Text.size())
            {
                return {0U, 0U};
            }
            const std::uint8_t B0 = static_cast<std::uint8_t>(Text[Pos]);
            if (B0 < 0x80U)
            {
                return {B0, 1U};
            }
            if ((B0 & 0xE0U) == 0xC0U && Pos + 1U < Text.size())
            {
                const std::uint8_t B1 = static_cast<std::uint8_t>(Text[Pos + 1U]);
                if ((B1 & 0xC0U) != 0x80U)
                {
                    return {0U, 0U};
                }
                const std::uint32_t Cp = ((static_cast<std::uint32_t>(B0 & 0x1FU)) << 6U) | (B1 & 0x3FU);
                return Cp >= 0x80U ? std::pair{Cp, std::size_t{2U}} : std::pair{0U, std::size_t{0U}};
            }
            if ((B0 & 0xF0U) == 0xE0U && Pos + 2U < Text.size())
            {
                const std::uint8_t B1 = static_cast<std::uint8_t>(Text[Pos + 1U]);
                const std::uint8_t B2 = static_cast<std::uint8_t>(Text[Pos + 2U]);
                if ((B1 & 0xC0U) != 0x80U || (B2 & 0xC0U) != 0x80U)
                {
                    return {0U, 0U};
                }
                const std::uint32_t Cp = ((static_cast<std::uint32_t>(B0 & 0x0FU)) << 12U) | ((static_cast<std::uint32_t>(B1 & 0x3FU)) << 6U) | (B2 & 0x3FU);
                return (Cp >= 0x800U && !(Cp >= 0xD800U && Cp <= 0xDFFFU)) ? std::pair{Cp, std::size_t{3U}} : std::pair{0U, std::size_t{0U}};
            }
            if ((B0 & 0xF8U) == 0xF0U && Pos + 3U < Text.size())
            {
                const std::uint8_t B1 = static_cast<std::uint8_t>(Text[Pos + 1U]);
                const std::uint8_t B2 = static_cast<std::uint8_t>(Text[Pos + 2U]);
                const std::uint8_t B3 = static_cast<std::uint8_t>(Text[Pos + 3U]);
                if ((B1 & 0xC0U) != 0x80U || (B2 & 0xC0U) != 0x80U || (B3 & 0xC0U) != 0x80U)
                {
                    return {0U, 0U};
                }
                const std::uint32_t Cp = ((static_cast<std::uint32_t>(B0 & 0x07U)) << 18U) | ((static_cast<std::uint32_t>(B1 & 0x3FU)) << 12U) | ((static_cast<std::uint32_t>(B2 & 0x3FU)) << 6U) | (B3 & 0x3FU);
                return (Cp >= 0x10000U && Cp <= 0x10FFFFU) ? std::pair{Cp, std::size_t{4U}} : std::pair{0U, std::size_t{0U}};
            }
            return {0U, 0U};
        }

        std::uint32_t utf16UnitsFor(std::uint32_t Codepoint) noexcept
        {
            return Codepoint >= 0x10000U ? 2U : 1U;
        }
    } // namespace

    std::optional<std::uint32_t> OffsetCoordinateMapper::lspPositionToByteOffset(std::string_view Utf8Text, std::uint32_t Line, std::uint32_t Character, PositionEncoding Encoding)
    {
        // Locate start and end (excluding line terminator \r\n or \n) of requested 0-based line.
        std::size_t Pos = 0U;
        std::uint32_t CurLine = 0U;
        while (CurLine < Line)
        {
            const std::size_t Nl = Utf8Text.find('\n', Pos);
            if (Nl == std::string_view::npos)
            {
                return std::nullopt;
            }
            Pos = Nl + 1U;
            ++CurLine;
        }

        std::size_t LineEnd = Utf8Text.find('\n', Pos);
        if (LineEnd == std::string_view::npos)
        {
            LineEnd = Utf8Text.size();
        }
        else if (LineEnd > Pos && Utf8Text[LineEnd - 1U] == '\r')
        {
            --LineEnd;
        }

        if (Encoding == PositionEncoding::Utf8)
        {
            if (Character > LineEnd - Pos)
            {
                return std::nullopt;
            }
            const std::size_t Target = Pos + Character;
            // Verify Target lands on a valid UTF-8 codepoint boundary.
            std::size_t Walk = Pos;
            while (Walk < Target)
            {
                const auto [Cp, Len] = decodeUtf8At(Utf8Text, Walk);
                static_cast<void>(Cp);
                if (Len == 0U || Walk + Len > Target)
                {
                    return std::nullopt;
                }
                Walk += Len;
            }
            return static_cast<std::uint32_t>(Target);
        }

        // UTF-16 code units.
        std::uint32_t CurUnits = 0U;
        std::size_t Walk = Pos;
        while (CurUnits < Character)
        {
            if (Walk >= LineEnd)
            {
                return std::nullopt;
            }
            const auto [Cp, Len] = decodeUtf8At(Utf8Text, Walk);
            if (Len == 0U || Walk + Len > LineEnd)
            {
                return std::nullopt;
            }
            const std::uint32_t Units = utf16UnitsFor(Cp);
            if (CurUnits + Units > Character)
            {
                // Split inside a UTF-16 surrogate pair!
                return std::nullopt;
            }
            CurUnits += Units;
            Walk += Len;
        }
        return static_cast<std::uint32_t>(Walk);
    }

    std::optional<std::pair<std::uint32_t, std::uint32_t>> OffsetCoordinateMapper::byteOffsetToLspPosition(std::string_view Utf8Text, std::uint32_t ByteOffset, PositionEncoding Encoding)
    {
        if (ByteOffset > Utf8Text.size())
        {
            return std::nullopt;
        }

        std::uint32_t Line = 0U;
        std::size_t LineStart = 0U;
        for (std::size_t I = 0U; I < ByteOffset; ++I)
        {
            if (Utf8Text[I] == '\n')
            {
                ++Line;
                LineStart = I + 1U;
            }
        }

        if (Encoding == PositionEncoding::Utf8)
        {
            std::size_t Walk = LineStart;
            while (Walk < ByteOffset)
            {
                const auto [Cp, Len] = decodeUtf8At(Utf8Text, Walk);
                static_cast<void>(Cp);
                if (Len == 0U || Walk + Len > ByteOffset)
                {
                    return std::nullopt;
                }
                Walk += Len;
            }
            return std::pair{Line, static_cast<std::uint32_t>(ByteOffset - LineStart)};
        }

        // UTF-16 code units.
        std::uint32_t Units = 0U;
        std::size_t Walk = LineStart;
        while (Walk < ByteOffset)
        {
            const auto [Cp, Len] = decodeUtf8At(Utf8Text, Walk);
            if (Len == 0U || Walk + Len > ByteOffset)
            {
                return std::nullopt;
            }
            Units += utf16UnitsFor(Cp);
            Walk += Len;
        }
        return std::pair{Line, Units};
    }
} // namespace ink::toolchain::lsp
