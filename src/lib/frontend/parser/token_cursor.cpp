#include "token_cursor.h"
#include "ink/core/name/name_pool.h"
#include "ink/core/support/core_define.h"
#include "ink/frontend/ast/ast_context.h"
#include "ink/frontend/ast/ast_expr.h"
#include "ink/frontend/ast/ast_quote.h"

#include <llvm/ADT/SmallVector.h>

#include <utility>

namespace ink::frontend::parser
{
    namespace
    {
        using tokenizer::Token;
        using tokenizer::TokenKind;

        Token makeSyntheticToken(TokenKind Kind, core::SourceRange Span, std::uint32_t PrePruneOrdinal) noexcept
        {
            Token Entry;
            Entry.Kind = Kind;
            Entry.Span = Span;
            Entry.PrePruneOrdinal = PrePruneOrdinal;
            return Entry;
        }

        std::uint32_t offsetPrePruneOrdinal(std::uint32_t BaseOrdinal, std::uint32_t Offset, bool PrefixAdjacent) noexcept
        {
            if (!PrefixAdjacent || BaseOrdinal == Token::InvalidPrePruneOrdinal)
            {
                return Token::InvalidPrePruneOrdinal;
            }
            if (Offset >= Token::InvalidPrePruneOrdinal - BaseOrdinal)
            {
                return Token::InvalidPrePruneOrdinal;
            }
            return BaseOrdinal + Offset;
        }

        TokenKind openingDelimiterKind(ast::QuoteDelimiterKind Kind) noexcept
        {
            switch (Kind)
            {
            case ast::QuoteDelimiterKind::Brace:
                return TokenKind::LBrace;
            case ast::QuoteDelimiterKind::Paren:
                return TokenKind::LParen;
            case ast::QuoteDelimiterKind::Bracket:
                return TokenKind::LBracket;
            }
            return TokenKind::LBrace;
        }

        TokenKind closingDelimiterKind(ast::QuoteDelimiterKind Kind) noexcept
        {
            switch (Kind)
            {
            case ast::QuoteDelimiterKind::Brace:
                return TokenKind::RBrace;
            case ast::QuoteDelimiterKind::Paren:
                return TokenKind::RParen;
            case ast::QuoteDelimiterKind::Bracket:
                return TokenKind::RBracket;
            }
            return TokenKind::RBrace;
        }

        TokenKind matchingCloseDelimiter(TokenKind OpenKind) noexcept
        {
            switch (OpenKind)
            {
            case TokenKind::LParen:
                return TokenKind::RParen;
            case TokenKind::LBracket:
                return TokenKind::RBracket;
            case TokenKind::LBrace:
                return TokenKind::RBrace;
            default:
                return TokenKind::EndOfFile;
            }
        }
    } // namespace

    TokenCursor::TokenCursor(const tokenizer::TokenBuffer& Buffer)
        : TokenCursor(Buffer.tokens(), Buffer.source(), Buffer.payloadArena())
    {
    }

    TokenCursor::TokenCursor(std::span<const Token> Tokens, std::string_view SourceText, std::shared_ptr<const tokenizer::TokenPayloadArena> Payloads)
        : DirectTokens(Tokens),
          SourceText(SourceText),
          Payloads(std::move(Payloads)),
          IsReplay(false)
    {
        if (!DirectTokens.empty())
        {
            EofSentinel = makeSyntheticToken(TokenKind::EndOfFile, core::SourceRange(DirectTokens.back().Span.getEnd()), Token::InvalidPrePruneOrdinal);
        }
    }

    TokenCursor::TokenCursor(std::vector<ReplayEntry> ReplayEntries, std::vector<PreparsedPlaceholderInfo> Placeholders)
        : ReplayEntries(std::move(ReplayEntries)),
          Placeholders(std::move(Placeholders)),
          IsReplay(true)
    {
        if (!this->ReplayEntries.empty())
        {
            EofSentinel = makeSyntheticToken(TokenKind::EndOfFile, core::SourceRange(this->ReplayEntries.back().TokenValue.Span.getEnd()), Token::InvalidPrePruneOrdinal);
        }
    }

    void TokenCursor::appendQuoteTokens(std::span<const ast::QuoteToken> QuoteTokens, std::vector<ReplayEntry>& Out, std::vector<PreparsedPlaceholderInfo>& Placeholders, std::uint32_t SubstitutionOwner, std::uint32_t& NextSubstitutionIndex)
    {
        ast::QuoteTraversal Tree(QuoteTokens);
        while (const auto Step = Tree.next())
        {
            const ast::QuoteToken& Item = Step->Item;
            if (Step->Closing)
            {
                const auto* Group = Item.group();
                INK_CHECK(Group != nullptr);
                const auto Close = closingDelimiterKind(Group->Delimiter);
                Out.push_back(ReplayEntry{makeSyntheticToken(Close, Group->CloseSpan, Group->ClosePrePruneOrdinal), nullptr, InvalidPlaceholderIndex});
                continue;
            }
            switch (Item.kind())
            {
            case ast::QuoteTokenKind::RawToken:
                {
                    const auto* Raw = Item.raw();
                    INK_CHECK(Raw != nullptr);
                    Out.push_back(ReplayEntry{makeSyntheticToken(Raw->Kind, Item.span(), Raw->PrePruneOrdinal), Raw, InvalidPlaceholderIndex});
                    break;
                }
            case ast::QuoteTokenKind::Splice:
            case ast::QuoteTokenKind::DynamicIdent:
                {
                    // Current-quote placeholders share one substitution sequence.
                    const auto* Info = Item.placeholder();
                    INK_CHECK(Info != nullptr);
                    const auto Kind = Item.kind() == ast::QuoteTokenKind::DynamicIdent ? PreparsedPlaceholderKind::DynamicIdent : PreparsedPlaceholderKind::SpliceExpr;
                    const core::SourceRange DollarSpan = Info->DollarSpan.isValid() ? Info->DollarSpan : Item.span();
                    const auto Index = static_cast<std::uint32_t>(Placeholders.size());
                    Placeholders.push_back(PreparsedPlaceholderInfo{Kind, Info->Splice, ast::QuoteSubstitution{SubstitutionOwner, NextSubstitutionIndex++}, Info->PrePruneOrdinal, DollarSpan, Item.span()});
                    Out.push_back(ReplayEntry{makeSyntheticToken(TokenKind::Dollar, Item.span(), Info->PrePruneOrdinal), nullptr, Index});
                    break;
                }
            case ast::QuoteTokenKind::Substitution:
                {
                    // An outer placeholder keeps its owner, index, and ordinal without consuming an inner index.
                    const auto* Info = Item.placeholder();
                    INK_CHECK(Info != nullptr);
                    const auto appendOuter = [&]<typename ExprType>(PreparsedPlaceholderKind Kind, const ExprType* Existing, const ast::Expr* Inner)
                    {
                        const auto Ordinal = Info->PrePruneOrdinal == Token::InvalidPrePruneOrdinal ? Existing->DollarTokenOrdinal : Info->PrePruneOrdinal;
                        const auto DollarSpan = Info->DollarSpan.isValid() ? Info->DollarSpan : Item.span();
                        const auto Index = static_cast<std::uint32_t>(Placeholders.size());
                        Placeholders.push_back(PreparsedPlaceholderInfo{Kind, Inner, Existing->Substitution, Ordinal, DollarSpan, Item.span()});
                        Out.push_back(ReplayEntry{makeSyntheticToken(TokenKind::Dollar, Item.span(), Ordinal), nullptr, Index});
                    };
                    if (Info->IsDynamicIdent)
                    {
                        const auto* Existing = ast::cast<ast::DynamicIdentExpr>(Info->Splice);
                        appendOuter(PreparsedPlaceholderKind::DynamicIdent, Existing, Existing->NameExpr);
                    }
                    else
                    {
                        const auto* Existing = ast::cast<ast::SpliceExpr>(Info->Splice);
                        appendOuter(PreparsedPlaceholderKind::SpliceExpr, Existing, Existing->Inner);
                    }
                    break;
                }
            case ast::QuoteTokenKind::SpliceBraceGroup:
                {
                    // '${ ... }' passes through untouched without stripping '$'; restore byte spans and PrePruneOrdinals at offsets 0 and 1.
                    const auto* Group = Item.group();
                    INK_CHECK(Group != nullptr);
                    const bool HasAtLeastOneByte = Group->OpenSpan.isValid() && Group->OpenSpan.size() >= 1U;
                    const bool PrefixAdjacent = Group->OpenSpan.isValid() && Group->OpenSpan.size() == 2U;
                    const core::SourceLocation OpenBegin = Group->OpenSpan.getBegin();
                    const core::SourceLocation OpenEnd = Group->OpenSpan.getEnd();
                    const core::SourceRange DollarSpan = HasAtLeastOneByte ? core::SourceRange(OpenBegin, OpenBegin.getLocWithOffset(1)) : core::SourceRange{};
                    const core::SourceRange BraceSpan = PrefixAdjacent ? core::SourceRange(OpenBegin.getLocWithOffset(1), OpenEnd) : (HasAtLeastOneByte ? core::SourceRange(OpenEnd.getLocWithOffset(-1), OpenEnd) : core::SourceRange{});
                    Out.push_back(ReplayEntry{makeSyntheticToken(TokenKind::Dollar, DollarSpan, offsetPrePruneOrdinal(Group->OpenPrePruneOrdinal, 0, PrefixAdjacent)), nullptr, InvalidPlaceholderIndex});
                    Out.push_back(ReplayEntry{makeSyntheticToken(TokenKind::LBrace, BraceSpan, offsetPrePruneOrdinal(Group->OpenPrePruneOrdinal, 1, PrefixAdjacent)), nullptr, InvalidPlaceholderIndex});
                    break;
                }
            case ast::QuoteTokenKind::EscapedSpliceGroup:
                {
                    // Strip one leading '$' per quote level while restoring exact byte spans and PrePruneOrdinals for remaining '$', optional '#', and '('.
                    const auto* Group = Item.group();
                    INK_CHECK(Group != nullptr);
                    const std::uint32_t TotalDollars = Group->DollarCount;
                    const std::uint32_t ExpectedPrefixBytes = TotalDollars + (Group->IsDynamicIdent ? 1U : 0U) + 1U;
                    const bool PrefixAdjacent = TotalDollars >= 2 && Group->OpenSpan.isValid() && Group->OpenSpan.size() == ExpectedPrefixBytes;
                    const core::SourceLocation Origin = Group->OpenSpan.getBegin();
                    for (std::uint32_t Offset = 1; Offset < TotalDollars; ++Offset)
                    {
                        const core::SourceRange Span = PrefixAdjacent ? core::SourceRange(Origin.getLocWithOffset(static_cast<core::SourceLocation::IntTy>(Offset)), Origin.getLocWithOffset(static_cast<core::SourceLocation::IntTy>(Offset + 1))) : core::SourceRange{};
                        Out.push_back(ReplayEntry{makeSyntheticToken(TokenKind::Dollar, Span, offsetPrePruneOrdinal(Group->OpenPrePruneOrdinal, Offset, PrefixAdjacent)), nullptr, InvalidPlaceholderIndex});
                    }
                    if (Group->IsDynamicIdent)
                    {
                        const std::uint32_t HashOffset = TotalDollars;
                        core::SourceRange HashSpan;
                        if (PrefixAdjacent)
                        {
                            HashSpan = core::SourceRange(Origin.getLocWithOffset(static_cast<core::SourceLocation::IntTy>(HashOffset)), Origin.getLocWithOffset(static_cast<core::SourceLocation::IntTy>(HashOffset + 1)));
                        }
                        else if (Group->OpenSpan.isValid() && Group->OpenSpan.size() >= 2)
                        {
                            HashSpan = core::SourceRange(Group->OpenSpan.getEnd().getLocWithOffset(-2), Group->OpenSpan.getEnd().getLocWithOffset(-1));
                        }
                        Out.push_back(ReplayEntry{makeSyntheticToken(TokenKind::Hash, HashSpan, offsetPrePruneOrdinal(Group->OpenPrePruneOrdinal, HashOffset, PrefixAdjacent)), nullptr, InvalidPlaceholderIndex});
                    }
                    const std::uint32_t LParenOffset = TotalDollars + (Group->IsDynamicIdent ? 1U : 0U);
                    core::SourceRange LParenSpan;
                    if (PrefixAdjacent)
                    {
                        LParenSpan = core::SourceRange(Origin.getLocWithOffset(static_cast<core::SourceLocation::IntTy>(LParenOffset)), Origin.getLocWithOffset(static_cast<core::SourceLocation::IntTy>(LParenOffset + 1)));
                    }
                    else if (Group->OpenSpan.isValid() && Group->OpenSpan.size() >= 1)
                    {
                        LParenSpan = core::SourceRange(Group->OpenSpan.getEnd().getLocWithOffset(-1), Group->OpenSpan.getEnd());
                    }
                    Out.push_back(ReplayEntry{makeSyntheticToken(TokenKind::LParen, LParenSpan, offsetPrePruneOrdinal(Group->OpenPrePruneOrdinal, LParenOffset, PrefixAdjacent)), nullptr, InvalidPlaceholderIndex});
                    break;
                }
            case ast::QuoteTokenKind::DelimitedGroup:
                {
                    const auto* Group = Item.group();
                    INK_CHECK(Group != nullptr);
                    Out.push_back(ReplayEntry{makeSyntheticToken(openingDelimiterKind(Group->Delimiter), Group->OpenSpan, Group->OpenPrePruneOrdinal), nullptr, InvalidPlaceholderIndex});
                    break;
                }
            }
        }
    }

    TokenCursor TokenCursor::fromQuoteTokens(std::span<const ast::QuoteToken> QuoteTokens, core::SourceRange ContainerSpan, std::uint32_t SubstitutionOwner)
    {
        INK_CHECK(SubstitutionOwner != ast::QuoteSubstitution::InvalidOwner);
        std::vector<ReplayEntry> Entries;
        std::vector<PreparsedPlaceholderInfo> Placeholders;
        Entries.reserve(QuoteTokens.size() + 1);
        std::uint32_t NextSubstitutionIndex = 0;
        appendQuoteTokens(QuoteTokens, Entries, Placeholders, SubstitutionOwner, NextSubstitutionIndex);
        const core::SourceLocation EofLoc = ContainerSpan.isValid() ? ContainerSpan.getEnd() : (Entries.empty() ? core::SourceLocation{} : Entries.back().TokenValue.Span.getEnd());
        Entries.push_back(ReplayEntry{makeSyntheticToken(TokenKind::EndOfFile, core::SourceRange(EofLoc), Token::InvalidPrePruneOrdinal), nullptr, InvalidPlaceholderIndex});
        return TokenCursor(std::move(Entries), std::move(Placeholders));
    }

    std::size_t TokenCursor::streamSize() const noexcept
    {
        return IsReplay ? ReplayEntries.size() : DirectTokens.size();
    }

    std::size_t TokenCursor::lookaheadIndex(std::size_t Offset) const noexcept
    {
        const std::size_t Count = streamSize();
        return Position < Count && Offset < Count - Position ? Position + Offset : Count;
    }

    const Token& TokenCursor::tokenAtRawIndex(std::size_t RawIndex) const noexcept
    {
        if (RawIndex >= streamSize())
        {
            return EofSentinel;
        }
        return IsReplay ? ReplayEntries[RawIndex].TokenValue : DirectTokens[RawIndex];
    }

    bool TokenCursor::isPreparsedPlaceholderAtRawIndex(std::size_t RawIndex) const noexcept
    {
        return IsReplay && RawIndex < ReplayEntries.size() && ReplayEntries[RawIndex].PlaceholderIndex != InvalidPlaceholderIndex;
    }

    CursorItem TokenCursor::itemAtRawIndex(std::size_t RawIndex) const noexcept
    {
        if (isPreparsedPlaceholderAtRawIndex(RawIndex))
        {
            const ReplayEntry& Entry = ReplayEntries[RawIndex];
            const CursorItemKind Kind = Placeholders[Entry.PlaceholderIndex].Kind == PreparsedPlaceholderKind::DynamicIdent ? CursorItemKind::DynamicIdent : CursorItemKind::SpliceExpr;
            return CursorItem{Kind, TokenKind::Dollar, Entry.TokenValue.Span};
        }
        const Token& Current = tokenAtRawIndex(RawIndex);
        if (Current.is(TokenKind::Dollar))
        {
            const std::size_t NextIndex = RawIndex + 1;
            if (!isPreparsedPlaceholderAtRawIndex(NextIndex))
            {
                const Token& Next = tokenAtRawIndex(NextIndex);
                if (Next.is(TokenKind::LParen) && areAdjacent(Current, Next))
                {
                    return CursorItem{CursorItemKind::SpliceExpr, TokenKind::Dollar, Current.Span};
                }
                if (Next.is(TokenKind::Hash) && areAdjacent(Current, Next))
                {
                    const std::size_t Next2Index = RawIndex + 2;
                    if (!isPreparsedPlaceholderAtRawIndex(Next2Index))
                    {
                        const Token& Next2 = tokenAtRawIndex(Next2Index);
                        if (Next2.is(TokenKind::LParen) && areAdjacent(Next, Next2))
                        {
                            return CursorItem{CursorItemKind::DynamicIdent, TokenKind::Dollar, Current.Span};
                        }
                    }
                }
            }
        }
        return CursorItem{CursorItemKind::Token, Current.Kind, Current.Span};
    }

    std::optional<std::size_t> TokenCursor::skipBalancedDelimiterAtRawIndex(std::size_t RawIndex) const noexcept
    {
        const std::size_t Total = streamSize();
        if (RawIndex >= Total || isPreparsedPlaceholderAtRawIndex(RawIndex) || (!UnmatchedOpeners.empty() && UnmatchedOpeners[RawIndex]))
        {
            return std::nullopt;
        }
        if (matchingCloseDelimiter(tokenAtRawIndex(RawIndex).Kind) == TokenKind::EndOfFile)
        {
            return std::nullopt;
        }
        llvm::SmallVector<std::size_t, 16> Openers;
        Openers.push_back(RawIndex);
        for (std::size_t Scan = RawIndex + 1; Scan < Total; ++Scan)
        {
            if (isPreparsedPlaceholderAtRawIndex(Scan))
            {
                continue;
            }
            const TokenKind Kind = tokenAtRawIndex(Scan).Kind;
            if (Kind == TokenKind::EndOfFile || (!UnmatchedOpeners.empty() && UnmatchedOpeners[Scan]))
            {
                break;
            }
            if (matchingCloseDelimiter(Kind) != TokenKind::EndOfFile)
            {
                Openers.push_back(Scan);
                continue;
            }
            if (Kind == TokenKind::RParen || Kind == TokenKind::RBracket || Kind == TokenKind::RBrace)
            {
                if (matchingCloseDelimiter(tokenAtRawIndex(Openers.back()).Kind) != Kind)
                {
                    break;
                }
                Openers.pop_back();
                if (Openers.empty())
                {
                    return Scan + 1;
                }
            }
        }
        // Starting at any of these openers would hit the same mismatch or EOF.
        // Already balanced siblings have been popped and remain independently scannable.
        if (UnmatchedOpeners.empty())
        {
            UnmatchedOpeners.resize(Total);
        }
        for (const auto Opener : Openers)
        {
            UnmatchedOpeners[Opener] = true;
        }
        return std::nullopt;
    }

    const Token& TokenCursor::peek(std::size_t Offset) const noexcept
    {
        return tokenAtRawIndex(lookaheadIndex(Offset));
    }

    CursorItem TokenCursor::peekItem(std::size_t Offset) const noexcept
    {
        return itemAtRawIndex(lookaheadIndex(Offset));
    }

    bool TokenCursor::isRawToken(TokenKind Kind, std::size_t Offset) const noexcept
    {
        const std::size_t Index = lookaheadIndex(Offset);
        return !isPreparsedPlaceholderAtRawIndex(Index) && tokenAtRawIndex(Index).is(Kind);
    }

    TokenCursor::LookaheadScanner TokenCursor::lookahead(std::size_t Offset) const noexcept
    {
        return LookaheadScanner(*this, lookaheadIndex(Offset));
    }

    const Token& TokenCursor::advance() noexcept
    {
        const Token& Entry = tokenAtRawIndex(Position);
        PreviousIndex = Position;
        if (!Entry.is(TokenKind::EndOfFile))
        {
            ++Position;
        }
        return Entry;
    }

    void TokenCursor::discardItem() noexcept
    {
        const CursorItem Item = peekItem();
        if (!Item.isToken() && !isPreparsedPlaceholder())
        {
            const auto Open = Position + (Item.isDynamicIdent() ? 2U : 1U);
            // Even on failure consume the adjacent prefix so '#' cannot become an attribute.
            Position = skipBalancedDelimiterAtRawIndex(Open).value_or(Open + 1U);
            PreviousIndex = Position - 1U;
            return;
        }
        advance();
    }

    const Token& TokenCursor::previous() const noexcept
    {
        // Before any consumption there is no prior source range, even if
        // the stream has a valid end position.
        static const Token BeforeStart{};
        return PreviousIndex ? tokenAtRawIndex(*PreviousIndex) : BeforeStart;
    }

    bool TokenCursor::atEnd() const noexcept
    {
        return peekItem(0).isToken(TokenKind::EndOfFile);
    }

    bool TokenCursor::isPreparsedPlaceholder(std::size_t Offset) const noexcept
    {
        return isPreparsedPlaceholderAtRawIndex(lookaheadIndex(Offset));
    }

    PreparsedPlaceholderInfo TokenCursor::consumePreparsedPlaceholder() noexcept
    {
        INK_CHECK(isPreparsedPlaceholder(0));
        const PreparsedPlaceholderInfo Info = Placeholders[ReplayEntries[Position].PlaceholderIndex];
        advance();
        return Info;
    }

    std::string_view TokenCursor::rawAt(std::size_t RawIndex) const noexcept
    {
        const Token& Entry = tokenAtRawIndex(RawIndex);
        if (!IsReplay)
        {
            return core::sourceTextInRange(SourceText, Entry.Span);
        }
        if (RawIndex < ReplayEntries.size() && ReplayEntries[RawIndex].RawQuote != nullptr)
        {
            const ast::QuoteRawToken& Raw = *ReplayEntries[RawIndex].RawQuote;
            if (const auto* Num = std::get_if<ast::QuoteNumericPayload>(&Raw.Payload))
            {
                return Num->Raw;
            }
            if (const auto* Ident = std::get_if<core::Name>(&Raw.Payload))
            {
                return core::NamePool::instance().text(*Ident);
            }
        }
        return tokenizer::tokenSpelling(Entry.Kind);
    }

    std::string_view TokenCursor::currentRaw() const noexcept
    {
        return rawAt(Position);
    }

    std::string_view TokenCursor::previousRaw() const noexcept
    {
        return PreviousIndex ? rawAt(*PreviousIndex) : std::string_view{};
    }

    core::Name TokenCursor::previousIdentifierName(ast::ASTContext& Ast) const
    {
        if (!PreviousIndex.has_value())
        {
            return core::NAME_None;
        }
        const std::size_t Index = *PreviousIndex;
        if (IsReplay)
        {
            if (Index < ReplayEntries.size() && ReplayEntries[Index].RawQuote != nullptr)
            {
                if (const auto* Ident = std::get_if<core::Name>(&ReplayEntries[Index].RawQuote->Payload))
                {
                    return *Ident;
                }
            }
            return core::NAME_None;
        }
        const Token& Entry = tokenAtRawIndex(Index);
        const std::string_view Text = tokenizer::TokenBuffer::resolveIdentifierText(Entry, rawAt(Index), Payloads.get());
        return Text.empty() ? core::NAME_None : Ast.internName(Text);
    }

    core::NumericBase TokenCursor::previousNumericBase() const noexcept
    {
        if (!PreviousIndex.has_value())
        {
            return core::NumericBase::Decimal;
        }
        const std::size_t Index = *PreviousIndex;
        if (IsReplay)
        {
            if (Index < ReplayEntries.size() && ReplayEntries[Index].RawQuote != nullptr)
            {
                if (const auto* Num = std::get_if<ast::QuoteNumericPayload>(&ReplayEntries[Index].RawQuote->Payload))
                {
                    return Num->Base;
                }
            }
            return core::NumericBase::Decimal;
        }
        return tokenAtRawIndex(Index).numericBase();
    }

    std::optional<std::pair<std::string_view, tokenizer::StringMode>> TokenCursor::previousStringInfo() const noexcept
    {
        if (!PreviousIndex.has_value())
        {
            return std::nullopt;
        }
        const std::size_t Index = *PreviousIndex;
        if (IsReplay)
        {
            if (Index < ReplayEntries.size() && ReplayEntries[Index].RawQuote != nullptr)
            {
                if (const auto* Str = std::get_if<ast::QuoteStringPayload>(&ReplayEntries[Index].RawQuote->Payload))
                {
                    return std::pair{Str->Decoded, Str->Mode};
                }
            }
            return std::nullopt;
        }
        const Token& Entry = tokenAtRawIndex(Index);
        if (!Entry.is(TokenKind::StringLiteral))
        {
            return std::nullopt;
        }
        return std::pair{tokenizer::TokenBuffer::resolveStringText(Entry, rawAt(Index), Payloads.get()), Entry.stringMode()};
    }

    std::optional<std::pair<char32_t, bool>> TokenCursor::previousCharInfo() const noexcept
    {
        if (!PreviousIndex.has_value())
        {
            return std::nullopt;
        }
        const std::size_t Index = *PreviousIndex;
        if (IsReplay)
        {
            if (Index < ReplayEntries.size() && ReplayEntries[Index].RawQuote != nullptr)
            {
                if (const auto* Ch = std::get_if<ast::QuoteCharPayload>(&ReplayEntries[Index].RawQuote->Payload))
                {
                    return std::pair{Ch->Value, Ch->Raw};
                }
            }
            return std::nullopt;
        }
        const Token& Entry = tokenAtRawIndex(Index);
        if (!Entry.is(TokenKind::CharLiteral))
        {
            return std::nullopt;
        }
        return std::pair{Entry.charValue(), Entry.charIsRaw()};
    }

    bool TokenCursor::areAdjacent(const Token& Left, const Token& Right) noexcept
    {
        return areAdjacent(Left.Span, Right.Span);
    }

    bool TokenCursor::areAdjacent(core::SourceRange Left, core::SourceRange Right) noexcept
    {
        return Left.isValid() && Right.isValid() && Left.getEnd() == Right.getBegin();
    }

    std::size_t TokenCursor::progressStamp() const noexcept
    {
        return Position;
    }
} // namespace ink::frontend::parser
