#include "parser_internal.h"

#include "ink/core/support/macro_utils.h"

namespace ink::frontend::parser::detail
{
    enum class CloseDelimiterMask : std::uint8_t
    {
        None = 0,
        Brace = 1U << 0U,
        Paren = 1U << 1U,
        Bracket = 1U << 2U,
    };

    namespace
    {
        constexpr CloseDelimiterMask operator|(CloseDelimiterMask Left, CloseDelimiterMask Right) noexcept
        {
            return static_cast<CloseDelimiterMask>(static_cast<std::uint8_t>(Left) | static_cast<std::uint8_t>(Right));
        }

        constexpr bool hasCloseDelimiter(CloseDelimiterMask Mask, CloseDelimiterMask Flag) noexcept
        {
            return (static_cast<std::uint8_t>(Mask) & static_cast<std::uint8_t>(Flag)) != 0U;
        }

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

    ast::QuoteExpr* ParserImpl::parseQuoteExpr()
    {
        RecursionScope Guard(*this, "quote expression");
        INK_RETURN_IF(!Guard, Ast.make<ast::QuoteExpr>(nullptr, std::span<const ast::QuoteToken>{}, currentSpan()));
        const SourceLocation StartLoc = advance().Span.getBegin();
        ast::Expr* KindExpr = nullptr;
        if (check(TokenKind::LBracket))
        {
            KindExpr = parseBracketedExpr();
        }
        const SourceRange BraceOpen = peek().Span;
        INK_RETURN_IF(!expect(TokenKind::LBrace), Ast.make<ast::QuoteExpr>(KindExpr, std::span<const ast::QuoteToken>{}, spanFrom(StartLoc)));
        const std::span<const ast::QuoteToken> Tokens = parseQuoteTokenSequence(TokenKind::RBrace, CloseDelimiterMask::None);
        expectClosing(TokenKind::RBrace, BraceOpen);
        return Ast.make<ast::QuoteExpr>(KindExpr, Tokens, spanFrom(StartLoc));
    }

    std::span<const ast::QuoteToken> ParserImpl::parseQuoteTokenSequence(TokenKind StopKind, CloseDelimiterMask EnclosingCloses)
    {
        RecursionScope Guard(*this, "quote token tree");
        INK_RETURN_IF(!Guard, {});
        const CloseDelimiterMask ChildEnclosingCloses = EnclosingCloses | closeDelimiterMask(StopKind);
        std::vector<ast::QuoteToken> Items;
        while (!atEnd() && !check(StopKind))
        {
            if (Cursor.isPreparsedPlaceholder())
            {
                const auto [Payload, Span] = Cursor.consumePreparsedPlaceholder();
                Items.push_back(ast::QuoteToken::makePlaceholder(ast::QuoteTokenKind::Substitution, Span, Payload));
                continue;
            }
            const Token& Current = peek();
            if (Current.is(TokenKind::Dollar))
            {
                const Token& FirstDollar = advance();
                const bool IsDynamicIdent = Cursor.isRawToken(TokenKind::Hash);
                if (IsDynamicIdent || Cursor.isRawToken(TokenKind::LParen))
                {
                    if (const auto Inner = parseRawInterpolationBody(FirstDollar, IsDynamicIdent, IsDynamicIdent ? "quote dynamic identifier" : "quote splice"))
                    {
                        const auto Kind = IsDynamicIdent ? ast::QuoteTokenKind::DynamicIdent : ast::QuoteTokenKind::Splice;
                        Items.push_back(ast::QuoteToken::makePlaceholder(Kind, spanFrom(FirstDollar.Span.getBegin()), ast::QuotePlaceholderPayload{*Inner, FirstDollar.Span, FirstDollar.PrePruneOrdinal, {}, IsDynamicIdent}));
                    }
                }
                else if (Cursor.isRawToken(TokenKind::LBrace))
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
                else if (Cursor.isRawToken(TokenKind::Dollar))
                {
                    std::uint32_t DollarCount = 1;
                    while (Cursor.isRawToken(TokenKind::Dollar))
                    {
                        checkAdjacent(previous(), peek(), "consecutive '$' escape characters must be adjacent");
                        advance();
                        ++DollarCount;
                    }
                    const bool IsEscapedDynamicIdent = Cursor.isRawToken(TokenKind::Hash);
                    if (IsEscapedDynamicIdent)
                    {
                        checkAdjacent(previous(), peek(), "'$' escape sequence and '#' must be adjacent");
                        advance();
                    }
                    if (Cursor.isRawToken(TokenKind::LParen))
                    {
                        checkAdjacent(previous(), peek(), IsEscapedDynamicIdent ? "'#' and '(' must be adjacent in escaped dynamic identifier" : "'$' escape sequence and '(' must be adjacent");
                        const Token& ParenToken = advance();
                        const SourceRange GroupOpen(FirstDollar.Span.getBegin(), ParenToken.Span.getEnd());
                        const std::span<const ast::QuoteToken> Children = parseQuoteTokenSequence(TokenKind::RParen, ChildEnclosingCloses);
                        const bool Closed = expectClosing(TokenKind::RParen, GroupOpen);
                        const SourceRange CloseSpan = Closed ? previous().Span : SourceRange{};
                        const std::uint32_t CloseOrdinal = Closed ? previous().PrePruneOrdinal : Token::InvalidPrePruneOrdinal;
                        Items.push_back(ast::QuoteToken::makeGroup(ast::QuoteTokenKind::EscapedSpliceGroup, spanFrom(FirstDollar.Span.getBegin()), ast::QuoteGroupPayload{Children, GroupOpen, CloseSpan, FirstDollar.PrePruneOrdinal, CloseOrdinal, DollarCount, ast::QuoteDelimiterKind::Paren, IsEscapedDynamicIdent}));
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
            if (const auto OpenSpec = ast::describeQuoteOpenToken(Current.Kind))
            {
                const Token& OpenToken = advance();
                const std::span<const ast::QuoteToken> Children = parseQuoteTokenSequence(OpenSpec->CloseToken, ChildEnclosingCloses);
                const bool Closed = expectClosing(OpenSpec->CloseToken, OpenToken.Span);
                const SourceRange CloseSpan = Closed ? previous().Span : SourceRange{};
                const std::uint32_t CloseOrdinal = Closed ? previous().PrePruneOrdinal : Token::InvalidPrePruneOrdinal;
                Items.push_back(ast::QuoteToken::makeGroup(ast::QuoteTokenKind::DelimitedGroup, spanFrom(OpenToken.Span.getBegin()), ast::QuoteGroupPayload{Children, OpenToken.Span, CloseSpan, OpenToken.PrePruneOrdinal, CloseOrdinal, 0, OpenSpec->Kind, false}));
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
                Raw.Payload = internPreviousIdentifier();
            }
            else if (RawTokenValue.isOneOf(TokenKind::IntegerLiteral, TokenKind::FloatLiteral))
            {
                Raw.Payload = ast::QuoteNumericPayload{Cursor.previousNumericBase(), Ast.copyString(Cursor.previousRaw())};
            }
            else if (RawTokenValue.is(TokenKind::StringLiteral))
            {
                const auto Info = Cursor.previousStringInfo();
                if (!Info.has_value())
                {
                    reportInvalidSyntax(RawTokenValue.Span, "quote body", "missing string literal payload");
                    continue;
                }
                Raw.Payload = ast::QuoteStringPayload{Info->second, Ast.copyString(Info->first)};
            }
            else if (RawTokenValue.is(TokenKind::CharLiteral))
            {
                const auto Info = Cursor.previousCharInfo();
                if (!Info.has_value())
                {
                    reportInvalidSyntax(RawTokenValue.Span, "quote body", "missing character literal payload");
                    continue;
                }
                Raw.Payload = ast::QuoteCharPayload{Info->first, Info->second};
            }
            Items.push_back(ast::QuoteToken::makeRaw(RawTokenValue.Span, Raw));
        }
        return Ast.copySpan(Items);
    }

    namespace
    {
        bool rawPayloadMatchesKind(const ast::QuoteRawToken& Raw) noexcept
        {
            switch (Raw.Kind)
            {
            case tokenizer::TokenKind::Identifier:
                {
                    const auto* Name = std::get_if<core::Name>(&Raw.Payload);
                    return Name && Name->valid();
                }
            case tokenizer::TokenKind::IntegerLiteral:
            case tokenizer::TokenKind::FloatLiteral:
                return std::holds_alternative<ast::QuoteNumericPayload>(Raw.Payload);
            case tokenizer::TokenKind::StringLiteral:
                return std::holds_alternative<ast::QuoteStringPayload>(Raw.Payload);
            case tokenizer::TokenKind::CharLiteral:
                return std::holds_alternative<ast::QuoteCharPayload>(Raw.Payload);
            default:
                return (tokenizer::isKeyword(Raw.Kind) || tokenizer::isSymbol(Raw.Kind)) && std::holds_alternative<std::monostate>(Raw.Payload);
            }
        }

        bool validPlaceholder(ast::QuoteTokenKind Kind, const ast::QuotePlaceholderPayload& Info) noexcept
        {
            INK_RETURN_IF(Info.Inner == nullptr, false);
            INK_RETURN_IF(Kind == ast::QuoteTokenKind::Splice || Kind == ast::QuoteTokenKind::DynamicIdent, !Info.Substitution.isBound());
            // Only an already bound outer expression can pass through another quote.
            return Kind == ast::QuoteTokenKind::Substitution && Info.Substitution.isBound();
        }
    } // namespace

    bool validateQuoteTokens(FrontendContext& Context, std::span<const ast::QuoteToken> Tokens, core::SourceId Source)
    {
        ast::QuoteTraversal Tree(Tokens);
        // Keep the final EOF and placeholder sentinel representable before allocating
        // any owner or expanding dollar runs.
        std::uint64_t ReplaySize = 0;
        while (const auto Step = Tree.next())
        {
            const ast::QuoteToken& Item = Step->Item;
            if (Step->Depth > Context.limits().ParserMaxRecursionDepth)
            {
                const auto* Group = Item.group();
                const core::SourceRange ReportSpan = Group != nullptr && Group->OpenSpan.isValid() ? Group->OpenSpan : Item.span();
                Context.diagnosticEngine().report<core::DiagnosticKind::ParserNestingLimitExceeded>(Source, ReportSpan, "quote token tree");
                return false;
            }
            if (Step->Closing)
            {
                continue;
            }
            if (const auto* Group = Item.group())
            {
                switch (Item.kind())
                {
                case ast::QuoteTokenKind::DelimitedGroup:
                    if (!ast::describeQuoteDelimiter(Group->Delimiter).has_value())
                    {
                        Context.diagnosticEngine().report<core::DiagnosticKind::ParserInvalidSyntax>(Source, Item.span(), "quote token tree", "invalid group delimiter");
                        return false;
                    }
                    ReplaySize += 2U;
                    break;
                case ast::QuoteTokenKind::SpliceBraceGroup:
                    ReplaySize += 3U;
                    break;
                case ast::QuoteTokenKind::EscapedSpliceGroup:
                    if (Group->DollarCount < 2U)
                    {
                        Context.diagnosticEngine().report<core::DiagnosticKind::ParserInvalidSyntax>(Source, Item.span(), "quote token tree", "escaped splice requires at least two dollar signs");
                        return false;
                    }
                    // The stripped '$' and the closing ')' cancel in the size calculation.
                    ReplaySize += static_cast<std::uint64_t>(Group->DollarCount) + (Group->IsDynamicIdent ? 2U : 1U);
                    break;
                default:
                    Context.diagnosticEngine().report<core::DiagnosticKind::ParserInvalidSyntax>(Source, Item.span(), "quote token tree", "quote group payload does not match token kind");
                    return false;
                }
            }
            else if (const auto* Info = Item.placeholder())
            {
                if (!validPlaceholder(Item.kind(), *Info))
                {
                    Context.diagnosticEngine().report<core::DiagnosticKind::ParserInvalidSyntax>(Source, Item.span(), "quote token tree", "missing interpolation expression or invalid outer substitution");
                    return false;
                }
                ++ReplaySize;
            }
            else if (const auto* Raw = Item.raw())
            {
                // Replay supplies the sole EOF after the complete input.
                const bool IsEof = Raw->Kind == tokenizer::TokenKind::EndOfFile;
                if (IsEof || tokenizer::isDirective(Raw->Kind))
                {
                    Context.diagnosticEngine().report<core::DiagnosticKind::ParserUnexpectedToken>(Source, Item.span(), tokenizer::describeTokenKind(Raw->Kind), IsEof ? "code slot (embedded end of file)" : "code slot (unpreprocessed directive)");
                    return false;
                }
                if (!rawPayloadMatchesKind(*Raw))
                {
                    Context.diagnosticEngine().report<core::DiagnosticKind::ParserInvalidSyntax>(Source, Item.span(), "quote token tree", "quote raw token payload does not match token kind");
                    return false;
                }
                ++ReplaySize;
            }
            if (ReplaySize > core::SourceLocation::MaxByteOffset)
            {
                Context.diagnosticEngine().report<core::DiagnosticKind::ParserInvalidSyntax>(Source, Item.span(), "quote token tree", "expanded token count exceeds representable range");
                return false;
            }
        }
        return true;
    }
} // namespace ink::frontend::parser::detail
