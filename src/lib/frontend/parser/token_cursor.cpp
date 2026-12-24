#include "ink/frontend/parser/token_cursor.h"
#include "ink/core/name/name_pool.h"
#include "ink/core/support/core_define.h"
#include "ink/frontend/ast/ast_expr.h"
#include "ink/frontend/ast/ast_quote.h"

#include <llvm/ADT/SmallVector.h>

#include <string>
#include <utility>

namespace ink::frontend::parser
{
    namespace
    {
        using tokenizer::CharInfo;
        using tokenizer::IdentifierInfo;
        using tokenizer::NumericInfo;
        using tokenizer::StringInfo;
        using tokenizer::Token;
        using tokenizer::TokenKind;

        Token reconstructToken(const ast::QuoteRawToken& Raw, core::SourceRange Span)
        {
            Token Entry;
            Entry.Kind = Raw.Kind;
            Entry.Span = Span;
            Entry.PrePruneOrdinal = Raw.PrePruneOrdinal;
            if (const auto* Ident = std::get_if<core::Name>(&Raw.Payload))
            {
                Entry.Payload = IdentifierInfo{std::string(core::NamePool::instance().text(*Ident))};
            }
            else if (const auto* Num = std::get_if<ast::QuoteNumericPayload>(&Raw.Payload))
            {
                Entry.Payload = NumericInfo{Num->Base};
            }
            else if (const auto* Str = std::get_if<ast::QuoteStringPayload>(&Raw.Payload))
            {
                Entry.Payload = StringInfo{Str->Mode, std::string(Str->Decoded)};
            }
            else if (const auto* Ch = std::get_if<ast::QuoteCharPayload>(&Raw.Payload))
            {
                Entry.Payload = CharInfo{Ch->Value, Ch->Raw};
            }
            return Entry;
        }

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

    TokenCursor::TokenCursor(std::span<const Token> Tokens, std::string_view SourceText)
        : DirectTokens(Tokens),
          SourceText(SourceText),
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
                auto Close = closingDelimiterKind(Group->Delimiter);
                if (Item.Kind == ast::QuoteTokenKind::SpliceBraceGroup)
                {
                    Close = TokenKind::RBrace;
                }
                else if (Item.Kind == ast::QuoteTokenKind::EscapedSpliceGroup)
                {
                    Close = TokenKind::RParen;
                }
                Out.push_back(ReplayEntry{makeSyntheticToken(Close, Group->CloseSpan, Group->ClosePrePruneOrdinal), InvalidPlaceholderIndex, {}});
                continue;
            }
            switch (Item.Kind)
            {
            case ast::QuoteTokenKind::RawToken:
                {
                    const auto* Raw = Item.raw();
                    INK_CHECK(Raw != nullptr);
                    std::string_view Spelling;
                    if (const auto* Num = std::get_if<ast::QuoteNumericPayload>(&Raw->Payload))
                    {
                        Spelling = Num->Raw;
                    }
                    else if (const auto* Ident = std::get_if<core::Name>(&Raw->Payload))
                    {
                        Spelling = core::NamePool::instance().text(*Ident);
                    }
                    Out.push_back(ReplayEntry{reconstructToken(*Raw, Item.Span), InvalidPlaceholderIndex, Spelling});
                    break;
                }
            case ast::QuoteTokenKind::Splice:
            case ast::QuoteTokenKind::DynamicIdent:
                {
                    // Current-quote placeholders share one substitution sequence.
                    const auto* Info = Item.placeholder();
                    INK_CHECK(Info != nullptr);
                    const auto Kind = Item.Kind == ast::QuoteTokenKind::DynamicIdent ? PreparsedPlaceholderKind::DynamicIdent : PreparsedPlaceholderKind::SpliceExpr;
                    const core::SourceRange DollarSpan = Info->DollarSpan.isValid() ? Info->DollarSpan : Item.Span;
                    const auto Index = static_cast<std::uint32_t>(Placeholders.size());
                    Placeholders.push_back(PreparsedPlaceholderInfo{Kind, Info->Splice, ast::QuoteSubstitution{SubstitutionOwner, NextSubstitutionIndex++}, Info->PrePruneOrdinal, DollarSpan, Item.Span});
                    Out.push_back(ReplayEntry{makeSyntheticToken(TokenKind::Dollar, Item.Span, Info->PrePruneOrdinal), Index, {}});
                    break;
                }
            case ast::QuoteTokenKind::Substitution:
                {
                    // An outer placeholder keeps its owner, index, and ordinal without consuming an inner index.
                    const auto* Info = Item.placeholder();
                    INK_CHECK(Info != nullptr);
                    const auto appendOuter = [&]<typename ExprType>(PreparsedPlaceholderKind Kind, const ExprType* Existing, ast::Expr* Inner)
                    {
                        const ast::QuoteSubstitution Subst = Existing != nullptr && Existing->Substitution.isBound() ? Existing->Substitution : ast::QuoteSubstitution{};
                        const auto Ordinal = Info->PrePruneOrdinal == Token::InvalidPrePruneOrdinal && Existing != nullptr ? Existing->DollarTokenOrdinal : Info->PrePruneOrdinal;
                        const auto DollarSpan = Info->DollarSpan.isValid() ? Info->DollarSpan : Item.Span;
                        const auto Index = static_cast<std::uint32_t>(Placeholders.size());
                        Placeholders.push_back(PreparsedPlaceholderInfo{Kind, Inner, Subst, Ordinal, DollarSpan, Item.Span});
                        Out.push_back(ReplayEntry{makeSyntheticToken(TokenKind::Dollar, Item.Span, Ordinal), Index, {}});
                    };
                    if (Info->IsDynamicIdent)
                    {
                        const auto* Existing = ast::dynCast<ast::DynamicIdentExpr>(Info->Splice);
                        appendOuter(PreparsedPlaceholderKind::DynamicIdent, Existing, Existing ? Existing->NameExpr : Info->Splice);
                    }
                    else
                    {
                        const auto* Existing = ast::dynCast<ast::SpliceExpr>(Info->Splice);
                        appendOuter(PreparsedPlaceholderKind::SpliceExpr, Existing, Existing ? Existing->Inner : Info->Splice);
                    }
                    break;
                }
            case ast::QuoteTokenKind::SpliceBraceGroup:
                {
                    // '${ ... }' passes through untouched without stripping '$'; restore byte spans and PrePruneOrdinals at offsets 0 and 1.
                    const auto* Group = Item.group();
                    INK_CHECK(Group != nullptr);
                    const bool PrefixAdjacent = Group->OpenSpan.isValid() && Group->OpenSpan.size() == 2;
                    const core::SourceLocation OpenBegin = Group->OpenSpan.getBegin();
                    const core::SourceLocation OpenEnd = Group->OpenSpan.getEnd();
                    const core::SourceRange DollarSpan = Group->OpenSpan.isValid() ? core::SourceRange(OpenBegin, OpenBegin.getLocWithOffset(1)) : core::SourceRange{};
                    const core::SourceRange BraceSpan = PrefixAdjacent ? core::SourceRange(OpenBegin.getLocWithOffset(1), OpenEnd) : (Group->OpenSpan.isValid() && Group->OpenSpan.size() >= 1 ? core::SourceRange(OpenEnd.getLocWithOffset(-1), OpenEnd) : core::SourceRange{});
                    Out.push_back(ReplayEntry{makeSyntheticToken(TokenKind::Dollar, DollarSpan, offsetPrePruneOrdinal(Group->OpenPrePruneOrdinal, 0, PrefixAdjacent)), InvalidPlaceholderIndex, {}});
                    Out.push_back(ReplayEntry{makeSyntheticToken(TokenKind::LBrace, BraceSpan, offsetPrePruneOrdinal(Group->OpenPrePruneOrdinal, 1, PrefixAdjacent)), InvalidPlaceholderIndex, {}});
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
                        Out.push_back(ReplayEntry{makeSyntheticToken(TokenKind::Dollar, Span, offsetPrePruneOrdinal(Group->OpenPrePruneOrdinal, Offset, PrefixAdjacent)), InvalidPlaceholderIndex, {}});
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
                        Out.push_back(ReplayEntry{makeSyntheticToken(TokenKind::Hash, HashSpan, offsetPrePruneOrdinal(Group->OpenPrePruneOrdinal, HashOffset, PrefixAdjacent)), InvalidPlaceholderIndex, {}});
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
                    Out.push_back(ReplayEntry{makeSyntheticToken(TokenKind::LParen, LParenSpan, offsetPrePruneOrdinal(Group->OpenPrePruneOrdinal, LParenOffset, PrefixAdjacent)), InvalidPlaceholderIndex, {}});
                    break;
                }
            case ast::QuoteTokenKind::DelimitedGroup:
                {
                    const auto* Group = Item.group();
                    INK_CHECK(Group != nullptr);
                    Out.push_back(ReplayEntry{makeSyntheticToken(openingDelimiterKind(Group->Delimiter), Group->OpenSpan, Group->OpenPrePruneOrdinal), InvalidPlaceholderIndex, {}});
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
        Entries.push_back(ReplayEntry{makeSyntheticToken(TokenKind::EndOfFile, core::SourceRange(EofLoc), Token::InvalidPrePruneOrdinal), InvalidPlaceholderIndex, {}});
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
        if (RawIndex >= Total || isPreparsedPlaceholderAtRawIndex(RawIndex))
        {
            return std::nullopt;
        }
        const TokenKind InitialClose = matchingCloseDelimiter(tokenAtRawIndex(RawIndex).Kind);
        if (InitialClose == TokenKind::EndOfFile)
        {
            return std::nullopt;
        }
        llvm::SmallVector<TokenKind, 16> ExpectedCloses;
        ExpectedCloses.push_back(InitialClose);
        for (std::size_t Scan = RawIndex + 1; Scan < Total; ++Scan)
        {
            if (isPreparsedPlaceholderAtRawIndex(Scan))
            {
                continue;
            }
            const TokenKind Kind = tokenAtRawIndex(Scan).Kind;
            if (Kind == TokenKind::EndOfFile)
            {
                return std::nullopt;
            }
            const TokenKind NestedClose = matchingCloseDelimiter(Kind);
            if (NestedClose != TokenKind::EndOfFile)
            {
                ExpectedCloses.push_back(NestedClose);
                continue;
            }
            if (Kind == TokenKind::RParen || Kind == TokenKind::RBracket || Kind == TokenKind::RBrace)
            {
                if (ExpectedCloses.empty() || ExpectedCloses.back() != Kind)
                {
                    return std::nullopt;
                }
                ExpectedCloses.pop_back();
                if (ExpectedCloses.empty())
                {
                    return Scan + 1;
                }
            }
        }
        return std::nullopt;
    }

    std::optional<std::size_t> TokenCursor::skipDeclNameAtRawIndex(std::size_t RawIndex) const noexcept
    {
        if (isPreparsedPlaceholderAtRawIndex(RawIndex))
        {
            if (Placeholders[ReplayEntries[RawIndex].PlaceholderIndex].Kind == PreparsedPlaceholderKind::DynamicIdent)
            {
                return RawIndex + 1;
            }
            return std::nullopt;
        }
        const CursorItem Item = itemAtRawIndex(RawIndex);
        if (Item.isToken(TokenKind::Identifier))
        {
            return RawIndex + 1;
        }
        if (Item.isDynamicIdent())
        {
            // Direct or unescaped replay '$#(...)' has LParen at RawIndex + 2.
            return skipBalancedDelimiterAtRawIndex(RawIndex + 2);
        }
        return std::nullopt;
    }

    std::optional<std::size_t> TokenCursor::skipTypeSegmentSuffixesAtRawIndex(std::size_t RawIndex) const noexcept
    {
        std::size_t Scan = RawIndex;
        while (true)
        {
            const CursorItem Item = itemAtRawIndex(Scan);
            if (Item.isToken(TokenKind::LBracket))
            {
                const std::optional<std::size_t> After = skipBalancedDelimiterAtRawIndex(Scan);
                if (!After.has_value())
                {
                    return std::nullopt;
                }
                Scan = *After;
                continue;
            }
            if (Item.isToken(TokenKind::Ellipsis) && itemAtRawIndex(Scan + 1).isToken(TokenKind::LBracket))
            {
                const std::optional<std::size_t> After = skipBalancedDelimiterAtRawIndex(Scan + 1);
                if (!After.has_value())
                {
                    return std::nullopt;
                }
                Scan = *After;
                continue;
            }
            break;
        }
        return Scan;
    }

    const Token& TokenCursor::peek(std::size_t Offset) const noexcept
    {
        return tokenAtRawIndex(lookaheadIndex(Offset));
    }

    CursorItem TokenCursor::peekItem(std::size_t Offset) const noexcept
    {
        return itemAtRawIndex(lookaheadIndex(Offset));
    }

    std::optional<CursorItem> TokenCursor::peekAfterDeclName(std::size_t Offset) const noexcept
    {
        const std::optional<std::size_t> After = skipDeclNameAtRawIndex(lookaheadIndex(Offset));
        if (!After.has_value())
        {
            return std::nullopt;
        }
        return itemAtRawIndex(*After);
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
        if (RawIndex < ReplayEntries.size() && !ReplayEntries[RawIndex].RawSpelling.empty())
        {
            return ReplayEntries[RawIndex].RawSpelling;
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

    bool TokenCursor::hasTopLevelSemicolonBeforeRParen() const noexcept
    {
        const std::size_t Total = streamSize();
        std::size_t ParenDepth = 0;
        std::size_t BracketDepth = 0;
        std::size_t BraceDepth = 0;
        for (std::size_t Index = Position; Index < Total; ++Index)
        {
            if (isPreparsedPlaceholderAtRawIndex(Index))
            {
                continue;
            }
            const TokenKind Kind = tokenAtRawIndex(Index).Kind;
            if (Kind == TokenKind::EndOfFile)
            {
                return false;
            }
            if (Kind == TokenKind::LParen)
            {
                ++ParenDepth;
            }
            else if (Kind == TokenKind::RParen)
            {
                if (ParenDepth == 0 && BracketDepth == 0 && BraceDepth == 0)
                {
                    return false;
                }
                if (ParenDepth > 0)
                {
                    --ParenDepth;
                }
            }
            else if (Kind == TokenKind::LBracket)
            {
                ++BracketDepth;
            }
            else if (Kind == TokenKind::RBracket)
            {
                if (BracketDepth > 0)
                {
                    --BracketDepth;
                }
            }
            else if (Kind == TokenKind::LBrace)
            {
                ++BraceDepth;
            }
            else if (Kind == TokenKind::RBrace)
            {
                if (BraceDepth > 0)
                {
                    --BraceDepth;
                }
            }
            else if (Kind == TokenKind::Semicolon && ParenDepth == 0 && BracketDepth == 0 && BraceDepth == 0)
            {
                return true;
            }
        }
        return false;
    }

    bool TokenCursor::hasInstanceMethodQualifierDot() const noexcept
    {
        const CursorItem First = peekItem(0);
        std::optional<std::size_t> AfterHead;
        if (First.isToken(TokenKind::LParen))
        {
            AfterHead = skipBalancedDelimiterAtRawIndex(Position);
        }
        else if (First.isSpliceExpr())
        {
            if (isPreparsedPlaceholderAtRawIndex(Position))
            {
                AfterHead = Position + 1;
            }
            else
            {
                AfterHead = skipBalancedDelimiterAtRawIndex(Position + 1);
            }
        }
        else if (First.isToken(TokenKind::Identifier) || First.isDynamicIdent())
        {
            AfterHead = skipDeclNameAtRawIndex(Position);
        }
        if (!AfterHead.has_value())
        {
            return false;
        }
        const std::optional<std::size_t> AfterSuffixes = skipTypeSegmentSuffixesAtRawIndex(*AfterHead);
        return AfterSuffixes.has_value() && itemAtRawIndex(*AfterSuffixes).isToken(TokenKind::Dot);
    }

    bool TokenCursor::hasDotAfterTypeSegmentSuffixes() const noexcept
    {
        const std::optional<std::size_t> AfterSuffixes = skipTypeSegmentSuffixesAtRawIndex(Position);
        return AfterSuffixes.has_value() && itemAtRawIndex(*AfterSuffixes).isToken(TokenKind::Dot);
    }
} // namespace ink::frontend::parser
