#ifndef INK_TOOLCHAIN_LSP_COORDINATE_MAPPER_H
#define INK_TOOLCHAIN_LSP_COORDINATE_MAPPER_H

#include <cstdint>
#include <vector>
#include <optional>
#include <string_view>
#include <utility>

namespace ink::toolchain::lsp
{
    enum class PositionEncoding : std::uint8_t
    {
        Utf16,
        Utf8,
    };

    class OffsetCoordinateMapper final
    {
        public:
            // Borrow one immutable document revision. Ordered position lookups reuse the previous decoding cursor.
            OffsetCoordinateMapper(std::string_view Text, PositionEncoding Encoding);
            std::optional<std::uint32_t> offset(std::uint32_t Line, std::uint32_t Character) const;
            std::optional<std::pair<std::uint32_t, std::uint32_t>> position(std::uint32_t ByteOffset);

            static std::optional<std::uint32_t> lspPositionToByteOffset(std::string_view Utf8Text, std::uint32_t Line, std::uint32_t Character, PositionEncoding Encoding);
            static std::optional<std::pair<std::uint32_t, std::uint32_t>> byteOffsetToLspPosition(std::string_view Utf8Text, std::uint32_t ByteOffset, PositionEncoding Encoding);

        private:
            std::string_view Text;
            PositionEncoding Encoding;
            std::vector<std::size_t> LineStarts;
            std::size_t Cursor = 0;
            std::uint32_t Column = 0;
    };
} // namespace ink::toolchain::lsp

#endif
