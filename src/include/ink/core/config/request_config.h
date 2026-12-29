#ifndef INK_CORE_CONFIG_REQUEST_CONFIG_H
#define INK_CORE_CONFIG_REQUEST_CONFIG_H

#include "ink/core/config/config_manager.h"
#include "ink/core/diagnostic/diagnostic.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <expected>
#include <optional>
#include <string>
#include <string_view>

namespace ink::core
{
    enum class ConfigValueSource : std::uint8_t
    {
        Default,
        Environment,
        Manifest,
        ExplicitOverride,
    };

    const char* configValueSourceName(ConfigValueSource Source) noexcept;

    struct FrontendConfigLimits
    {
#define INK_CONFIG_FRONTEND_LIMIT(Kind, EnvironmentName, SnakeKey, CliFlag, TomlKey, Type, DefaultValue, Minimum) Type Kind{DefaultValue};
#include "ink/core/config/config.def"
#undef INK_CONFIG_FRONTEND_LIMIT

            constexpr FrontendConfigLimits clamped() const noexcept
            {
                FrontendConfigLimits Clamped = *this;
#define INK_CONFIG_FRONTEND_LIMIT(Kind, EnvironmentName, SnakeKey, CliFlag, TomlKey, Type, DefaultValue, Minimum) Clamped.Kind = std::max<Type>(Clamped.Kind, Type{Minimum});
#include "ink/core/config/config.def"
#undef INK_CONFIG_FRONTEND_LIMIT
                return Clamped;
            }

            bool operator==(const FrontendConfigLimits& Other) const noexcept = default;
    };

    struct SemaConfigLimits
    {
#define INK_CONFIG_SEMA_LIMIT(Kind, EnvironmentName, SnakeKey, CliFlag, TomlKey, Type, DefaultValue, Minimum) Type Kind{DefaultValue};
#include "ink/core/config/config.def"
#undef INK_CONFIG_SEMA_LIMIT

            bool operator==(const SemaConfigLimits& Other) const noexcept = default;
    };

    // Captures raw environment variable presence and text at tool startup without validating shadowed values.
    // Unregistered ConfigKind values trigger ConfigNotFound ICE consistently with ConfigManager.
    class ConfigEnvironmentSnapshot final
    {
        public:
            ConfigEnvironmentSnapshot() = default;

            static ConfigEnvironmentSnapshot captureCurrentEnvironment();

            void setRaw(ConfigKind Kind, std::optional<std::string> RawValue);
            const std::optional<std::string>& rawValue(ConfigKind Kind) const;

        private:
            std::array<std::optional<std::string>, static_cast<std::size_t>(ConfigKind::Count)> Values;
    };

    struct RequestLimitOverrides
    {
#define INK_CONFIG_LIMIT(Group, Kind, EnvironmentName, SnakeKey, CliFlag, TomlKey, Type, DefaultValue, Minimum) std::optional<std::string> Kind;
#include "ink/core/config/config.def"
#undef INK_CONFIG_LIMIT
    };

    struct RequestLimitInput
    {
            ConfigValueSource Source = ConfigValueSource::Default;
            std::string RawValue;
    };

    struct RequestLimitInputs
    {
            RequestLimitInput InkVersion{ConfigValueSource::Default, std::string(ConfigManager::defaultValue<ConfigKind::InkVersion>())};
#define INK_CONFIG_LIMIT(Group, Kind, EnvironmentName, SnakeKey, CliFlag, TomlKey, Type, DefaultValue, Minimum) RequestLimitInput Kind{ConfigValueSource::Default, #DefaultValue};
#include "ink/core/config/config.def"
#undef INK_CONFIG_LIMIT
    };

    struct RequestConfigError
    {
            ConfigKind Kind = ConfigKind::Count;
            ConfigValueSource Source = ConfigValueSource::Default;
            std::string KeyName;
            std::string RawValue;
            std::string Description;
            std::string ManifestPath;

            Diagnostic toDiagnostic() const;
    };

    struct ResolvedRequestConfig
    {
            Version InkVersion = DefaultInkVersion;
            FrontendConfigLimits Frontend;
            SemaConfigLimits Sema;
            RequestLimitInputs Inputs;
    };

    // Resolves and validates per-request InkVersion and frontend/semantic limits without reading or mutating global overrides.
    // Precedence for numeric limits: ExplicitOverrides > ManifestOverrides > EnvironmentSnapshot > config.def defaults.
    // Precedence for InkVersion: ExplicitInkVersion > EnvironmentSnapshot > DefaultInkVersion (independent of manifest).
    [[nodiscard]] std::expected<ResolvedRequestConfig, RequestConfigError> resolveRequestConfig(const ConfigEnvironmentSnapshot& EnvironmentSnapshot, const RequestLimitOverrides& ManifestOverrides, const RequestLimitOverrides& ExplicitOverrides, std::string_view ManifestPath = {}, std::optional<std::string_view> ExplicitInkVersion = std::nullopt);
} // namespace ink::core

#endif
