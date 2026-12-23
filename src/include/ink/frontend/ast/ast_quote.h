#ifndef INK_FRONTEND_AST_AST_QUOTE_H
#define INK_FRONTEND_AST_AST_QUOTE_H

#include "ink/core/config/numeric_literal.h"
#include "ink/core/name/name.h"
#include "ink/core/source/source_range.h"
#include "ink/frontend/ast/ast_common.h"
#include "ink/frontend/tokenizer/token.h"

#include <cstdint>
#include <span>
#include <string_view>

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

    // Trivially destructible snapshot of a lexical token inside a quote template.
    // Owns all text payloads through ASTContext/NamePool so it can be replayed independently of TokenizedBuffer.
    struct QuoteRawToken
    {
            tokenizer::TokenKind Kind = tokenizer::TokenKind::EndOfFile;
            core::SourceRange Span;
            std::uint32_t PrePruneOrdinal = tokenizer::Token::InvalidPrePruneOrdinal;
            core::Name Identifier = core::NAME_None;
            core::NumericBase NumericBase = core::NumericBase::Decimal;
            std::string_view NumericRaw;
            tokenizer::StringMode StringMode = tokenizer::StringMode::EscapedSingleLine;
            std::string_view StringDecoded;
            char32_t CharValue = 0;
            bool CharRaw = false;
    };

    struct QuoteToken
    {
            QuoteTokenKind Kind = QuoteTokenKind::RawToken;
            core::SourceRange Span;
            QuoteRawToken Raw;
            Expr* Splice = nullptr;
            bool IsDynamicIdent = false;
            std::uint32_t DollarCount = 0;
            QuoteDelimiterKind Delimiter = QuoteDelimiterKind::Brace;
            core::SourceRange OpenSpan;
            core::SourceRange CloseSpan;
            std::uint32_t PrePruneOrdinal = tokenizer::Token::InvalidPrePruneOrdinal;
            std::uint32_t OpenPrePruneOrdinal = tokenizer::Token::InvalidPrePruneOrdinal;
            std::uint32_t ClosePrePruneOrdinal = tokenizer::Token::InvalidPrePruneOrdinal;
            std::span<const QuoteToken> Children;
    };

    std::string_view quoteTokenKindName(QuoteTokenKind Kind) noexcept;
    std::string_view quoteDelimiterKindName(QuoteDelimiterKind Kind) noexcept;
} // namespace ink::frontend::ast

#endif
