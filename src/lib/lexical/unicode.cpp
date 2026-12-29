#include "ink/lexical/unicode.h"

#include "ink/core/support/macro_utils.h"

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <iterator>
#include <limits>

#include <UnicodeCharSets.h>
#include <utf8proc.h>

namespace ink::lexical
{
    namespace
    {
        static_assert(UTF8PROC_VERSION_MAJOR == 2 && UTF8PROC_VERSION_MINOR == 9 && UTF8PROC_VERSION_PATCH == 0, "Ink requires utf8proc 2.9.0 with Unicode 15.1 data");
    } // namespace

    bool detail::isNonAsciiXidStart(char32_t Value) noexcept
    {
        return std::binary_search(std::begin(XIDStartRanges), std::end(XIDStartRanges), static_cast<std::uint32_t>(Value));
    }

    bool detail::isNonAsciiXidContinue(char32_t Value) noexcept
    {
        return std::binary_search(std::begin(XIDStartRanges), std::end(XIDStartRanges), static_cast<std::uint32_t>(Value)) || std::binary_search(std::begin(XIDContinueRanges), std::end(XIDContinueRanges), static_cast<std::uint32_t>(Value));
    }

    bool normalizeNfc(std::string_view Source, std::string& Output)
    {
        if (core::isAllAscii(Source))
        {
            Output.assign(Source);
            return true;
        }
        INK_RETURN_IF(Source.size() > static_cast<std::size_t>(std::numeric_limits<utf8proc_ssize_t>::max()), false);

        utf8proc_uint8_t* NormalizedData = nullptr;
        const auto Options = static_cast<utf8proc_option_t>(UTF8PROC_STABLE | UTF8PROC_COMPOSE);
        const utf8proc_ssize_t NormalizedLength = utf8proc_map(reinterpret_cast<const utf8proc_uint8_t*>(Source.data()), static_cast<utf8proc_ssize_t>(Source.size()), &NormalizedData, Options);
        if (NormalizedLength < 0)
        {
            std::free(NormalizedData);
            return false;
        }

        const std::string_view Normalized(reinterpret_cast<const char*>(NormalizedData), static_cast<std::size_t>(NormalizedLength));
        Output.assign(Normalized);
        std::free(NormalizedData);
        return true;
    }
} // namespace ink::lexical
