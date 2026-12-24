#ifndef INK_FRONTEND_AST_AST_QUOTE_H
#define INK_FRONTEND_AST_AST_QUOTE_H

#include "ink/core/name/name.h"
#include "ink/core/numeric/numeric_literal.h"
#include "ink/core/source/source_range.h"
#include "ink/frontend/ast/ast_common.h"
#include "ink/frontend/tokenizer/token.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>
#include <type_traits>
#include <variant>
#include <vector>

namespace ink::frontend::ast
{
    enum class QuoteTokenKind : std::uint8_t
    {
        RawToken,
        Splice,
        DynamicIdent,
        Substitution,
        SpliceBraceGroup,
        EscapedSpliceGroup,
        DelimitedGroup,
    };

    enum class QuoteDelimiterKind : std::uint8_t
    {
        Brace,
        Paren,
        Bracket,
    };

    struct QuoteNumericPayload
    {
            core::NumericBase Base = core::NumericBase::Decimal;
            std::string_view Raw;
    };

    struct QuoteStringPayload
    {
            tokenizer::StringMode Mode = tokenizer::StringMode::EscapedSingleLine;
            std::string_view Decoded;
    };

    struct QuoteCharPayload
    {
            char32_t Value = 0;
            bool Raw = false;
    };

    using QuoteRawPayload = std::variant<std::monostate, core::Name, QuoteNumericPayload, QuoteStringPayload, QuoteCharPayload>;

    // Trivially destructible snapshot of a lexical token inside a quote template.
    // Owns all text payloads through ASTContext/NamePool so it can be replayed independently of TokenizedBuffer.
    struct QuoteRawToken
    {
            tokenizer::TokenKind Kind = tokenizer::TokenKind::EndOfFile;
            std::uint32_t PrePruneOrdinal = tokenizer::Token::InvalidPrePruneOrdinal;
            QuoteRawPayload Payload;
    };

    struct QuotePlaceholderPayload
    {
            Expr* Splice = nullptr;
            core::SourceRange DollarSpan;
            std::uint32_t PrePruneOrdinal = tokenizer::Token::InvalidPrePruneOrdinal;
            bool IsDynamicIdent = false;
    };

    struct QuoteToken;

    struct QuoteGroupPayload
    {
            std::span<const QuoteToken> Children;
            core::SourceRange OpenSpan;
            core::SourceRange CloseSpan;
            std::uint32_t OpenPrePruneOrdinal = tokenizer::Token::InvalidPrePruneOrdinal;
            std::uint32_t ClosePrePruneOrdinal = tokenizer::Token::InvalidPrePruneOrdinal;
            std::uint32_t DollarCount = 0;
            QuoteDelimiterKind Delimiter = QuoteDelimiterKind::Brace;
            bool IsDynamicIdent = false;
    };

    using QuoteTokenPayload = std::variant<QuoteRawToken, QuotePlaceholderPayload, QuoteGroupPayload>;

    struct QuoteToken
    {
            QuoteTokenKind Kind = QuoteTokenKind::RawToken;
            core::SourceRange Span;
            QuoteTokenPayload Payload;

            constexpr const QuoteRawToken* raw() const noexcept
            {
                return std::get_if<QuoteRawToken>(&Payload);
            }

            constexpr const QuotePlaceholderPayload* placeholder() const noexcept
            {
                return std::get_if<QuotePlaceholderPayload>(&Payload);
            }

            constexpr const QuoteGroupPayload* group() const noexcept
            {
                return std::get_if<QuoteGroupPayload>(&Payload);
            }

            static constexpr QuoteToken makeRaw(core::SourceRange SpanValue, QuoteRawToken Raw) noexcept
            {
                return QuoteToken{QuoteTokenKind::RawToken, SpanValue, Raw};
            }

            static constexpr QuoteToken makePlaceholder(QuoteTokenKind TokenKind, core::SourceRange SpanValue, QuotePlaceholderPayload Info) noexcept
            {
                return QuoteToken{TokenKind, SpanValue, Info};
            }

            static constexpr QuoteToken makeGroup(QuoteTokenKind TokenKind, core::SourceRange SpanValue, QuoteGroupPayload Info) noexcept
            {
                return QuoteToken{TokenKind, SpanValue, Info};
            }
    };

    static_assert(std::is_trivially_destructible_v<QuoteToken>);
    static_assert(sizeof(QuoteToken) <= 72);

    std::string_view quoteDelimiterKindName(QuoteDelimiterKind Kind) noexcept;

    // Iterative pre-order/post-order walker for QuoteToken trees.
    // Avoids host call-stack overflow on deeply nested delimited groups.
    class QuoteTraversal final
    {
        public:
            struct Step
            {
                    const QuoteToken& Item;
                    std::size_t Depth;
                    bool Closing;
            };

            explicit QuoteTraversal(std::span<const QuoteToken> Tokens)
                : Remaining(Tokens)
            {
            }

            std::optional<Step> next()
            {
                if (Remaining.empty())
                {
                    if (Parents.empty())
                    {
                        return std::nullopt;
                    }
                    const Frame Parent = Parents.back();
                    Parents.pop_back();
                    Remaining = Parent.Siblings;
                    return Step{*Parent.Group, Parents.size(), true};
                }
                const QuoteToken& Item = Remaining.front();
                Remaining = Remaining.subspan(1);
                if (const auto* Group = Item.group())
                {
                    Parents.push_back({&Item, Remaining});
                    Remaining = Group->Children;
                }
                return Step{Item, Parents.size(), false};
            }

        private:
            struct Frame
            {
                    const QuoteToken* Group;
                    std::span<const QuoteToken> Siblings;
            };

            std::span<const QuoteToken> Remaining;
            std::vector<Frame> Parents;
    };
} // namespace ink::frontend::ast

#endif
