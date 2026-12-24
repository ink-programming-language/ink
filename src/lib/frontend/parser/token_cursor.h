#ifndef INK_LIB_FRONTEND_PARSER_TOKEN_CURSOR_H
#define INK_LIB_FRONTEND_PARSER_TOKEN_CURSOR_H

#include "ink/core/name/name.h"
#include "ink/core/numeric/numeric_literal.h"
#include "ink/core/source/source_range.h"
#include "ink/frontend/ast/ast_quote.h"
#include "ink/frontend/tokenizer/token.h"
#include "ink/frontend/tokenizer/tokenizer.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

namespace ink::frontend::ast
{
    class ASTContext;
} // namespace ink::frontend::ast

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
            const ast::Expr* Inner = nullptr;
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
    // 2. Indexed replay borrowing QuoteToken payloads with pre-parsed SpliceExpr/DynamicIdent
    //    placeholders, multi-stage '$' stripping, and PrePruneOrdinal propagation;
    // 3. Shared read-only lookahead via LookaheadScanner across direct and replay streams;
    // 4. Physical adjacency checks via SourceRange half-open endpoints.
    class TokenCursor final
    {
        public:
            class LookaheadScanner final
            {
                public:
                    LookaheadScanner(const TokenCursor& Owner, std::size_t StartRawIndex) noexcept
                        : Owner(&Owner),
                          RawIndex(StartRawIndex)
                    {
                    }

                    CursorItem peekItem() const noexcept
                    {
                        return Owner->itemAtRawIndex(RawIndex);
                    }

                    bool isRawToken(tokenizer::TokenKind Kind) const noexcept
                    {
                        return !Owner->isPreparsedPlaceholderAtRawIndex(RawIndex) && Owner->tokenAtRawIndex(RawIndex).is(Kind);
                    }

                    bool isPreparsedPlaceholder() const noexcept
                    {
                        return Owner->isPreparsedPlaceholderAtRawIndex(RawIndex);
                    }

                    bool atEnd() const noexcept
                    {
                        return peekItem().isToken(tokenizer::TokenKind::EndOfFile);
                    }

                    void advanceRaw(std::size_t Steps = 1U) noexcept
                    {
                        const std::size_t Limit = Owner->streamSize();
                        RawIndex = RawIndex < Limit && Steps < Limit - RawIndex ? RawIndex + Steps : Limit;
                    }

                    bool skipBalancedDelimiter() noexcept
                    {
                        const std::optional<std::size_t> After = Owner->skipBalancedDelimiterAtRawIndex(RawIndex);
                        if (!After.has_value())
                        {
                            return false;
                        }
                        RawIndex = *After;
                        return true;
                    }

                private:
                    const TokenCursor* Owner;
                    std::size_t RawIndex;
            };

            explicit TokenCursor(const tokenizer::TokenBuffer& Buffer);
            TokenCursor(std::span<const tokenizer::Token> Tokens, std::string_view SourceText, std::shared_ptr<const tokenizer::TokenPayloadArena> Payloads = {});

            static TokenCursor fromQuoteTokens(std::span<const ast::QuoteToken> QuoteTokens, core::SourceRange ContainerSpan, std::uint32_t SubstitutionOwner);

            // Token references remain stable across advancement. The direct input and
            // replay arena must outlive the cursor and any references borrowed from it.
            const tokenizer::Token& peek(std::size_t Offset = 0) const noexcept;
            CursorItem peekItem(std::size_t Offset = 0) const noexcept;
            bool isRawToken(tokenizer::TokenKind Kind, std::size_t Offset = 0) const noexcept;
            LookaheadScanner lookahead(std::size_t Offset = 0) const noexcept;
            const tokenizer::Token& advance() noexcept;
            // Recovery skips a complete interpolation, including its delimiters, if balanced.
            void discardItem() noexcept;
            const tokenizer::Token& previous() const noexcept;

            bool atEnd() const noexcept;
            bool isPreparsedPlaceholder(std::size_t Offset = 0) const noexcept;
            PreparsedPlaceholderInfo consumePreparsedPlaceholder() noexcept;

            std::string_view currentRaw() const noexcept;
            std::string_view previousRaw() const noexcept;

            core::Name previousIdentifierName(ast::ASTContext& Ast) const;
            core::NumericBase previousNumericBase() const noexcept;
            std::optional<std::pair<std::string_view, tokenizer::StringMode>> previousStringInfo() const noexcept;
            std::optional<std::pair<char32_t, bool>> previousCharInfo() const noexcept;

            static bool areAdjacent(const tokenizer::Token& Left, const tokenizer::Token& Right) noexcept;
            static bool areAdjacent(core::SourceRange Left, core::SourceRange Right) noexcept;

            // Monotonic position for detecting stalled recovery loops.
            std::size_t progressStamp() const noexcept;

        private:
            static constexpr std::uint32_t InvalidPlaceholderIndex = 0xFFFF'FFFFU;

            struct ReplayEntry
            {
                    tokenizer::Token TokenValue;
                    const ast::QuoteRawToken* RawQuote = nullptr;
                    std::uint32_t PlaceholderIndex = InvalidPlaceholderIndex;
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

            std::span<const tokenizer::Token> DirectTokens;
            std::string_view SourceText;
            std::shared_ptr<const tokenizer::TokenPayloadArena> Payloads;
            std::vector<ReplayEntry> ReplayEntries;
            std::vector<PreparsedPlaceholderInfo> Placeholders;
            // The immutable stream needs this index only after a failed delimiter scan.
            mutable std::vector<bool> UnmatchedOpeners;
            bool IsReplay = false;
            std::size_t Position = 0;
            std::optional<std::size_t> PreviousIndex;
            tokenizer::Token EofSentinel;
    };
} // namespace ink::frontend::parser

#endif
