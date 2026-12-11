#include "ink/frontend/parser/token_cursor.h"
#include "ink/core/name/name_pool.h"
#include "ink/frontend/ast/ast_expr.h"
#include "ink/frontend/ast/ast_visitor.h"

#include <cassert>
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

        bool isAsciiDigit(char Ch) noexcept
        {
            return Ch >= '0' && Ch <= '9';
        }

        Token reconstructToken(const ast::QuoteRawToken& Raw)
        {
            Token Entry;
            Entry.Kind = Raw.Kind;
            Entry.Span = Raw.Span;
            switch (Raw.Kind)
            {
            case TokenKind::Identifier:
                Entry.Payload = IdentifierInfo{std::string(core::NamePool::instance().text(Raw.Identifier))};
                break;
            case TokenKind::IntegerLiteral:
            case TokenKind::FloatLiteral:
                Entry.Payload = NumericInfo{Raw.NumericBase};
                break;
            case TokenKind::StringLiteral:
                Entry.Payload = StringInfo{Raw.StringMode, std::string(Raw.StringDecoded)};
                break;
            case TokenKind::CharLiteral:
                Entry.Payload = CharInfo{Raw.CharValue, Raw.CharRaw};
                break;
            default:
                break;
            }
            return Entry;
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
    } // namespace

    TokenCursor::TokenCursor(std::span<const Token> Tokens, std::string_view SourceText)
        : DirectTokens(Tokens),
          SourceText(SourceText),
          IsReplay(false)
    {
        if (!DirectTokens.empty())
        {
            EofSentinel = Token{TokenKind::EndOfFile, core::SourceRange(DirectTokens.back().Span.getEnd()), {}};
        }
    }

    TokenCursor::TokenCursor(std::vector<ReplayEntry> ReplayEntries)
        : ReplayEntries(std::move(ReplayEntries)),
          IsReplay(true)
    {
        if (!this->ReplayEntries.empty())
        {
            EofSentinel = Token{TokenKind::EndOfFile, core::SourceRange(this->ReplayEntries.back().TokenValue.Span.getEnd()), {}};
        }
    }

    void TokenCursor::appendQuoteTokens(std::span<const ast::QuoteToken> QuoteTokens, std::vector<ReplayEntry>& Out, std::uint32_t SubstitutionOwner, std::uint32_t& NextSpliceIndex)
    {
        for (const ast::QuoteToken& Item : QuoteTokens)
        {
            switch (Item.Kind)
            {
            case ast::QuoteTokenKind::RawToken:
                Out.push_back(ReplayEntry{reconstructToken(Item.Raw), false, {}, Item.Raw.NumericRaw});
                break;
            case ast::QuoteTokenKind::Splice:
                {
                    // Current-quote splice materialized with this replay's absolute SubstitutionOwner.
                    Token Placeholder;
                    Placeholder.Kind = TokenKind::Dollar;
                    Placeholder.Span = Item.Span;
                    Out.push_back(ReplayEntry{Placeholder, true, PreparsedSpliceInfo{Item.Splice, SubstitutionOwner, NextSpliceIndex++, Item.Span}, {}});
                    break;
                }
            case ast::QuoteTokenKind::Substitution:
                {
                    // Preserve an outer quote substitution with its original owner and index without double-wrapping or consuming an inner splice index.
                    Token Placeholder;
                    Placeholder.Kind = TokenKind::Dollar;
                    Placeholder.Span = Item.Span;
                    const auto* ExistingSplice = ast::dynCast<ast::SpliceExpr>(Item.Splice);
                    const bool HasSubstitution = ExistingSplice != nullptr && ExistingSplice->isQuoteSubstitution();
                    ast::Expr* InnerExpr = ExistingSplice != nullptr ? ExistingSplice->Inner : Item.Splice;
                    const std::uint32_t SubOwner = HasSubstitution ? ExistingSplice->SubstitutionOwner : ast::SpliceExpr::InvalidSubstitutionOwner;
                    const std::uint32_t SubIndex = HasSubstitution ? ExistingSplice->SubstitutionIndex : ast::SpliceExpr::InvalidSubstitutionIndex;
                    Out.push_back(ReplayEntry{Placeholder, true, PreparsedSpliceInfo{InnerExpr, SubOwner, SubIndex, Item.Span}, {}});
                    break;
                }
            case ast::QuoteTokenKind::SpliceBraceGroup:
                {
                    // '${ ... }' passes through untouched without stripping '$'.
                    const core::SourceLocation OpenBegin = Item.OpenSpan.getBegin();
                    const core::SourceLocation OpenMid = OpenBegin.getLocWithOffset(1);
                    const core::SourceLocation OpenEnd = Item.OpenSpan.getEnd();
                    Out.push_back(ReplayEntry{Token{TokenKind::Dollar, core::SourceRange(OpenBegin, OpenMid), {}}, false, {}, {}});
                    Out.push_back(ReplayEntry{Token{TokenKind::LBrace, core::SourceRange(OpenMid, OpenEnd), {}}, false, {}, {}});
                    appendQuoteTokens(Item.Children, Out, SubstitutionOwner, NextSpliceIndex);
                    Out.push_back(ReplayEntry{Token{TokenKind::RBrace, Item.CloseSpan, {}}, false, {}, {}});
                    break;
                }
            case ast::QuoteTokenKind::EscapedSpliceGroup:
                {
                    // Strip one leading '$' per quote level while preserving exact byte adjacency.
                    const std::uint32_t RemainingDollars = Item.DollarCount > 1 ? Item.DollarCount - 1 : 0;
                    const core::SourceLocation Base = Item.OpenSpan.getBegin().getLocWithOffset(1);
                    for (std::uint32_t Index = 0; Index < RemainingDollars; ++Index)
                    {
                        const core::SourceLocation Start = Base.getLocWithOffset(static_cast<core::SourceLocation::IntTy>(Index));
                        const core::SourceLocation End = Base.getLocWithOffset(static_cast<core::SourceLocation::IntTy>(Index + 1));
                        Out.push_back(ReplayEntry{Token{TokenKind::Dollar, core::SourceRange(Start, End), {}}, false, {}, {}});
                    }
                    const core::SourceLocation LParenBegin = Base.getLocWithOffset(static_cast<core::SourceLocation::IntTy>(RemainingDollars));
                    const core::SourceLocation LParenEnd = Item.OpenSpan.getEnd();
                    Out.push_back(ReplayEntry{Token{TokenKind::LParen, core::SourceRange(LParenBegin, LParenEnd), {}}, false, {}, {}});
                    appendQuoteTokens(Item.Children, Out, SubstitutionOwner, NextSpliceIndex);
                    Out.push_back(ReplayEntry{Token{TokenKind::RParen, Item.CloseSpan, {}}, false, {}, {}});
                    break;
                }
            case ast::QuoteTokenKind::DelimitedGroup:
                Out.push_back(ReplayEntry{Token{openingDelimiterKind(Item.Delimiter), Item.OpenSpan, {}}, false, {}, {}});
                appendQuoteTokens(Item.Children, Out, SubstitutionOwner, NextSpliceIndex);
                Out.push_back(ReplayEntry{Token{closingDelimiterKind(Item.Delimiter), Item.CloseSpan, {}}, false, {}, {}});
                break;
            }
        }
    }

    TokenCursor TokenCursor::fromQuoteTokens(std::span<const ast::QuoteToken> QuoteTokens, core::SourceRange ContainerSpan, std::uint32_t SubstitutionOwner)
    {
        assert(SubstitutionOwner != ast::SpliceExpr::InvalidSubstitutionOwner);
        std::vector<ReplayEntry> Entries;
        std::uint32_t NextSpliceIndex = 0;
        appendQuoteTokens(QuoteTokens, Entries, SubstitutionOwner, NextSpliceIndex);
        const core::SourceLocation EofLoc = ContainerSpan.isValid() ? ContainerSpan.getEnd() : (Entries.empty() ? core::SourceLocation{} : Entries.back().TokenValue.Span.getEnd());
        Entries.push_back(ReplayEntry{Token{TokenKind::EndOfFile, core::SourceRange(EofLoc), {}}, false, {}, {}});
        return TokenCursor(std::move(Entries));
    }

    const Token& TokenCursor::tokenAtRawIndex(std::size_t RawIndex) const noexcept
    {
        if (IsReplay)
        {
            if (RawIndex < ReplayEntries.size())
            {
                return ReplayEntries[RawIndex].TokenValue;
            }
            return ReplayEntries.empty() ? EofSentinel : ReplayEntries.back().TokenValue;
        }
        if (RawIndex < DirectTokens.size())
        {
            return DirectTokens[RawIndex];
        }
        return DirectTokens.empty() ? EofSentinel : DirectTokens.back();
    }

    const Token& TokenCursor::peek(std::size_t Offset) const noexcept
    {
        if (PendingSplitToken.has_value())
        {
            if (Offset == 0)
            {
                return *PendingSplitToken;
            }
            return tokenAtRawIndex(Position + Offset - 1);
        }
        return tokenAtRawIndex(Position + Offset);
    }

    const Token& TokenCursor::advance() noexcept
    {
        if (PendingSplitToken.has_value())
        {
            LastConsumed = *PendingSplitToken;
            LastNumericRaw = {};
            PendingSplitToken.reset();
            return LastConsumed;
        }
        if (IsReplay)
        {
            const std::size_t Count = ReplayEntries.size();
            if (Position < Count)
            {
                LastConsumed = ReplayEntries[Position].TokenValue;
                LastNumericRaw = ReplayEntries[Position].NumericRaw;
                if (Position + 1 < Count && !LastConsumed.is(TokenKind::EndOfFile))
                {
                    ++Position;
                }
                return LastConsumed;
            }
            LastConsumed = EofSentinel;
            LastNumericRaw = {};
            return LastConsumed;
        }
        const std::size_t Count = DirectTokens.size();
        if (Position < Count)
        {
            LastConsumed = DirectTokens[Position];
            LastNumericRaw = {};
            if (Position + 1 < Count && !LastConsumed.is(TokenKind::EndOfFile))
            {
                ++Position;
            }
            return LastConsumed;
        }
        LastConsumed = EofSentinel;
        LastNumericRaw = {};
        return LastConsumed;
    }

    const Token& TokenCursor::previous() const noexcept
    {
        return LastConsumed;
    }

    bool TokenCursor::atEnd() const noexcept
    {
        return !PendingSplitToken.has_value() && peek().is(TokenKind::EndOfFile);
    }

    bool TokenCursor::isPreparsedSplice(std::size_t Offset) const noexcept
    {
        if (!IsReplay)
        {
            return false;
        }
        if (PendingSplitToken.has_value())
        {
            if (Offset == 0)
            {
                return false;
            }
            --Offset;
        }
        const std::size_t Target = Position + Offset;
        return Target < ReplayEntries.size() && ReplayEntries[Target].IsSplice;
    }

    PreparsedSpliceInfo TokenCursor::consumePreparsedSplice() noexcept
    {
        assert(isPreparsedSplice(0));
        const ReplayEntry& Entry = ReplayEntries[Position];
        const PreparsedSpliceInfo Info = Entry.SpliceInfo;
        LastConsumed = Entry.TokenValue;
        LastNumericRaw = {};
        if (Position + 1 < ReplayEntries.size())
        {
            ++Position;
        }
        return Info;
    }

    bool TokenCursor::consumeNullableQuestion(core::SourceRange& OutSpan) noexcept
    {
        if (peek().is(TokenKind::Question))
        {
            OutSpan = advance().Span;
            return true;
        }
        if (peek().is(TokenKind::NullCoalesce))
        {
            const Token Combined = advance();
            const core::SourceLocation Begin = Combined.Span.getBegin();
            const core::SourceLocation Mid = Begin.getLocWithOffset(1);
            const core::SourceLocation End = Combined.Span.getEnd();
            const core::SourceRange FirstSpan = Mid.isValid() ? core::SourceRange(Begin, Mid) : Combined.Span;
            const core::SourceRange SecondSpan = Mid.isValid() ? core::SourceRange(Mid, End) : Combined.Span;
            LastConsumed = Token{TokenKind::Question, FirstSpan, {}};
            LastNumericRaw = {};
            PendingSplitToken = Token{TokenKind::Question, SecondSpan, {}};
            OutSpan = FirstSpan;
            return true;
        }
        return false;
    }

    bool TokenCursor::trySplitDecimalTupleIndex(const Token& FloatToken, std::string_view& FirstDigits, core::SourceRange& FirstSpan, std::string_view& SecondDigits, core::SourceRange& SecondSpan) const noexcept
    {
        if (!FloatToken.is(TokenKind::FloatLiteral))
        {
            return false;
        }
        const std::string_view RawText = raw(FloatToken);
        const std::size_t DotIndex = RawText.find('.');
        if (DotIndex == std::string_view::npos || DotIndex == 0 || DotIndex + 1 >= RawText.size())
        {
            return false;
        }
        for (std::size_t Index = 0; Index < RawText.size(); ++Index)
        {
            if (Index == DotIndex)
            {
                continue;
            }
            if (!isAsciiDigit(RawText[Index]))
            {
                return false;
            }
        }
        FirstDigits = RawText.substr(0, DotIndex);
        SecondDigits = RawText.substr(DotIndex + 1);
        const core::SourceLocation Begin = FloatToken.Span.getBegin();
        const core::SourceLocation DotBegin = Begin.getLocWithOffset(static_cast<core::SourceLocation::IntTy>(DotIndex));
        const core::SourceLocation SecondBegin = Begin.getLocWithOffset(static_cast<core::SourceLocation::IntTy>(DotIndex + 1));
        FirstSpan = core::SourceRange(Begin, DotBegin);
        SecondSpan = core::SourceRange(SecondBegin, FloatToken.Span.getEnd());
        return true;
    }

    std::string_view TokenCursor::raw(const Token& Entry) const noexcept
    {
        if (IsReplay)
        {
            if (Position < ReplayEntries.size() && ReplayEntries[Position].TokenValue.Span == Entry.Span && !ReplayEntries[Position].NumericRaw.empty())
            {
                return ReplayEntries[Position].NumericRaw;
            }
            if (Position > 0 && ReplayEntries[Position - 1].TokenValue.Span == Entry.Span && !ReplayEntries[Position - 1].NumericRaw.empty())
            {
                return ReplayEntries[Position - 1].NumericRaw;
            }
            if (!LastNumericRaw.empty() && LastConsumed.Span == Entry.Span)
            {
                return LastNumericRaw;
            }
            return tokenizer::tokenSpelling(Entry.Kind);
        }
        if (Entry.Span.isInvalid() || Entry.Span.getEnd().getByteOffset() > SourceText.size())
        {
            return {};
        }
        return SourceText.substr(Entry.Span.getBegin().getByteOffset(), Entry.Span.size());
    }

    std::string_view TokenCursor::currentRaw() const noexcept
    {
        return raw(peek());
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
        return (Position << 1U) | (PendingSplitToken.has_value() ? 0U : 1U);
    }

    bool TokenCursor::hasTopLevelSemicolonBeforeRParen() const noexcept
    {
        std::size_t ParenDepth = 0;
        std::size_t BracketDepth = 0;
        std::size_t BraceDepth = 0;
        for (std::size_t Offset = 0;; ++Offset)
        {
            const Token& Entry = peek(Offset);
            if (Entry.is(TokenKind::EndOfFile))
            {
                return false;
            }
            if (isPreparsedSplice(Offset))
            {
                continue;
            }
            switch (Entry.Kind)
            {
            case TokenKind::LParen:
                ++ParenDepth;
                break;
            case TokenKind::RParen:
                if (ParenDepth == 0 && BracketDepth == 0 && BraceDepth == 0)
                {
                    return false;
                }
                if (ParenDepth > 0)
                {
                    --ParenDepth;
                }
                break;
            case TokenKind::LBracket:
                ++BracketDepth;
                break;
            case TokenKind::RBracket:
                if (BracketDepth > 0)
                {
                    --BracketDepth;
                }
                break;
            case TokenKind::LBrace:
                ++BraceDepth;
                break;
            case TokenKind::RBrace:
                if (BraceDepth > 0)
                {
                    --BraceDepth;
                }
                break;
            case TokenKind::Semicolon:
                if (ParenDepth == 0 && BracketDepth == 0 && BraceDepth == 0)
                {
                    return true;
                }
                break;
            default:
                break;
            }
        }
    }
} // namespace ink::frontend::parser
