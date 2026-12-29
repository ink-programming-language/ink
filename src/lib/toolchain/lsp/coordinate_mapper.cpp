#include "ink/toolchain/lsp/coordinate_mapper.h"

#include "ink/core/source/line_index.h"
#include "ink/core/support/unicode.h"

#include <algorithm>

namespace ink::toolchain::lsp
{
    namespace
    {
        std::uint32_t encodedWidth(core::Utf8DecodeResult Decoded, PositionEncoding Encoding)
        {
            return Encoding == PositionEncoding::Utf8 ? static_cast<std::uint32_t>(Decoded.Length) : (Decoded.Value >= 0x10000U ? 2U : 1U);
        }
    } // namespace

    OffsetCoordinateMapper::OffsetCoordinateMapper(std::string_view Text, PositionEncoding Encoding)
        : Text(Text),
          Encoding(Encoding),
          LineStarts(core::computeLineStarts(Text))
    {
    }

    std::optional<std::uint32_t> OffsetCoordinateMapper::offset(std::uint32_t Line, std::uint32_t Character) const
    {
        if (Line >= LineStarts.size())
        {
            return std::nullopt;
        }
        auto Byte = LineStarts[Line];
        while (Character != 0U)
        {
            const auto Decoded = core::decodeUtf8(Text, Byte);
            if (!Decoded.Valid || Decoded.Value == '\r' || Decoded.Value == '\n')
            {
                return std::nullopt;
            }
            const auto Width = encodedWidth(Decoded, Encoding);
            if (Width > Character)
            {
                return std::nullopt;
            }
            Character -= Width;
            Byte += Decoded.Length;
        }
        if (!std::in_range<std::uint32_t>(Byte))
        {
            return std::nullopt;
        }
        return static_cast<std::uint32_t>(Byte);
    }

    std::optional<std::pair<std::uint32_t, std::uint32_t>> OffsetCoordinateMapper::position(std::uint32_t ByteOffset)
    {
        if (ByteOffset > Text.size() || (ByteOffset > 0U && ByteOffset < Text.size() && Text[ByteOffset - 1U] == '\r' && Text[ByteOffset] == '\n'))
        {
            return std::nullopt;
        }
        const auto Start = std::prev(std::upper_bound(LineStarts.begin(), LineStarts.end(), ByteOffset));
        if (Cursor < *Start || Cursor > ByteOffset)
        {
            Cursor = *Start;
            Column = 0U;
        }
        while (Cursor < ByteOffset)
        {
            const auto Decoded = core::decodeUtf8(Text, Cursor);
            if (!Decoded.Valid || Cursor + Decoded.Length > ByteOffset)
            {
                return std::nullopt;
            }
            Column += encodedWidth(Decoded, Encoding);
            Cursor += Decoded.Length;
        }
        return std::pair{static_cast<std::uint32_t>(Start - LineStarts.begin()), Column};
    }

    std::optional<std::uint32_t> OffsetCoordinateMapper::lspPositionToByteOffset(std::string_view Utf8Text, std::uint32_t Line, std::uint32_t Character, PositionEncoding Encoding)
    {
        return OffsetCoordinateMapper(Utf8Text, Encoding).offset(Line, Character);
    }

    std::optional<std::pair<std::uint32_t, std::uint32_t>> OffsetCoordinateMapper::byteOffsetToLspPosition(std::string_view Utf8Text, std::uint32_t ByteOffset, PositionEncoding Encoding)
    {
        return OffsetCoordinateMapper(Utf8Text, Encoding).position(ByteOffset);
    }
} // namespace ink::toolchain::lsp
