#ifndef INK_FRONTEND_AST_AST_QUOTE_H
#define INK_FRONTEND_AST_AST_QUOTE_H

#include "ink/core/name/name.h"
#include "ink/core/numeric/numeric_literal.h"
#include "ink/core/source/source_range.h"
#include "ink/core/support/macro_utils.h"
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
            const Expr* Inner = nullptr;
            core::SourceRange DollarSpan;
            std::uint32_t PrePruneOrdinal = tokenizer::Token::InvalidPrePruneOrdinal;
            QuoteSubstitution Substitution;
            bool IsDynamicIdent = false;
    };

    class QuoteToken;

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

    class QuoteToken final
    {
        public:
            constexpr QuoteToken() noexcept = default;

            constexpr QuoteTokenKind kind() const noexcept
            {
                return Kind;
            }

            constexpr core::SourceRange span() const noexcept
            {
                return Span;
            }

            constexpr const QuoteTokenPayload& payload() const noexcept
            {
                return Payload;
            }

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
                return QuoteToken(QuoteTokenKind::RawToken, SpanValue, Raw);
            }

            static constexpr QuoteToken makePlaceholder(QuoteTokenKind TokenKind, core::SourceRange SpanValue, QuotePlaceholderPayload Info) noexcept
            {
                INK_CHECK(TokenKind == QuoteTokenKind::Splice || TokenKind == QuoteTokenKind::DynamicIdent || TokenKind == QuoteTokenKind::Substitution);
                if (TokenKind == QuoteTokenKind::Splice)
                {
                    Info.IsDynamicIdent = false;
                    Info.Substitution = {};
                }
                else if (TokenKind == QuoteTokenKind::DynamicIdent)
                {
                    Info.IsDynamicIdent = true;
                    Info.Substitution = {};
                }
                return QuoteToken(TokenKind, SpanValue, Info);
            }

            static constexpr QuoteToken makeGroup(QuoteTokenKind TokenKind, core::SourceRange SpanValue, QuoteGroupPayload Info) noexcept
            {
                INK_CHECK(TokenKind == QuoteTokenKind::SpliceBraceGroup || TokenKind == QuoteTokenKind::EscapedSpliceGroup || TokenKind == QuoteTokenKind::DelimitedGroup);
                if (TokenKind == QuoteTokenKind::SpliceBraceGroup)
                {
                    Info.Delimiter = QuoteDelimiterKind::Brace;
                    Info.IsDynamicIdent = false;
                }
                else if (TokenKind == QuoteTokenKind::EscapedSpliceGroup)
                {
                    Info.Delimiter = QuoteDelimiterKind::Paren;
                }
                else if (TokenKind == QuoteTokenKind::DelimitedGroup)
                {
                    Info.DollarCount = 0U;
                    Info.IsDynamicIdent = false;
                }
                return QuoteToken(TokenKind, SpanValue, Info);
            }

        private:
            constexpr QuoteToken(QuoteTokenKind TokenKind, core::SourceRange SpanValue, QuoteTokenPayload PayloadValue) noexcept
                : Kind(TokenKind),
                  Span(SpanValue),
                  Payload(PayloadValue)
            {
            }

            QuoteTokenKind Kind = QuoteTokenKind::RawToken;
            core::SourceRange Span;
            QuoteTokenPayload Payload;
    };

    static_assert(std::is_trivially_destructible_v<QuoteToken>);
    static_assert(sizeof(QuoteToken) <= 72);

    struct QuoteDelimiterSpec
    {
            QuoteDelimiterKind Kind;
            std::string_view Name;
            tokenizer::TokenKind OpenToken;
            tokenizer::TokenKind CloseToken;
    };

    inline constexpr QuoteDelimiterSpec QuoteDelimiterSpecs[] = {
        {QuoteDelimiterKind::Brace, "{}", tokenizer::TokenKind::LBrace, tokenizer::TokenKind::RBrace},
        {QuoteDelimiterKind::Paren, "()", tokenizer::TokenKind::LParen, tokenizer::TokenKind::RParen},
        {QuoteDelimiterKind::Bracket, "[]", tokenizer::TokenKind::LBracket, tokenizer::TokenKind::RBracket},
    };

    constexpr std::optional<QuoteDelimiterSpec> describeQuoteDelimiter(QuoteDelimiterKind Kind) noexcept
    {
        for (const QuoteDelimiterSpec& Spec : QuoteDelimiterSpecs)
        {
            if (Spec.Kind == Kind)
            {
                return Spec;
            }
        }
        return std::nullopt;
    }

    constexpr std::optional<QuoteDelimiterSpec> describeQuoteOpenToken(tokenizer::TokenKind OpenToken) noexcept
    {
        for (const QuoteDelimiterSpec& Spec : QuoteDelimiterSpecs)
        {
            if (Spec.OpenToken == OpenToken)
            {
                return Spec;
            }
        }
        return std::nullopt;
    }

    std::string_view quoteDelimiterKindName(QuoteDelimiterKind Kind) noexcept;

    // Iterative pre-order/post-order walker for QuoteToken trees.
    // Avoids host call-stack overflow on deeply nested delimited groups.
    // Depth semantics:
    //   - Top-level non-group tokens are yielded with Depth == 0, Closing == false.
    //   - Entering a group at nesting level d pushes that group before returning, so both the opening step
    //     (Closing == false) and its direct non-group children observe Depth == d + 1.
    //   - Leaving a group pops it before returning, so the closing step (Closing == true) observes Depth == d.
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
                    INK_RETURN_IF(Parents.empty(), std::nullopt);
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
