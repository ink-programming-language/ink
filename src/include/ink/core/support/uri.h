#ifndef INK_CORE_SUPPORT_URI_H
#define INK_CORE_SUPPORT_URI_H

#include <optional>
#include <string>
#include <string_view>

namespace ink::core
{
    std::string percentDecode(std::string_view Input);
    std::string filePathToUri(std::string_view Path);
    std::optional<std::string> uriToFilePath(std::string_view Uri);
} // namespace ink::core

#endif
