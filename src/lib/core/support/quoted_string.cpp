#include "ink/core/support/quoted_string.h"

#include "ink/core/support/macro_utils.h"
#include "ink/core/support/unicode.h"

#include <spdlog/fmt/fmt.h>

#include <cstdint>

namespace ink::core
{
    std::string quotedString(std::string_view Text)
    {
        return fmt::format("{:?}", Text);
    }

    std::string quotedCharacter(char32_t Value)
    {
        INK_RETURN_IF(isPrintableAscii(Value) && Value != U'\'' && Value != U'\\', std::string{'\'', static_cast<char>(Value), '\''});
        return fmt::format("'\\u{{{:X}}}'", static_cast<std::uint32_t>(Value));
    }
} // namespace ink::core
