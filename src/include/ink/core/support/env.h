#ifndef INK_CORE_SUPPORT_ENV_H
#define INK_CORE_SUPPORT_ENV_H

#include <optional>
#include <string>
#include <string_view>

namespace ink::core
{
    // Reads a UTF-8 environment variable; returns std::nullopt when unset or empty.
    std::optional<std::string> readEnvUtf8(std::string_view Name);

    // Reads a UTF-8 environment variable, preserving an explicitly empty value as "".
    std::optional<std::string> readEnvUtf8Raw(std::string_view Name);
} // namespace ink::core

#endif
