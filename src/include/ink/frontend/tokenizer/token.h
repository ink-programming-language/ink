#ifndef INK_FRONTEND_TOKENIZER_TOKEN_H
#define INK_FRONTEND_TOKENIZER_TOKEN_H

#include "ink/core/numeric/numeric_literal.h"
#include "ink/core/source/source_range.h"

#include <cstdint>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>

namespace ink::frontend::tokenizer
{
    inline constexpr const char* UnicodeVersion = "15.1.0";

    enum class TokenKind : std::uint8_t
    {
#define INK_TOKEN(Name, DisplayName) Name,
#define INK_KEYWORD(Name, DisplayName, Spelling) Name,
#define INK_SYMBOL(Name, DisplayName, Spelling) Name,
#define INK_DIRECTIVE(Name, DisplayName, Spelling) Name,
#include "ink/frontend/tokenizer/token.def"
#undef INK_DIRECTIVE
#undef INK_SYMBOL
#undef INK_KEYWORD
#undef INK_TOKEN
    };

    enum class StringMode : std::uint8_t
    {
        EscapedSingleLine = 0,
        RawSingleLine = 1,
        EscapedMultiline = 2,
        RawMultiline = 3,
    };

    struct Token
    {
            static constexpr std::uint32_t InvalidPrePruneOrdinal = std::numeric_limits<std::uint32_t>::max();
            static constexpr std::uint8_t HasSidePayloadFlag = 0x80U;
            static constexpr std::uint8_t RawCharFlag = 0x01U;
            static constexpr std::uint8_t FlagValueMask = static_cast<std::uint8_t>(~HasSidePayloadFlag);

            TokenKind Kind = TokenKind::EndOfFile;
            std::uint8_t Flags = 0;
            core::SourceRange Span;
            std::uint32_t PrePruneOrdinal = InvalidPrePruneOrdinal;
            std::uint32_t Payload = 0;

            static constexpr std::uint8_t makeNumericFlags(core::NumericBase Base) noexcept
            {
                return static_cast<std::uint8_t>(Base) & FlagValueMask;
            }

            static constexpr std::uint8_t makeStringFlags(StringMode Mode, bool HasSidePayload) noexcept
            {
                return static_cast<std::uint8_t>((static_cast<std::uint8_t>(Mode) & FlagValueMask) | (HasSidePayload ? HasSidePayloadFlag : 0U));
            }

            static constexpr std::uint8_t makeCharFlags(bool Raw) noexcept
            {
                return Raw ? RawCharFlag : 0U;
            }

            constexpr bool is(TokenKind Expected) const noexcept
            {
                return Kind == Expected;
            }

            template <typename... Kinds>
            constexpr bool isOneOf(Kinds... Expected) const noexcept
            {
                static_assert(sizeof...(Kinds) != 0, "At least one token kind is required");
                return (is(Expected) || ...);
            }

            constexpr core::SourceLocation getLocation() const noexcept
            {
                return Span.getBegin();
            }

            constexpr core::SourceRange getSourceRange() const noexcept
            {
                return Span;
            }

            constexpr std::size_t getLength() const noexcept
            {
                return Span.isValid() ? Span.size() : 0U;
            }

            constexpr bool hasSidePayload() const noexcept
            {
                return (Flags & HasSidePayloadFlag) != 0U;
            }

            constexpr std::uint32_t payloadIndex() const noexcept
            {
                return Payload;
            }

            constexpr core::NumericBase numericBase() const noexcept
            {
                switch (Flags & FlagValueMask)
                {
                case static_cast<std::uint8_t>(core::NumericBase::Binary):
                    return core::NumericBase::Binary;
                case static_cast<std::uint8_t>(core::NumericBase::Octal):
                    return core::NumericBase::Octal;
                case static_cast<std::uint8_t>(core::NumericBase::Hexadecimal):
                    return core::NumericBase::Hexadecimal;
                default:
                    return core::NumericBase::Decimal;
                }
            }

            constexpr StringMode stringMode() const noexcept
            {
                const std::uint8_t Value = Flags & FlagValueMask;
                return Value <= static_cast<std::uint8_t>(StringMode::RawMultiline) ? static_cast<StringMode>(Value) : StringMode::EscapedSingleLine;
            }

            constexpr char32_t charValue() const noexcept
            {
                return Kind == TokenKind::CharLiteral ? static_cast<char32_t>(Payload) : char32_t{0};
            }

            constexpr bool charIsRaw() const noexcept
            {
                return Kind == TokenKind::CharLiteral && (Flags & RawCharFlag) != 0U;
            }
    };

    static_assert(std::is_trivially_copyable_v<Token>, "Token must remain trivially copyable");
    static_assert(sizeof(Token) <= 24U, "Token must remain compact");
    static_assert(core::SourceLocation::MaxByteOffset < Token::InvalidPrePruneOrdinal, "PrePruneOrdinal must never collide with InvalidPrePruneOrdinal");

    const char* tokenKindName(TokenKind Kind) noexcept;
    std::string_view tokenSpelling(TokenKind Kind) noexcept;
    std::string describeTokenKind(TokenKind Kind);
    bool isKeyword(TokenKind Kind) noexcept;
    bool isSymbol(TokenKind Kind) noexcept;
    bool isDirective(TokenKind Kind) noexcept;
    // Match IDENT_RAW without registering source or interpreting whitespace and comments.
    std::size_t identifierPrefixLength(std::string_view Text) noexcept;
    TokenKind classifyIdentifier(std::string_view Normalized) noexcept;
    std::optional<TokenKind> lookupKeyword(std::string_view Spelling) noexcept;
    std::optional<TokenKind> lookupSymbol(std::string_view Spelling) noexcept;
    std::optional<TokenKind> lookupDirective(std::string_view Spelling) noexcept;
    std::optional<TokenKind> matchSymbolPrefix(std::string_view Source) noexcept;
} // namespace ink::frontend::tokenizer

#endif
