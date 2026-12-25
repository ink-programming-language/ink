#include "ink/core/support/quoted_string.h"

#include <spdlog/fmt/fmt.h>

namespace ink::core
{
    std::string quotedString(std::string_view Text)
    {
        return fmt::format("{:?}", Text);
    }
} // namespace ink::core
