#ifndef INK_FRONTEND_TOKENIZER_UNICODE_H
#define INK_FRONTEND_TOKENIZER_UNICODE_H

#include "ink/lexical/unicode.h"

#include <optional>
#include <string>
#include <string_view>

namespace ink::frontend::tokenizer::unicode
{
    using lexical::isXidContinue;
    using lexical::isXidStart;
    using lexical::normalizeNfc;

    // ASCII case-insensitive, but spaces and hyphens must match exactly.
    std::optional<char32_t> lookupName(std::string_view Name);
} // namespace ink::frontend::tokenizer::unicode

#endif
