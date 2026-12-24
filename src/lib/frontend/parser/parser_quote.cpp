#include "parser_internal.h"

namespace ink::frontend::parser::detail
{
    namespace
    {
        constexpr CloseDelimiterMask closeDelimiterMask(TokenKind Kind) noexcept
        {
            switch (Kind)
            {
            case TokenKind::RBrace:
                return CloseDelimiterMask::Brace;
            case TokenKind::RParen:
                return CloseDelimiterMask::Paren;
            case TokenKind::RBracket:
                return CloseDelimiterMask::Bracket;
            default:
                return CloseDelimiterMask::None;
            }
        }
    } // namespace

    ast::SpliceExpr* ParserImpl::makePreparsedSpliceExpr(const PreparsedPlaceholderInfo& Info)
    {
        return Ast.make<ast::SpliceExpr>(Info.Inner, Info.Span, Info.PrePruneOrdinal, Info.Substitution);
    }

    ast::DynamicIdentExpr* ParserImpl::makePreparsedDynamicIdentExpr(const PreparsedPlaceholderInfo& Info)
    {
        return Ast.make<ast::DynamicIdentExpr>(Info.Inner, Info.Span, Info.PrePruneOrdinal, Info.Substitution);
    }

    ast::QuoteExpr* ParserImpl::parseQuoteExpr()
    {
        RecursionScope Guard(*this, "quote expression");
        if (!Guard)
        {
            return Ast.make<ast::QuoteExpr>(nullptr, std::span<const ast::QuoteToken>{}, currentSpan());
        }
        const SourceLocation StartLoc = advance().Span.getBegin();
        ast::Expr* KindExpr = nullptr;
        if (check(TokenKind::LBracket))
        {
            const SourceRange BracketOpen = advance().Span;
            KindExpr = parseExpr();
            expectClosing(TokenKind::RBracket, BracketOpen);
        }
        const SourceRange BraceOpen = peek().Span;
        if (!expect(TokenKind::LBrace))
        {
            return Ast.make<ast::QuoteExpr>(KindExpr, std::span<const ast::QuoteToken>{}, spanFrom(StartLoc));
        }
        const std::span<const ast::QuoteToken> Tokens = parseQuoteTokenSequence(TokenKind::RBrace, CloseDelimiterMask::None);
        expectClosing(TokenKind::RBrace, BraceOpen);
        return Ast.make<ast::QuoteExpr>(KindExpr, Tokens, spanFrom(StartLoc));
    }

    std::span<const ast::QuoteToken> ParserImpl::parseQuoteTokenSequence(TokenKind StopKind, CloseDelimiterMask EnclosingCloses)
    {
        RecursionScope Guard(*this, "quote token tree");
        if (!Guard)
        {
            return {};
        }
        const CloseDelimiterMask ChildEnclosingCloses = EnclosingCloses | closeDelimiterMask(StopKind);
        std::vector<ast::QuoteToken> Items;
        while (!atEnd() && !check(StopKind))
        {
            if (Cursor.isPreparsedPlaceholder(0))
            {
                const PreparsedPlaceholderInfo Info = Cursor.consumePreparsedPlaceholder();
                const bool IsDyn = Info.Kind == PreparsedPlaceholderKind::DynamicIdent;
                ast::Expr* ExprNode = IsDyn ? static_cast<ast::Expr*>(makePreparsedDynamicIdentExpr(Info)) : static_cast<ast::Expr*>(makePreparsedSpliceExpr(Info));
                Items.push_back(ast::QuoteToken::makePlaceholder(ast::QuoteTokenKind::Substitution, Info.Span, ast::QuotePlaceholderPayload{ExprNode, Info.DollarSpan, Info.PrePruneOrdinal, IsDyn}));
                continue;
            }
            auto isRawToken = [this](TokenKind Kind) noexcept -> bool
            {
                return !Cursor.isPreparsedPlaceholder(0) && peek().is(Kind);
            };
            const Token& Current = peek();
            if (Current.is(TokenKind::Dollar))
            {
                const Token& FirstDollar = advance();
                if (!atEnd() && isRawToken(TokenKind::LParen))
                {
                    checkAdjacent(FirstDollar, peek(), "'$' and '(' must be adjacent in quote splice");
                    const SourceRange ParenOpen = advance().Span;
                    ast::Expr* Inner = parseExpr();
                    expectClosing(TokenKind::RParen, ParenOpen);
                    Items.push_back(ast::QuoteToken::makePlaceholder(ast::QuoteTokenKind::Splice, spanFrom(FirstDollar.Span.getBegin()), ast::QuotePlaceholderPayload{Inner, FirstDollar.Span, FirstDollar.PrePruneOrdinal, false}));
                }
                else if (!atEnd() && isRawToken(TokenKind::Hash))
                {
                    checkAdjacent(FirstDollar, peek(), "'$' and '#' must be adjacent in quote dynamic identifier");
                    const Token& HashToken = advance();
                    if (!atEnd() && isRawToken(TokenKind::LParen))
                    {
                        checkAdjacent(HashToken, peek(), "'#' and '(' must be adjacent in quote dynamic identifier");
                        const SourceRange ParenOpen = advance().Span;
                        ast::Expr* NameExpr = parseExpr();
                        expectClosing(TokenKind::RParen, ParenOpen);
                        Items.push_back(ast::QuoteToken::makePlaceholder(ast::QuoteTokenKind::DynamicIdent, spanFrom(FirstDollar.Span.getBegin()), ast::QuotePlaceholderPayload{NameExpr, FirstDollar.Span, FirstDollar.PrePruneOrdinal, true}));
                    }
                    else
                    {
                        reportExpected(tokenizer::describeTokenKind(TokenKind::LParen));
                    }
                }
                else if (!atEnd() && isRawToken(TokenKind::LBrace))
                {
                    checkAdjacent(FirstDollar, peek(), "'$' and '{' must be adjacent in quote splice block");
                    const Token& BraceToken = advance();
                    const SourceRange GroupOpen(FirstDollar.Span.getBegin(), BraceToken.Span.getEnd());
                    const std::span<const ast::QuoteToken> Children = parseQuoteTokenSequence(TokenKind::RBrace, ChildEnclosingCloses);
                    const bool Closed = expectClosing(TokenKind::RBrace, GroupOpen);
                    const SourceRange CloseSpan = Closed ? previous().Span : SourceRange{};
                    const std::uint32_t CloseOrdinal = Closed ? previous().PrePruneOrdinal : Token::InvalidPrePruneOrdinal;
                    Items.push_back(ast::QuoteToken::makeGroup(ast::QuoteTokenKind::SpliceBraceGroup, spanFrom(FirstDollar.Span.getBegin()), ast::QuoteGroupPayload{Children, GroupOpen, CloseSpan, FirstDollar.PrePruneOrdinal, CloseOrdinal, 0, ast::QuoteDelimiterKind::Brace, false}));
                }
                else if (!atEnd() && isRawToken(TokenKind::Dollar))
                {
                    std::uint32_t DollarCount = 1;
                    while (!atEnd() && isRawToken(TokenKind::Dollar))
                    {
                        checkAdjacent(previous(), peek(), "consecutive '$' escape characters must be adjacent");
                        advance();
                        ++DollarCount;
                    }
                    bool IsDynamicIdent = false;
                    if (!atEnd() && isRawToken(TokenKind::Hash))
                    {
                        checkAdjacent(previous(), peek(), "'$' escape sequence and '#' must be adjacent");
                        advance();
                        IsDynamicIdent = true;
                    }
                    if (!atEnd() && isRawToken(TokenKind::LParen))
                    {
                        checkAdjacent(previous(), peek(), IsDynamicIdent ? "'#' and '(' must be adjacent in escaped dynamic identifier" : "'$' escape sequence and '(' must be adjacent");
                        const Token& ParenToken = advance();
                        const SourceRange GroupOpen(FirstDollar.Span.getBegin(), ParenToken.Span.getEnd());
                        const std::span<const ast::QuoteToken> Children = parseQuoteTokenSequence(TokenKind::RParen, ChildEnclosingCloses);
                        const bool Closed = expectClosing(TokenKind::RParen, GroupOpen);
                        const SourceRange CloseSpan = Closed ? previous().Span : SourceRange{};
                        const std::uint32_t CloseOrdinal = Closed ? previous().PrePruneOrdinal : Token::InvalidPrePruneOrdinal;
                        Items.push_back(ast::QuoteToken::makeGroup(ast::QuoteTokenKind::EscapedSpliceGroup, spanFrom(FirstDollar.Span.getBegin()), ast::QuoteGroupPayload{Children, GroupOpen, CloseSpan, FirstDollar.PrePruneOrdinal, CloseOrdinal, DollarCount, ast::QuoteDelimiterKind::Paren, IsDynamicIdent}));
                    }
                    else
                    {
                        reportExpected(tokenizer::describeTokenKind(TokenKind::LParen));
                    }
                }
                else
                {
                    reportInvalidSyntax(FirstDollar.Span, "quote body", "'$' must be followed adjacently by '(', '#(', '{', or '$'");
                }
                continue;
            }
            if (Current.isOneOf(TokenKind::LBrace, TokenKind::LParen, TokenKind::LBracket))
            {
                const Token& OpenToken = advance();
                const ast::QuoteDelimiterKind DelimKind = OpenToken.is(TokenKind::LBrace) ? ast::QuoteDelimiterKind::Brace : (OpenToken.is(TokenKind::LParen) ? ast::QuoteDelimiterKind::Paren : ast::QuoteDelimiterKind::Bracket);
                const TokenKind MatchClose = OpenToken.is(TokenKind::LBrace) ? TokenKind::RBrace : (OpenToken.is(TokenKind::LParen) ? TokenKind::RParen : TokenKind::RBracket);
                const std::span<const ast::QuoteToken> Children = parseQuoteTokenSequence(MatchClose, ChildEnclosingCloses);
                const bool Closed = expectClosing(MatchClose, OpenToken.Span);
                const SourceRange CloseSpan = Closed ? previous().Span : SourceRange{};
                const std::uint32_t CloseOrdinal = Closed ? previous().PrePruneOrdinal : Token::InvalidPrePruneOrdinal;
                Items.push_back(ast::QuoteToken::makeGroup(ast::QuoteTokenKind::DelimitedGroup, spanFrom(OpenToken.Span.getBegin()), ast::QuoteGroupPayload{Children, OpenToken.Span, CloseSpan, OpenToken.PrePruneOrdinal, CloseOrdinal, 0, DelimKind, false}));
                continue;
            }
            if (Current.isOneOf(TokenKind::RBrace, TokenKind::RParen, TokenKind::RBracket))
            {
                if (hasCloseDelimiter(EnclosingCloses, closeDelimiterMask(Current.Kind)))
                {
                    break;
                }
                reportUnexpected("quote body");
                advance();
                continue;
            }
            const Token& RawTokenValue = advance();
            ast::QuoteRawToken Raw;
            Raw.Kind = RawTokenValue.Kind;
            Raw.PrePruneOrdinal = RawTokenValue.PrePruneOrdinal;
            if (RawTokenValue.is(TokenKind::Identifier))
            {
                Raw.Payload = internToken(RawTokenValue);
            }
            else if (RawTokenValue.isOneOf(TokenKind::IntegerLiteral, TokenKind::FloatLiteral))
            {
                core::NumericBase Base = core::NumericBase::Decimal;
                if (const auto* Info = std::get_if<tokenizer::NumericInfo>(&RawTokenValue.Payload))
                {
                    Base = Info->Base;
                }
                Raw.Payload = ast::QuoteNumericPayload{Base, Ast.copyString(Cursor.previousRaw())};
            }
            else if (RawTokenValue.is(TokenKind::StringLiteral))
            {
                const auto& Info = std::get<tokenizer::StringInfo>(RawTokenValue.Payload);
                Raw.Payload = ast::QuoteStringPayload{Info.Mode, Ast.copyString(Info.Decoded)};
            }
            else if (RawTokenValue.is(TokenKind::CharLiteral))
            {
                const auto& Info = std::get<tokenizer::CharInfo>(RawTokenValue.Payload);
                Raw.Payload = ast::QuoteCharPayload{Info.Value, Info.Raw};
            }
            Items.push_back(ast::QuoteToken::makeRaw(RawTokenValue.Span, Raw));
        }
        return Ast.copySpan(Items);
    }
} // namespace ink::frontend::parser::detail
