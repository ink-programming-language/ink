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
#define INK_CONFIG(Kind, EnvironmentName, DefaultValue)
#define INK_CONFIG_LIMIT(Group, Kind, EnvironmentName, Type, DefaultValue, Minimum) INK_FIELD_##Group(Type, Kind, DefaultValue)
#define INK_FIELD_Frontend(Type, Kind, DefaultValue) Type Kind{DefaultValue};
#define INK_FIELD_Sema(Type, Kind, DefaultValue)
#include "ink/core/config/config.def"
#undef INK_FIELD_Sema
#undef INK_FIELD_Frontend
#undef INK_CONFIG_LIMIT
#undef INK_CONFIG

            constexpr FrontendConfigLimits clamped() const noexcept
            {
                FrontendConfigLimits Clamped = *this;
#define INK_CONFIG(Kind, EnvironmentName, DefaultValue)
#define INK_CONFIG_LIMIT(Group, Kind, EnvironmentName, Type, DefaultValue, Minimum) INK_CLAMP_##Group(Type, Kind, Minimum)
#define INK_CLAMP_Frontend(Type, Kind, Minimum) Clamped.Kind = std::max<Type>(Clamped.Kind, Type{Minimum});
#define INK_CLAMP_Sema(Type, Kind, Minimum)
#include "ink/core/config/config.def"
#undef INK_CLAMP_Sema
#undef INK_CLAMP_Frontend
#undef INK_CONFIG_LIMIT
#undef INK_CONFIG
                return Clamped;
            }

            bool operator==(const FrontendConfigLimits& Other) const noexcept = default;
    };

    struct SemaConfigLimits
    {
#define INK_CONFIG(Kind, EnvironmentName, DefaultValue)
#define INK_CONFIG_LIMIT(Group, Kind, EnvironmentName, Type, DefaultValue, Minimum) INK_FIELD_##Group(Type, Kind, DefaultValue)
#define INK_FIELD_Frontend(Type, Kind, DefaultValue)
#define INK_FIELD_Sema(Type, Kind, DefaultValue) Type Kind{DefaultValue};
#include "ink/core/config/config.def"
#undef INK_FIELD_Sema
#undef INK_FIELD_Frontend
#undef INK_CONFIG_LIMIT
#undef INK_CONFIG

            bool operator==(const SemaConfigLimits& Other) const noexcept = default;
    };

    // Captures raw environment variable presence and text at tool startup without validating shadowed values.
    class ConfigEnvironmentSnapshot final
    {
        public:
            ConfigEnvironmentSnapshot() = default;

            static ConfigEnvironmentSnapshot captureCurrentEnvironment();

            void setRaw(ConfigKind Kind, std::optional<std::string> RawValue);
            const std::optional<std::string>& rawValue(ConfigKind Kind) const noexcept;

        private:
            std::array<std::optional<std::string>, static_cast<std::size_t>(ConfigKind::Count)> Values;
    };

    struct RequestLimitOverrides
    {
#define INK_CONFIG(Kind, EnvironmentName, DefaultValue)
#define INK_CONFIG_LIMIT(Group, Kind, EnvironmentName, Type, DefaultValue, Minimum) std::optional<std::string> Kind;
#include "ink/core/config/config.def"
#undef INK_CONFIG_LIMIT
#undef INK_CONFIG
    };

    struct RequestLimitInput
    {
            ConfigValueSource Source = ConfigValueSource::Default;
            std::string RawValue;
    };

    struct RequestLimitInputs
    {
#define INK_CONFIG(Kind, EnvironmentName, DefaultValue)
#define INK_CONFIG_LIMIT(Group, Kind, EnvironmentName, Type, DefaultValue, Minimum) RequestLimitInput Kind{ConfigValueSource::Default, #DefaultValue};
#include "ink/core/config/config.def"
#undef INK_CONFIG_LIMIT
#undef INK_CONFIG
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
            FrontendConfigLimits Frontend;
            SemaConfigLimits Sema;
            RequestLimitInputs Inputs;
    };

    // Resolves and validates per-request frontend and semantic limits without reading or mutating global overrides.
    // Precedence: ExplicitOverrides > ManifestOverrides > EnvironmentSnapshot > config.def defaults.
    [[nodiscard]] std::expected<ResolvedRequestConfig, RequestConfigError> resolveRequestConfig(const ConfigEnvironmentSnapshot& EnvironmentSnapshot, const RequestLimitOverrides& ManifestOverrides, const RequestLimitOverrides& ExplicitOverrides, std::string_view ManifestPath = {});
} // namespace ink::core

#endif
