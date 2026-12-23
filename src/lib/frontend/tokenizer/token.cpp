#include "ink/frontend/tokenizer/token.h"
#include "ink/core/support/unicode.h"
#include "ink/frontend/tokenizer/unicode.h"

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
    } // namespace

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

    std::optional<TokenKind> lookupKeyword(std::string_view Spelling) noexcept
    {
        return lookupSpelling(Keywords, Spelling);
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
        std::optional<TokenKind> Result;
        std::size_t Length = 0;
        for (const SpellingEntry& Entry : Symbols)
        {
            if (Entry.Spelling.size() <= Length || Source.size() < Entry.Spelling.size() || Source.compare(0, Entry.Spelling.size(), Entry.Spelling) != 0)
            {
                continue;
            }
            if (Entry.Kind == TokenKind::BangIn || Entry.Kind == TokenKind::BangIs)
            {
                if (Source.size() > Entry.Spelling.size())
                {
                    const core::Utf8DecodeResult Next = core::decodeUtf8(Source, Entry.Spelling.size());
                    if (Next.Valid && unicode::isXidContinue(Next.Value))
                    {
                        continue;
                    }
                }
            }
            Result = Entry.Kind;
            Length = Entry.Spelling.size();
        }
        return Result;
    }
} // namespace ink::frontend::tokenizer
