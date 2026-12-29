#ifndef INK_TOOLCHAIN_LSP_COORDINATE_MAPPER_H
#define INK_TOOLCHAIN_LSP_COORDINATE_MAPPER_H

#include <cstdint>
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
            static std::optional<std::uint32_t> lspPositionToByteOffset(std::string_view Utf8Text, std::uint32_t Line, std::uint32_t Character, PositionEncoding Encoding);
            static std::optional<std::pair<std::uint32_t, std::uint32_t>> byteOffsetToLspPosition(std::string_view Utf8Text, std::uint32_t ByteOffset, PositionEncoding Encoding);
    };
} // namespace ink::toolchain::lsp

#endif
