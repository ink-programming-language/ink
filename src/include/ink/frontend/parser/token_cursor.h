#ifndef INK_FRONTEND_PARSER_TOKEN_CURSOR_H
#define INK_FRONTEND_PARSER_TOKEN_CURSOR_H

#include "ink/core/source/source_range.h"
#include "ink/frontend/ast/ast_quote.h"
#include "ink/frontend/tokenizer/token.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

namespace ink::frontend::parser
{
    enum class PreparsedPlaceholderKind : std::uint8_t
    {
        SpliceExpr,
        DynamicIdent,
    };

    struct PreparsedPlaceholderInfo
    {
            PreparsedPlaceholderKind Kind = PreparsedPlaceholderKind::SpliceExpr;
            ast::Expr* Inner = nullptr;
            ast::QuoteSubstitution Substitution;
            std::uint32_t PrePruneOrdinal = tokenizer::Token::InvalidPrePruneOrdinal;
            core::SourceRange DollarSpan;
            core::SourceRange Span;
    };

    enum class CursorItemKind : std::uint8_t
    {
        Token,
        SpliceExpr,
        DynamicIdent,
    };

    struct CursorItem
    {
            CursorItemKind Kind = CursorItemKind::Token;
            tokenizer::TokenKind TokenKindValue = tokenizer::TokenKind::EndOfFile;
            core::SourceRange Span;

            constexpr bool isToken() const noexcept
            {
                return Kind == CursorItemKind::Token;
            }

            constexpr bool isToken(tokenizer::TokenKind Expected) const noexcept
            {
                return Kind == CursorItemKind::Token && TokenKindValue == Expected;
            }

            constexpr bool isSpliceExpr() const noexcept
            {
                return Kind == CursorItemKind::SpliceExpr;
            }

            constexpr bool isDynamicIdent() const noexcept
            {
                return Kind == CursorItemKind::DynamicIdent;
            }
    };

    // Uniform token stream cursor supporting:
    // 1. Zero-copy traversal over normal preprocessed token slices;
    // 2. Replay of balanced QuoteToken trees with pre-parsed SpliceExpr/DynamicIdent placeholders,
    //    multi-stage '$' stripping, and PrePruneOrdinal propagation;
    // 3. Shared read-only lookahead across direct and replay streams (peekItem, peekAfterDeclName,
    //    balanced semicolon probing, and InstanceMethodName qualifier probing);
    // 4. Physical adjacency checks via SourceRange half-open endpoints.
    class TokenCursor final
    {
        public:
            TokenCursor(std::span<const tokenizer::Token> Tokens, std::string_view SourceText);

            static TokenCursor fromQuoteTokens(std::span<const ast::QuoteToken> QuoteTokens, core::SourceRange ContainerSpan, std::uint32_t SubstitutionOwner);

            // Token references remain stable across advancement. The direct input and
            // replay arena must outlive the cursor and any references borrowed from it.
            const tokenizer::Token& peek(std::size_t Offset = 0) const noexcept;
            CursorItem peekItem(std::size_t Offset = 0) const noexcept;
            std::optional<CursorItem> peekAfterDeclName(std::size_t Offset = 0) const noexcept;
            const tokenizer::Token& advance() noexcept;
            const tokenizer::Token& previous() const noexcept;

            bool atEnd() const noexcept;
            bool isPreparsedPlaceholder(std::size_t Offset = 0) const noexcept;
            PreparsedPlaceholderInfo consumePreparsedPlaceholder() noexcept;

            std::string_view currentRaw() const noexcept;
            std::string_view previousRaw() const noexcept;

            static bool areAdjacent(const tokenizer::Token& Left, const tokenizer::Token& Right) noexcept;
            static bool areAdjacent(core::SourceRange Left, core::SourceRange Right) noexcept;

            // Monotonic position for detecting stalled recovery loops.
            std::size_t progressStamp() const noexcept;

            // Balanced read-only lookahead inside 'for (...)', 'if (...)', 'elif (...)', and 'switch (...)' to detect top-level ';'.
            bool hasTopLevelSemicolonBeforeRParen() const noexcept;

            // Balanced read-only lookahead for InstanceMethodName: checks whether a NamedType/ParenType head is followed by a top-level '.'.
            bool hasInstanceMethodQualifierDot() const noexcept;

            // Balanced read-only lookahead after a TypeMemberSegment DeclName: checks whether optional TypeSegmentSuffix* are followed by '.'.
            bool hasDotAfterTypeSegmentSuffixes() const noexcept;

        private:
            static constexpr std::uint32_t InvalidPlaceholderIndex = 0xFFFF'FFFFU;

            struct ReplayEntry
            {
                    tokenizer::Token TokenValue;
                    std::uint32_t PlaceholderIndex = InvalidPlaceholderIndex;
                    std::string_view RawSpelling;
            };

            TokenCursor(std::vector<ReplayEntry> ReplayEntries, std::vector<PreparsedPlaceholderInfo> Placeholders);

            static void appendQuoteTokens(std::span<const ast::QuoteToken> QuoteTokens, std::vector<ReplayEntry>& Out, std::vector<PreparsedPlaceholderInfo>& Placeholders, std::uint32_t SubstitutionOwner, std::uint32_t& NextSubstitutionIndex);

            std::size_t streamSize() const noexcept;
            std::size_t lookaheadIndex(std::size_t Offset) const noexcept;
            std::string_view rawAt(std::size_t RawIndex) const noexcept;
            const tokenizer::Token& tokenAtRawIndex(std::size_t RawIndex) const noexcept;
            bool isPreparsedPlaceholderAtRawIndex(std::size_t RawIndex) const noexcept;
            CursorItem itemAtRawIndex(std::size_t RawIndex) const noexcept;
            std::optional<std::size_t> skipBalancedDelimiterAtRawIndex(std::size_t RawIndex) const noexcept;
            std::optional<std::size_t> skipDeclNameAtRawIndex(std::size_t RawIndex) const noexcept;
            std::optional<std::size_t> skipTypeSegmentSuffixesAtRawIndex(std::size_t RawIndex) const noexcept;

            std::span<const tokenizer::Token> DirectTokens;
            std::string_view SourceText;
            std::vector<ReplayEntry> ReplayEntries;
            std::vector<PreparsedPlaceholderInfo> Placeholders;
            bool IsReplay = false;
            std::size_t Position = 0;
            std::optional<std::size_t> PreviousIndex;
            tokenizer::Token EofSentinel;
    };
} // namespace ink::frontend::parser

#endif
