#ifndef INK_CORE_SUPPORT_JSON_STRING_H
#define INK_CORE_SUPPORT_JSON_STRING_H

#include <string>
#include <string_view>

namespace ink::core
{
    // Identical escaping for embedded content and complete JSON string tokens.
    std::string escapeJsonContent(std::string_view Text);
    std::string quoteJsonString(std::string_view Text);
} // namespace ink::core

#endif
