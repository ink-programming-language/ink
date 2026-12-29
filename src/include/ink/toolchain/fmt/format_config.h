#ifndef INK_TOOLCHAIN_FMT_FORMAT_CONFIG_H
#define INK_TOOLCHAIN_FMT_FORMAT_CONFIG_H

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace ink::toolchain::fmt
{
    enum class BraceStyle : std::uint8_t
    {
        SameLine,
        Allman,
    };

    enum class NewlineStyle : std::uint8_t
    {
        Preserve,
        Lf,
        Crlf,
    };

    struct FormatConfig
    {
            std::uint32_t IndentWidth = 4U;
            std::uint32_t MaxLineWidth = 100U;
            bool UseTabs = false;
            BraceStyle Braces = BraceStyle::SameLine;
            NewlineStyle Newlines = NewlineStyle::Lf;
            bool SortImports = true;
            bool TrailingCommaMultiline = true;
            std::vector<std::string> ExcludeGlobs;

            bool operator==(const FormatConfig&) const noexcept = default;
    };

    std::optional<BraceStyle> parseBraceStyle(std::string_view Text) noexcept;
    std::string_view braceStyleName(BraceStyle Style) noexcept;
    std::optional<NewlineStyle> parseNewlineStyle(std::string_view Text) noexcept;
    std::string_view newlineStyleName(NewlineStyle Style) noexcept;
} // namespace ink::toolchain::fmt

#endif
