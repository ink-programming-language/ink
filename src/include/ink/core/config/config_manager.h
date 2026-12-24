#ifndef INK_CORE_CONFIG_MANAGER_H
#define INK_CORE_CONFIG_MANAGER_H

#include "ink/core/support/version.h"

#include <cstddef>
#include <cstdint>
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
    } // namespace detail

    class ConfigManager
    {
        public:
            template <ConfigKind Kind>
            static constexpr std::string_view defaultValue() noexcept
            {
                static_assert(static_cast<std::size_t>(Kind) < static_cast<std::size_t>(ConfigKind::Count), "ConfigKind must refer to a registered config.def entry");
                return detail::ConfigEntries[static_cast<std::size_t>(Kind)].DefaultValue;
            }

            // Read a config.def entry selected at compile time. Environment overrides,
            // including empty values, take priority. Values are copied and each call
            // observes the current environment instead of a cached value.
            // Unregistered enum keys report an ICE and panic.
            template <ConfigKind Kind>
            static std::string get()
            {
                return read(Kind);
            }

            // Read an unsigned decimal size. Malformed or overflowing overrides use the
            // definition's default; invalid size defaults report an ICE and panic.
            template <ConfigKind Kind>
            static std::size_t getSize()
            {
                return readSize(Kind);
            }

            // Read an unsigned 64-bit decimal value without 32-bit host truncation.
            // Malformed or overflowing overrides use the definition's default; invalid
            // defaults report an ICE and panic.
            template <ConfigKind Kind>
            static std::uint64_t getUInt64()
            {
                return readUInt64(Kind);
            }

            // Read an unsigned major.minor.patch version. Invalid overrides use the
            // definition's default; invalid version defaults report an ICE and panic.
            template <ConfigKind Kind>
            static Version getVersion()
            {
                return readVersion(Kind);
            }

            static const char* environmentName(ConfigKind Kind);
            static std::string_view defaultValue(ConfigKind Kind);
            // Capture the raw environment value if present without validating or parsing it.
            static std::optional<std::string> captureEnvironmentValue(ConfigKind Kind);

        private:
            static std::string read(ConfigKind Kind);
            static std::size_t readSize(ConfigKind Kind);
            static std::uint64_t readUInt64(ConfigKind Kind);
            static Version readVersion(ConfigKind Kind);
    };

    inline constexpr Version DefaultInkVersion = *Version::parse(ConfigManager::defaultValue<ConfigKind::InkVersion>());
} // namespace ink::core

#endif
