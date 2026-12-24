#ifndef INK_CORE_CONFIG_MANAGER_H
#define INK_CORE_CONFIG_MANAGER_H

#include "ink/core/support/version.h"

#include <cstddef>
#include <cstdint>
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
        constexpr std::string_view defaultInkVersionText() noexcept
        {
            std::string_view Result;
#define INK_CONFIG(Kind, EnvironmentName, DefaultValue)       \
    if constexpr (ConfigKind::Kind == ConfigKind::InkVersion) \
    {                                                         \
        Result = DefaultValue;                                \
    }
#include "ink/core/config/config.def"
#undef INK_CONFIG
            return Result;
        }
    } // namespace detail

    inline constexpr Version DefaultInkVersion = *Version::parse(detail::defaultInkVersionText());

    class ConfigManager
    {
        public:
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
} // namespace ink::core

#endif
