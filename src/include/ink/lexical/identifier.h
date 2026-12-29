#ifndef INK_LEXICAL_IDENTIFIER_H
#define INK_LEXICAL_IDENTIFIER_H

#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <string>
#include <string_view>

namespace ink::lexical
{
    enum class IdentifierErrorKind : std::uint8_t
    {
        Empty,
        InvalidSyntax,
        NormalizationFailed,
        StandaloneUnderscore,
        ReservedKeyword,
    };

    struct IdentifierError
    {
            IdentifierErrorKind Kind = IdentifierErrorKind::InvalidSyntax;
            std::string Message;
            std::string Canonical;
    };

    std::size_t xidContinueEnd(std::string_view Text, std::size_t Offset) noexcept;
    std::size_t identifierPrefixLength(std::string_view Text) noexcept;
    std::optional<std::size_t> lookupKeywordIndex(std::string_view Normalized) noexcept;
    bool isKeywordSpelling(std::string_view Normalized) noexcept;
    bool isReservedIdentifier(std::string_view Normalized) noexcept;
    std::expected<std::string, IdentifierError> normalizeIdentifierSegment(std::string_view Segment);

    inline constexpr bool isLineDocComment(std::string_view Raw) noexcept
    {
        return Raw.starts_with("///") && !Raw.starts_with("////");
    }

    inline constexpr bool isBlockDocComment(std::string_view Raw) noexcept
    {
        return Raw.starts_with("/**") && !Raw.starts_with("/***") && Raw != "/**/";
    }

    inline constexpr bool isDocCommentText(std::string_view Raw) noexcept
    {
        return isLineDocComment(Raw) || isBlockDocComment(Raw);
    }
} // namespace ink::lexical

#endif
