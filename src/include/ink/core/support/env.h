#ifndef INK_CORE_SUPPORT_ENV_H
#define INK_CORE_SUPPORT_ENV_H

#include <expected>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>

namespace ink::core
{
    // Reads a UTF-8 environment variable; returns std::nullopt when unset or empty.
    std::optional<std::string> readEnvUtf8(std::string_view Name);

    // Reads a UTF-8 environment variable, preserving an explicitly empty value as "".
    std::optional<std::string> readEnvUtf8Raw(std::string_view Name);

    // Resolves $INK_HOME, or falls back to $USERPROFILE/.ink (Windows) / $HOME/.ink (POSIX).
    // Returns std::nullopt when none of those environment variables are set, or an error string if INK_HOME is invalid UTF-8.
    std::expected<std::optional<std::filesystem::path>, std::string> resolveDefaultInkHomeDir();
} // namespace ink::core

#endif
