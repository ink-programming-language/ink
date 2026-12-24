#include "ink/frontend/tokenizer/token.h"
#include "ink/core/support/unicode.h"
#include "ink/frontend/tokenizer/unicode.h"
#include "tokenizer_internal.h"

#include <algorithm>
#include <iterator>
#include <span>

namespace ink::frontend::tokenizer
{
    namespace
    {
        struct SpellingEntry
        {
                TokenKind Kind;
                std::string_view Spelling;
        };

        constexpr SpellingEntry Keywords[] = {
#define INK_KEYWORD(Name, DisplayName, Spelling) {TokenKind::Name, Spelling},
#include "ink/frontend/tokenizer/token.def"
#undef INK_KEYWORD
        };

        constexpr SpellingEntry Symbols[] = {
#define INK_SYMBOL(Name, DisplayName, Spelling) {TokenKind::Name, Spelling},
#include "ink/frontend/tokenizer/token.def"
#undef INK_SYMBOL
        };

        constexpr SpellingEntry Directives[] = {
#define INK_DIRECTIVE(Name, DisplayName, Spelling) {TokenKind::Name, Spelling},
#include "ink/frontend/tokenizer/token.def"
#undef INK_DIRECTIVE
        };

        consteval bool entriesAreSorted(std::span<const SpellingEntry> Entries) noexcept
        {
            for (std::size_t Index = 1; Index < Entries.size(); ++Index)
            {
                if (!(Entries[Index - 1].Spelling < Entries[Index].Spelling))
                {
                    return false;
                }
            }
            return true;
        }

        consteval bool enumRangeIsContiguous(std::span<const SpellingEntry> Entries) noexcept
        {
            if (Entries.empty())
            {
                return false;
            }
            for (std::size_t Index = 1; Index < Entries.size(); ++Index)
            {
                if (static_cast<std::size_t>(Entries[Index].Kind) != static_cast<std::size_t>(Entries[Index - 1].Kind) + 1U)
                {
                    return false;
                }
            }
            return true;
        }

        static_assert(entriesAreSorted(Keywords), "token.def keywords must remain strictly sorted for binary search");
        static_assert(enumRangeIsContiguous(Keywords), "token.def keywords must form a contiguous enum range");
        static_assert(enumRangeIsContiguous(Symbols), "token.def symbols must form a contiguous enum range");
        static_assert(enumRangeIsContiguous(Directives), "token.def directives must form a contiguous enum range");

        std::optional<TokenKind> lookupSpelling(std::span<const SpellingEntry> Entries, std::string_view Spelling) noexcept
        {
            for (const SpellingEntry& Entry : Entries)
            {
                if (Entry.Spelling == Spelling)
                {
                    return Entry.Kind;
                }
            }
            return std::nullopt;
        }

        bool hasXidContinueAt(std::string_view Source, std::size_t Offset) noexcept
        {
            if (Offset >= Source.size())
            {
                return false;
            }
            const core::Utf8DecodeResult Next = core::decodeUtf8(Source, Offset);
            return Next.Valid && unicode::isXidContinue(Next.Value);
        }

        template <typename XidContinuePred>
        constexpr std::optional<TokenKind> matchSymbolPrefixWith(std::string_view Source, XidContinuePred&& HasXidContinueAt) noexcept
        {
            if (Source.empty())
            {
                return std::nullopt;
            }
            const char First = Source[0];
            const char Second = Source.size() > 1 ? Source[1] : '\0';
            const char Third = Source.size() > 2 ? Source[2] : '\0';
            switch (First)
            {
            case '(':
                return TokenKind::LParen;
            case ')':
                return TokenKind::RParen;
            case '[':
                return TokenKind::LBracket;
            case ']':
                return TokenKind::RBracket;
            case '{':
                return TokenKind::LBrace;
            case '}':
                return TokenKind::RBrace;
            case ',':
                return TokenKind::Comma;
            case ';':
                return TokenKind::Semicolon;
            case ':':
                return TokenKind::Colon;
            case '#':
                return TokenKind::Hash;
            case '$':
                return TokenKind::Dollar;
            case '@':
                return TokenKind::At;
            case '_':
                return HasXidContinueAt(Source, 1U) ? std::nullopt : std::optional(TokenKind::Underscore);
            case '~':
                return TokenKind::Tilde;
            case '.':
                if (Second == '.')
                {
                    if (Third == '.')
                    {
                        return TokenKind::Ellipsis;
                    }
                    if (Third == '=')
                    {
                        return TokenKind::DotDotEqual;
                    }
                    return TokenKind::DotDot;
                }
                return TokenKind::Dot;
            case '+':
                return Second == '=' ? TokenKind::PlusAssign : TokenKind::Plus;
            case '-':
                if (Second == '>')
                {
                    return TokenKind::Arrow;
                }
                return Second == '=' ? TokenKind::MinusAssign : TokenKind::Minus;
            case '*':
                return Second == '=' ? TokenKind::StarAssign : TokenKind::Star;
            case '/':
                return Second == '=' ? TokenKind::SlashAssign : TokenKind::Slash;
            case '%':
                return Second == '=' ? TokenKind::PercentAssign : TokenKind::Percent;
            case '^':
                return Second == '=' ? TokenKind::CaretAssign : TokenKind::Caret;
            case '&':
                if (Second == '&')
                {
                    return TokenKind::AmpAmp;
                }
                return Second == '=' ? TokenKind::AmpAssign : TokenKind::Amp;
            case '|':
                if (Second == '|')
                {
                    return TokenKind::PipePipe;
                }
                return Second == '=' ? TokenKind::PipeAssign : TokenKind::Pipe;
            case '<':
                if (Second == '<')
                {
                    return Third == '=' ? TokenKind::ShiftLeftAssign : TokenKind::ShiftLeft;
                }
                return Second == '=' ? TokenKind::LessEqual : TokenKind::Less;
            case '>':
                if (Second == '>')
                {
                    return Third == '=' ? TokenKind::ShiftRightAssign : TokenKind::ShiftRight;
                }
                return Second == '=' ? TokenKind::GreaterEqual : TokenKind::Greater;
            case '=':
                if (Second == '=')
                {
                    return TokenKind::EqualEqual;
                }
                return Second == '>' ? TokenKind::FatArrow : TokenKind::Assign;
            case '?':
                return Second == '.' ? std::optional(TokenKind::QuestionDot) : std::nullopt;
            case '!':
                if (Second == '=')
                {
                    return TokenKind::BangEqual;
                }
                if (Second == 'i' && (Third == 'n' || Third == 's') && !HasXidContinueAt(Source, 3U))
                {
                    return Third == 'n' ? TokenKind::BangIn : TokenKind::BangIs;
                }
                return TokenKind::Bang;
            default:
                return std::nullopt;
            }
        }

        constexpr bool isAsciiWordChar(char Character) noexcept
        {
            return (Character >= 'a' && Character <= 'z') || (Character >= 'A' && Character <= 'Z') || (Character >= '0' && Character <= '9') || Character == '_';
        }

        consteval std::optional<TokenKind> longestSymbolPrefixFromDef(std::string_view Text) noexcept
        {
            std::optional<TokenKind> Best;
            std::size_t BestLength = 0;
            for (const SpellingEntry& Entry : Symbols)
            {
                if (Entry.Spelling.size() > BestLength && Text.starts_with(Entry.Spelling))
                {
                    const bool NeedsBoundary = Entry.Kind == TokenKind::Underscore || Entry.Kind == TokenKind::BangIn || Entry.Kind == TokenKind::BangIs;
                    if (NeedsBoundary && Entry.Spelling.size() < Text.size() && isAsciiWordChar(Text[Entry.Spelling.size()]))
                    {
                        continue;
                    }
                    Best = Entry.Kind;
                    BestLength = Entry.Spelling.size();
                }
            }
            return Best;
        }

        consteval bool verifySymbolMatcherMatchesDef() noexcept
        {
            const auto AsciiXid = [](std::string_view Text, std::size_t Offset) constexpr noexcept
            {
                return Offset < Text.size() && isAsciiWordChar(Text[Offset]);
            };
            for (const SpellingEntry& Entry : Symbols)
            {
                if (matchSymbolPrefixWith(Entry.Spelling, AsciiXid) != Entry.Kind)
                {
                    return false;
                }
                for (std::size_t PrefixLen = 1U; PrefixLen < Entry.Spelling.size(); ++PrefixLen)
                {
                    const std::string_view Prefix = Entry.Spelling.substr(0U, PrefixLen);
                    if (matchSymbolPrefixWith(Prefix, AsciiXid) != longestSymbolPrefixFromDef(Prefix))
                    {
                        return false;
                    }
                }
            }
            if (matchSymbolPrefixWith("_foo", AsciiXid) != std::nullopt)
            {
                return false;
            }
            if (matchSymbolPrefixWith("!in_set", AsciiXid) != TokenKind::Bang || matchSymbolPrefixWith("!isEmpty", AsciiXid) != TokenKind::Bang)
            {
                return false;
            }
            return true;
        }

        static_assert(verifySymbolMatcherMatchesDef(), "matchSymbolPrefix must stay synchronized with every INK_SYMBOL in token.def");
    } // namespace

    std::size_t detail::xidContinueEnd(std::string_view Text, std::size_t Offset) noexcept
    {
        while (Offset < Text.size())
        {
            const auto Next = core::decodeUtf8(Text, Offset);
            if (!Next.Valid || !unicode::isXidContinue(Next.Value))
            {
                break;
            }
            Offset += Next.Length;
        }
        return Offset;
    }

    const char* tokenKindName(TokenKind Kind) noexcept
    {
        switch (Kind)
        {
#define INK_TOKEN(Name, DisplayName) \
    case TokenKind::Name:            \
        return DisplayName;
#define INK_KEYWORD(Name, DisplayName, Spelling) INK_TOKEN(Name, DisplayName)
#define INK_SYMBOL(Name, DisplayName, Spelling) INK_TOKEN(Name, DisplayName)
#define INK_DIRECTIVE(Name, DisplayName, Spelling) INK_TOKEN(Name, DisplayName)
#include "ink/frontend/tokenizer/token.def"
#undef INK_DIRECTIVE
#undef INK_SYMBOL
#undef INK_KEYWORD
#undef INK_TOKEN
        }
        return "UNKNOWN";
    }

    std::string_view tokenSpelling(TokenKind Kind) noexcept
    {
        switch (Kind)
        {
#define INK_KEYWORD(Name, DisplayName, Spelling) \
    case TokenKind::Name:                        \
        return Spelling;
#define INK_SYMBOL(Name, DisplayName, Spelling) INK_KEYWORD(Name, DisplayName, Spelling)
#define INK_DIRECTIVE(Name, DisplayName, Spelling) INK_KEYWORD(Name, DisplayName, Spelling)
#include "ink/frontend/tokenizer/token.def"
#undef INK_DIRECTIVE
#undef INK_SYMBOL
#undef INK_KEYWORD
        default:
            return {};
        }
    }

    std::string describeTokenKind(TokenKind Kind)
    {
        if (Kind == TokenKind::EndOfFile)
        {
            return "end of file";
        }
        const std::string_view Spelling = tokenSpelling(Kind);
        if (!Spelling.empty())
        {
            return "'" + std::string(Spelling) + "'";
        }
        return tokenKindName(Kind);
    }

    bool isKeyword(TokenKind Kind) noexcept
    {
        return Kind >= Keywords[0].Kind && Kind <= Keywords[std::size(Keywords) - 1].Kind;
    }

    bool isSymbol(TokenKind Kind) noexcept
    {
        return Kind >= Symbols[0].Kind && Kind <= Symbols[std::size(Symbols) - 1].Kind;
    }

    bool isDirective(TokenKind Kind) noexcept
    {
        return Kind >= Directives[0].Kind && Kind <= Directives[std::size(Directives) - 1].Kind;
    }

    std::size_t identifierPrefixLength(std::string_view Text) noexcept
    {
        const auto First = core::decodeUtf8(Text, 0);
        if (!First.Valid || (First.Value != '_' && !unicode::isXidStart(First.Value)))
        {
            return 0;
        }
        return detail::xidContinueEnd(Text, First.Length);
    }

    TokenKind classifyIdentifier(std::string_view Normalized) noexcept
    {
        return Normalized == "_" ? TokenKind::Underscore : lookupKeyword(Normalized).value_or(TokenKind::Identifier);
    }

    std::optional<TokenKind> lookupKeyword(std::string_view Spelling) noexcept
    {
        const auto Found = std::lower_bound(std::begin(Keywords), std::end(Keywords), Spelling, [](const SpellingEntry& Entry, std::string_view Query) noexcept
                                            {
                                                return Entry.Spelling < Query;
                                            });
        if (Found != std::end(Keywords) && Found->Spelling == Spelling)
        {
            return Found->Kind;
        }
        return std::nullopt;
    }

    std::optional<TokenKind> lookupSymbol(std::string_view Spelling) noexcept
    {
        return lookupSpelling(Symbols, Spelling);
    }

    std::optional<TokenKind> lookupDirective(std::string_view Spelling) noexcept
    {
        return lookupSpelling(Directives, Spelling);
    }

    std::optional<TokenKind> matchSymbolPrefix(std::string_view Source) noexcept
    {
        return matchSymbolPrefixWith(Source, hasXidContinueAt);
    }
} // namespace ink::frontend::tokenizer
