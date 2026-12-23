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
        return Ast.make<ast::SpliceExpr>(Info.Inner, Info.Span, Info.PrePruneOrdinal, Info.SubstitutionOwner, Info.SubstitutionIndex);
    }

    ast::DynamicIdentExpr* ParserImpl::makePreparsedDynamicIdentExpr(const PreparsedPlaceholderInfo& Info)
    {
        return Ast.make<ast::DynamicIdentExpr>(Info.Inner, Info.Span, Info.PrePruneOrdinal, Info.SubstitutionOwner, Info.SubstitutionIndex);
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
        const std::span<const ast::QuoteToken> Tokens = parseQuoteTokenSequence(TokenKind::RBrace, BraceOpen, CloseDelimiterMask::None);
        expectClosing(TokenKind::RBrace, BraceOpen);
        return Ast.make<ast::QuoteExpr>(KindExpr, Tokens, spanFrom(StartLoc));
    }

    std::span<const ast::QuoteToken> ParserImpl::parseQuoteTokenSequence(TokenKind StopKind, SourceRange OpenSpan, CloseDelimiterMask EnclosingCloses)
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
            const std::size_t Before = Cursor.progressStamp();
            if (Cursor.isPreparsedPlaceholder(0))
            {
                const PreparsedPlaceholderInfo Info = Cursor.consumePreparsedPlaceholder();
                ast::QuoteToken Entry;
                Entry.Kind = ast::QuoteTokenKind::Substitution;
                Entry.Span = Info.Span;
                Entry.OpenSpan = Info.DollarSpan;
                Entry.PrePruneOrdinal = Info.PrePruneOrdinal;
                if (Info.Kind == PreparsedPlaceholderKind::DynamicIdent)
                {
                    Entry.IsDynamicIdent = true;
                    Entry.Splice = makePreparsedDynamicIdentExpr(Info);
                }
                else
                {
                    Entry.IsDynamicIdent = false;
                    Entry.Splice = makePreparsedSpliceExpr(Info);
                }
                Items.push_back(Entry);
                continue;
            }
            auto isRawToken = [this](TokenKind Kind) noexcept -> bool
            {
                return !Cursor.isPreparsedPlaceholder(0) && peek().is(Kind);
            };
            const Token& Current = peek();
            if (Current.is(TokenKind::Dollar))
            {
                const Token FirstDollar = advance();
                if (!atEnd() && isRawToken(TokenKind::LParen))
                {
                    if (!TokenCursor::areAdjacent(FirstDollar, peek()))
                    {
                        reportAdjacency(SourceRange(FirstDollar.Span.getBegin(), peek().Span.getEnd()), "'$' and '(' must be adjacent in quote splice");
                    }
                    const SourceRange ParenOpen = advance().Span;
                    ast::Expr* Inner = parseExpr();
                    expectClosing(TokenKind::RParen, ParenOpen);
                    ast::QuoteToken Entry;
                    Entry.Kind = ast::QuoteTokenKind::Splice;
                    Entry.Span = spanFrom(FirstDollar.Span.getBegin());
                    Entry.OpenSpan = FirstDollar.Span;
                    Entry.PrePruneOrdinal = FirstDollar.PrePruneOrdinal;
                    Entry.Splice = Inner;
                    Items.push_back(Entry);
                }
                else if (!atEnd() && isRawToken(TokenKind::Hash))
                {
                    if (!TokenCursor::areAdjacent(FirstDollar, peek()))
                    {
                        reportAdjacency(SourceRange(FirstDollar.Span.getBegin(), peek().Span.getEnd()), "'$' and '#' must be adjacent in quote dynamic identifier");
                    }
                    const Token HashToken = advance();
                    if (!atEnd() && isRawToken(TokenKind::LParen))
                    {
                        if (!TokenCursor::areAdjacent(HashToken, peek()))
                        {
                            reportAdjacency(SourceRange(HashToken.Span.getBegin(), peek().Span.getEnd()), "'#' and '(' must be adjacent in quote dynamic identifier");
                        }
                        const SourceRange ParenOpen = advance().Span;
                        ast::Expr* NameExpr = parseExpr();
                        expectClosing(TokenKind::RParen, ParenOpen);
                        ast::QuoteToken Entry;
                        Entry.Kind = ast::QuoteTokenKind::DynamicIdent;
                        Entry.Span = spanFrom(FirstDollar.Span.getBegin());
                        Entry.OpenSpan = FirstDollar.Span;
                        Entry.PrePruneOrdinal = FirstDollar.PrePruneOrdinal;
                        Entry.Splice = NameExpr;
                        Items.push_back(Entry);
                    }
                    else
                    {
                        reportExpected(describeTokenKind(TokenKind::LParen));
                    }
                }
                else if (!atEnd() && isRawToken(TokenKind::LBrace))
                {
                    if (!TokenCursor::areAdjacent(FirstDollar, peek()))
                    {
                        reportAdjacency(SourceRange(FirstDollar.Span.getBegin(), peek().Span.getEnd()), "'$' and '{' must be adjacent in quote splice block");
                    }
                    const Token BraceToken = advance();
                    const SourceRange GroupOpen(FirstDollar.Span.getBegin(), BraceToken.Span.getEnd());
                    const std::span<const ast::QuoteToken> Children = parseQuoteTokenSequence(TokenKind::RBrace, GroupOpen, ChildEnclosingCloses);
                    const bool Closed = expectClosing(TokenKind::RBrace, GroupOpen);
                    const SourceRange CloseSpan = Closed ? previous().Span : SourceRange{};
                    const std::uint32_t CloseOrdinal = Closed ? previous().PrePruneOrdinal : Token::InvalidPrePruneOrdinal;
                    ast::QuoteToken Entry;
                    Entry.Kind = ast::QuoteTokenKind::SpliceBraceGroup;
                    Entry.Span = spanFrom(FirstDollar.Span.getBegin());
                    Entry.OpenSpan = GroupOpen;
                    Entry.CloseSpan = CloseSpan;
                    Entry.OpenPrePruneOrdinal = FirstDollar.PrePruneOrdinal;
                    Entry.ClosePrePruneOrdinal = CloseOrdinal;
                    Entry.Children = Children;
                    Items.push_back(Entry);
                }
                else if (!atEnd() && isRawToken(TokenKind::Dollar))
                {
                    std::uint32_t DollarCount = 1;
                    Token LastToken = FirstDollar;
                    while (!atEnd() && isRawToken(TokenKind::Dollar))
                    {
                        if (!TokenCursor::areAdjacent(LastToken, peek()))
                        {
                            reportAdjacency(SourceRange(LastToken.Span.getBegin(), peek().Span.getEnd()), "consecutive '$' escape characters must be adjacent");
                        }
                        LastToken = advance();
                        ++DollarCount;
                    }
                    bool IsDynamicIdent = false;
                    if (!atEnd() && isRawToken(TokenKind::Hash))
                    {
                        if (!TokenCursor::areAdjacent(LastToken, peek()))
                        {
                            reportAdjacency(SourceRange(LastToken.Span.getBegin(), peek().Span.getEnd()), "'$' escape sequence and '#' must be adjacent");
                        }
                        LastToken = advance();
                        IsDynamicIdent = true;
                    }
                    if (!atEnd() && isRawToken(TokenKind::LParen))
                    {
                        if (!TokenCursor::areAdjacent(LastToken, peek()))
                        {
                            reportAdjacency(SourceRange(LastToken.Span.getBegin(), peek().Span.getEnd()), IsDynamicIdent ? "'#' and '(' must be adjacent in escaped dynamic identifier" : "'$' escape sequence and '(' must be adjacent");
                        }
                        const Token ParenToken = advance();
                        const SourceRange GroupOpen(FirstDollar.Span.getBegin(), ParenToken.Span.getEnd());
                        const std::span<const ast::QuoteToken> Children = parseQuoteTokenSequence(TokenKind::RParen, GroupOpen, ChildEnclosingCloses);
                        const bool Closed = expectClosing(TokenKind::RParen, GroupOpen);
                        const SourceRange CloseSpan = Closed ? previous().Span : SourceRange{};
                        const std::uint32_t CloseOrdinal = Closed ? previous().PrePruneOrdinal : Token::InvalidPrePruneOrdinal;
                        ast::QuoteToken Entry;
                        Entry.Kind = ast::QuoteTokenKind::EscapedSpliceGroup;
                        Entry.Span = spanFrom(FirstDollar.Span.getBegin());
                        Entry.IsDynamicIdent = IsDynamicIdent;
                        Entry.DollarCount = DollarCount;
                        Entry.OpenSpan = GroupOpen;
                        Entry.CloseSpan = CloseSpan;
                        Entry.OpenPrePruneOrdinal = FirstDollar.PrePruneOrdinal;
                        Entry.ClosePrePruneOrdinal = CloseOrdinal;
                        Entry.Children = Children;
                        Items.push_back(Entry);
                    }
                    else
                    {
                        reportExpected(describeTokenKind(TokenKind::LParen));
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
                const Token OpenToken = advance();
                const ast::QuoteDelimiterKind DelimKind = OpenToken.is(TokenKind::LBrace) ? ast::QuoteDelimiterKind::Brace : (OpenToken.is(TokenKind::LParen) ? ast::QuoteDelimiterKind::Paren : ast::QuoteDelimiterKind::Bracket);
                const TokenKind MatchClose = OpenToken.is(TokenKind::LBrace) ? TokenKind::RBrace : (OpenToken.is(TokenKind::LParen) ? TokenKind::RParen : TokenKind::RBracket);
                const std::span<const ast::QuoteToken> Children = parseQuoteTokenSequence(MatchClose, OpenToken.Span, ChildEnclosingCloses);
                const bool Closed = expectClosing(MatchClose, OpenToken.Span);
                const SourceRange CloseSpan = Closed ? previous().Span : SourceRange{};
                const std::uint32_t CloseOrdinal = Closed ? previous().PrePruneOrdinal : Token::InvalidPrePruneOrdinal;
                ast::QuoteToken Entry;
                Entry.Kind = ast::QuoteTokenKind::DelimitedGroup;
                Entry.Span = spanFrom(OpenToken.Span.getBegin());
                Entry.Delimiter = DelimKind;
                Entry.OpenSpan = OpenToken.Span;
                Entry.CloseSpan = CloseSpan;
                Entry.OpenPrePruneOrdinal = OpenToken.PrePruneOrdinal;
                Entry.ClosePrePruneOrdinal = CloseOrdinal;
                Entry.Children = Children;
                Items.push_back(Entry);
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
            const Token RawTokenValue = advance();
            ast::QuoteRawToken Raw;
            Raw.Kind = RawTokenValue.Kind;
            Raw.Span = RawTokenValue.Span;
            Raw.PrePruneOrdinal = RawTokenValue.PrePruneOrdinal;
            if (RawTokenValue.is(TokenKind::Identifier))
            {
                Raw.Identifier = internToken(RawTokenValue);
            }
            else if (RawTokenValue.isOneOf(TokenKind::IntegerLiteral, TokenKind::FloatLiteral))
            {
                if (std::holds_alternative<tokenizer::NumericInfo>(RawTokenValue.Payload))
                {
                    Raw.NumericBase = std::get<tokenizer::NumericInfo>(RawTokenValue.Payload).Base;
                }
                Raw.NumericRaw = Ast.copyString(tokenRaw(RawTokenValue));
            }
            else if (RawTokenValue.is(TokenKind::StringLiteral))
            {
                const auto& Info = std::get<tokenizer::StringInfo>(RawTokenValue.Payload);
                Raw.StringMode = Info.Mode;
                Raw.StringDecoded = Ast.copyString(Info.Decoded);
            }
            else if (RawTokenValue.is(TokenKind::CharLiteral))
            {
                const auto& Info = std::get<tokenizer::CharInfo>(RawTokenValue.Payload);
                Raw.CharValue = Info.Value;
                Raw.CharRaw = Info.Raw;
            }
            ast::QuoteToken Entry;
            Entry.Kind = ast::QuoteTokenKind::RawToken;
            Entry.Span = RawTokenValue.Span;
            Entry.Raw = Raw;
            Items.push_back(Entry);
            if (Cursor.progressStamp() == Before)
            {
                advance();
            }
        }
        (void)OpenSpan;
        return Ast.copySpan(Items);
    }
} // namespace ink::frontend::parser::detail
