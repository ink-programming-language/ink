#ifndef INK_CORE_CONFIG_MANAGER_H
#define INK_CORE_CONFIG_MANAGER_H

#include "ink/core/support/version.h"

#include <cstddef>
#include <iterator>
#include <optional>
#include <string>
#include <string_view>

namespace ink::core
{
    enum class ConfigKind : std::size_t
    {
#define INK_CONFIG(Kind, EnvironmentName, DefaultValue) Kind,
#include "ink/core/config/config.def"
#undef INK_CONFIG
        Count,
    };

    namespace detail
    {
        struct ConfigEntry
        {
                const char* EnvironmentName;
                std::string_view DefaultValue;
        };

        inline constexpr ConfigEntry ConfigEntries[] = {
#define INK_CONFIG(Kind, EnvironmentName, DefaultValue) {EnvironmentName, DefaultValue},
#include "ink/core/config/config.def"
#undef INK_CONFIG
        };

        static_assert(std::size(ConfigEntries) == static_cast<std::size_t>(ConfigKind::Count));

        std::size_t checkedConfigIndex(ConfigKind Kind);
    } // namespace detail

    // Read-only registry metadata and raw environment variable lookup for config.def entries.
    // All typed parsing, precedence merging, and range validation happen through resolveRequestConfig().
    class ConfigManager final
    {
        public:
            template <ConfigKind Kind>
            static constexpr const char* environmentName() noexcept
            {
                static_assert(static_cast<std::size_t>(Kind) < static_cast<std::size_t>(ConfigKind::Count), "ConfigKind must refer to a registered config.def entry");
                return detail::ConfigEntries[static_cast<std::size_t>(Kind)].EnvironmentName;
            }

            template <ConfigKind Kind>
            static constexpr std::string_view defaultValue() noexcept
            {
                static_assert(static_cast<std::size_t>(Kind) < static_cast<std::size_t>(ConfigKind::Count), "ConfigKind must refer to a registered config.def entry");
                return detail::ConfigEntries[static_cast<std::size_t>(Kind)].DefaultValue;
            }

            // Runtime lookup helpers report ConfigNotFound ICE and panic for unregistered enum values.
            static const char* environmentName(ConfigKind Kind);
            static std::string_view defaultValue(ConfigKind Kind);
            // Capture the raw environment value if present without validating or parsing it.
            static std::optional<std::string> captureEnvironmentValue(ConfigKind Kind);
    };

    inline constexpr Version DefaultInkVersion = []() consteval
    {
        constexpr auto Parsed = Version::parse(ConfigManager::defaultValue<ConfigKind::InkVersion>());
        static_assert(Parsed.has_value(), "InkVersion default in config.def must be a valid Major.Minor.Patch version");
        return *Parsed;
    }();
} // namespace ink::core

#endif
