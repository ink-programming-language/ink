#ifndef INK_CORE_SUPPORT_QUOTED_STRING_H
#define INK_CORE_SUPPORT_QUOTED_STRING_H

#include <string>
#include <string_view>

namespace ink::core
{
    std::string quotedString(std::string_view Text);
} // namespace ink::core

#endif
