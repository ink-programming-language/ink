#include "ink/lexical/identifier.h"

#include "ink/core/support/expected.h"
#include "ink/core/support/macro_utils.h"
#include "ink/core/support/unicode.h"
#include "ink/lexical/unicode.h"

#include <algorithm>
#include <iterator>
#include <span>

namespace ink::lexical
{
    namespace
    {
        constexpr std::string_view KeywordSpellings[] = {
#define INK_KEYWORD(Name, DisplayName, Spelling) Spelling,
#include "ink/lexical/keywords.def"
#undef INK_KEYWORD
        };

        consteval bool keywordSpellingsAreSorted(std::span<const std::string_view> Entries) noexcept
        {
            for (std::size_t Index = 1U; Index < Entries.size(); ++Index)
            {
                INK_RETURN_IF(!(Entries[Index - 1U] < Entries[Index]), false);
            }
            return true;
        }

        static_assert(keywordSpellingsAreSorted(KeywordSpellings), "keywords.def must remain strictly sorted for binary search");
    } // namespace

    std::size_t xidContinueEnd(std::string_view Text, std::size_t Offset) noexcept
    {
        while (Offset < Text.size())
        {
            const auto Next = core::decodeUtf8(Text, Offset);
            if (!Next.Valid || !isXidContinue(Next.Value))
            {
                break;
            }
            Offset += Next.Length;
        }
        return Offset;
    }

    std::size_t identifierPrefixLength(std::string_view Text) noexcept
    {
        const auto First = core::decodeUtf8(Text, 0U);
        INK_RETURN_IF(!First.Valid || (First.Value != '_' && !isXidStart(First.Value)), 0U);
        return xidContinueEnd(Text, First.Length);
    }

    std::optional<std::size_t> lookupKeywordIndex(std::string_view Normalized) noexcept
    {
        const auto Found = std::lower_bound(std::begin(KeywordSpellings), std::end(KeywordSpellings), Normalized);
        if (Found != std::end(KeywordSpellings) && *Found == Normalized)
        {
            return static_cast<std::size_t>(Found - std::begin(KeywordSpellings));
        }
        return std::nullopt;
    }

    bool isKeywordSpelling(std::string_view Normalized) noexcept
    {
        return lookupKeywordIndex(Normalized).has_value();
    }

    bool isReservedIdentifier(std::string_view Normalized) noexcept
    {
        return Normalized == "_" || isKeywordSpelling(Normalized);
    }

    std::expected<std::string, IdentifierError> normalizeIdentifierSegment(std::string_view Segment)
    {
        INK_RETURN_UNEXPECTED_IF(Segment.empty(), IdentifierError{IdentifierErrorKind::Empty, "empty identifier segment is not permitted", {}});
        INK_RETURN_UNEXPECTED_IF(identifierPrefixLength(Segment) != Segment.size(), IdentifierError{IdentifierErrorKind::InvalidSyntax, "identifier segment must be one complete UTF-8 identifier", {}});
        std::string Normalized;
        INK_RETURN_UNEXPECTED_IF(!normalizeNfc(Segment, Normalized), IdentifierError{IdentifierErrorKind::NormalizationFailed, "failed to normalize identifier segment to Unicode NFC", {}});
        INK_RETURN_UNEXPECTED_IF(Normalized == "_", IdentifierError{IdentifierErrorKind::StandaloneUnderscore, "standalone '_' is not a valid identifier", Normalized});
        INK_RETURN_UNEXPECTED_IF(isKeywordSpelling(Normalized), IdentifierError{IdentifierErrorKind::ReservedKeyword, "keyword '" + Normalized + "' is not a valid identifier", Normalized});
        return Normalized;
    }
} // namespace ink::lexical
