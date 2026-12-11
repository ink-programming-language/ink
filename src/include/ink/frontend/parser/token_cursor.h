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
    struct PreparsedSpliceInfo
    {
            ast::Expr* Inner = nullptr;
            std::uint32_t SubstitutionOwner = 0;
            std::uint32_t SubstitutionIndex = 0;
            core::SourceRange Span;
    };

    // Uniform token stream cursor supporting:
    // 1. Zero-copy traversal over normal preprocessed token slices;
    // 2. Replay of balanced QuoteToken trees with pre-parsed splice placeholders and multi-stage '$' stripping;
    // 3. Context-sensitive lexical splits for '??T' and chained tuple index access 't.0.1';
    // 4. Physical adjacency checks via SourceRange half-open endpoints.
    class TokenCursor final
    {
        public:
            TokenCursor(std::span<const tokenizer::Token> Tokens, std::string_view SourceText);

            static TokenCursor fromQuoteTokens(std::span<const ast::QuoteToken> QuoteTokens, core::SourceRange ContainerSpan, std::uint32_t SubstitutionOwner);

            const tokenizer::Token& peek(std::size_t Offset = 0) const noexcept;
            const tokenizer::Token& advance() noexcept;
            const tokenizer::Token& previous() const noexcept;

            bool atEnd() const noexcept;
            bool isPreparsedSplice(std::size_t Offset = 0) const noexcept;
            PreparsedSpliceInfo consumePreparsedSplice() noexcept;

            // Consumes '?' directly, or splits '??' into two synthetic '?' tokens by staging the second half.
            bool consumeNullableQuestion(core::SourceRange& OutSpan) noexcept;

            // Splits a decimal float literal without exponent (e.g., "0.1") into two integer tuple indices.
            bool trySplitDecimalTupleIndex(const tokenizer::Token& FloatToken, std::string_view& FirstDigits, core::SourceRange& FirstSpan, std::string_view& SecondDigits, core::SourceRange& SecondSpan) const noexcept;

            std::string_view raw(const tokenizer::Token& Entry) const noexcept;
            std::string_view currentRaw() const noexcept;

            static bool areAdjacent(const tokenizer::Token& Left, const tokenizer::Token& Right) noexcept;
            static bool areAdjacent(core::SourceRange Left, core::SourceRange Right) noexcept;

            // Monotonic progress token that advances even when consuming a split '?' token.
            std::size_t progressStamp() const noexcept;

            // Balanced read-only lookahead inside 'for (...)' to distinguish ForClassicHeader from ForInHeader.
            bool hasTopLevelSemicolonBeforeRParen() const noexcept;

        private:
            struct ReplayEntry
            {
                    tokenizer::Token TokenValue;
                    bool IsSplice = false;
                    PreparsedSpliceInfo SpliceInfo;
                    std::string_view NumericRaw;
            };

            explicit TokenCursor(std::vector<ReplayEntry> ReplayEntries);

            static void appendQuoteTokens(std::span<const ast::QuoteToken> QuoteTokens, std::vector<ReplayEntry>& Out, std::uint32_t SubstitutionOwner, std::uint32_t& NextSpliceIndex);

            const tokenizer::Token& tokenAtRawIndex(std::size_t RawIndex) const noexcept;

            std::span<const tokenizer::Token> DirectTokens;
            std::string_view SourceText;
            std::vector<ReplayEntry> ReplayEntries;
            bool IsReplay = false;
            std::size_t Position = 0;
            std::optional<tokenizer::Token> PendingSplitToken;
            tokenizer::Token LastConsumed;
            std::string_view LastNumericRaw;
            tokenizer::Token EofSentinel;
    };
} // namespace ink::frontend::parser

#endif
