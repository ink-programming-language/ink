#include "ink/core/config/request_config.h"
#include "ink/core/diagnostic/diagnostic_builder.h"
#include "ink/core/diagnostic/diagnostic_engine.h"
#include "ink/core/numeric/numeric_literal.h"

#include <limits>
#include <system_error>
#include <utility>

namespace ink::core
{
    namespace
    {
        std::size_t checkedConfigIndex(ConfigKind Kind)
        {
            const auto Index = static_cast<std::size_t>(Kind);
            if (Index >= static_cast<std::size_t>(ConfigKind::Count))
            {
                DiagnosticEngine{}.reportICE<DiagnosticKind::ConfigNotFound>({}, Index);
            }
            return Index;
        }

        std::optional<RequestLimitInput> selectOverride(ConfigKind Kind, const ConfigEnvironmentSnapshot& EnvironmentSnapshot, const std::optional<std::string>& ManifestValue, const std::optional<std::string>& ExplicitValue)
        {
            if (ExplicitValue.has_value())
            {
                return RequestLimitInput{ConfigValueSource::ExplicitOverride, *ExplicitValue};
            }
            if (ManifestValue.has_value())
            {
                return RequestLimitInput{ConfigValueSource::Manifest, *ManifestValue};
            }
            if (const auto& EnvValue = EnvironmentSnapshot.rawValue(Kind); EnvValue.has_value())
            {
                return RequestLimitInput{ConfigValueSource::Environment, *EnvValue};
            }
            return std::nullopt;
        }

        template <std::unsigned_integral T>
        std::expected<T, RequestConfigError> parseLimit(ConfigKind Kind, const char* KeyName, const RequestLimitInput& Input, T Minimum, std::string_view ManifestPath)
        {
            const auto Value = parseUnsignedDecimal<T>(Input.RawValue);
            if (Value && *Value >= Minimum)
            {
                return *Value;
            }
            std::string Reason;
            if (Value)
            {
                Reason = "value must be at least " + std::to_string(Minimum);
            }
            else if (Value.error() == std::errc::result_out_of_range)
            {
                Reason = "value exceeds maximum representable limit (" + std::to_string(std::numeric_limits<T>::max()) + ")";
            }
            else
            {
                Reason = "value must be a non-empty sequence of ASCII decimal digits without sign or whitespace";
            }
            std::string Description = std::string(configValueSourceName(Input.Source)) + " value '" + Input.RawValue + "'";
            if (Input.Source == ConfigValueSource::Manifest)
            {
                Description += " for '";
                Description += KeyName;
                Description.push_back('\'');
            }
            Description += ": ";
            Description += Reason;
            return std::unexpected(RequestConfigError{Kind, Input.Source, KeyName, Input.RawValue, std::move(Description), std::string(ManifestPath)});
        }

        std::expected<Version, RequestConfigError> parseVersionInput(const char* KeyName, const RequestLimitInput& Input)
        {
            if (const auto Parsed = Version::parse(Input.RawValue))
            {
                return *Parsed;
            }
            std::string Description = std::string(configValueSourceName(Input.Source)) + " value '" + Input.RawValue + "': value must be a valid Major.Minor.Patch version with unsigned 32-bit decimal components";
            return std::unexpected(RequestConfigError{ConfigKind::InkVersion, Input.Source, KeyName, Input.RawValue, std::move(Description), {}});
        }
    } // namespace

    const char* configValueSourceName(ConfigValueSource Source) noexcept
    {
        switch (Source)
        {
        case ConfigValueSource::Default:
            return "default";
        case ConfigValueSource::Environment:
            return "environment";
        case ConfigValueSource::Manifest:
            return "manifest";
        case ConfigValueSource::ExplicitOverride:
            return "explicit override";
        }
        return "unknown";
    }

    ConfigEnvironmentSnapshot ConfigEnvironmentSnapshot::captureCurrentEnvironment()
    {
        ConfigEnvironmentSnapshot Snapshot;
        for (std::size_t Index = 0; Index < static_cast<std::size_t>(ConfigKind::Count); ++Index)
        {
            const auto Kind = static_cast<ConfigKind>(Index);
            Snapshot.Values[Index] = ConfigManager::captureEnvironmentValue(Kind);
        }
        return Snapshot;
    }

    void ConfigEnvironmentSnapshot::setRaw(ConfigKind Kind, std::optional<std::string> RawValue)
    {
        Values[checkedConfigIndex(Kind)] = std::move(RawValue);
    }

    const std::optional<std::string>& ConfigEnvironmentSnapshot::rawValue(ConfigKind Kind) const
    {
        return Values[checkedConfigIndex(Kind)];
    }

    Diagnostic RequestConfigError::toDiagnostic() const
    {
        if (Source == ConfigValueSource::Manifest)
        {
            const std::string Path = ManifestPath.empty() ? std::string("ink.toml") : ManifestPath;
            return makeDiagnostic<DiagnosticKind::WorkspaceManifestParseFailed>({}, Path, Description);
        }
        return makeDiagnostic<DiagnosticKind::DriverInvalidConfigOverride>({}, KeyName, Description);
    }

    std::expected<ResolvedRequestConfig, RequestConfigError> resolveRequestConfig(const ConfigEnvironmentSnapshot& EnvironmentSnapshot, const RequestLimitOverrides& ManifestOverrides, const RequestLimitOverrides& ExplicitOverrides, std::string_view ManifestPath, std::optional<std::string_view> ExplicitInkVersion)
    {
        ResolvedRequestConfig Resolved;
        std::optional<RequestLimitInput> VersionInput;
        if (ExplicitInkVersion.has_value())
        {
            VersionInput = RequestLimitInput{ConfigValueSource::ExplicitOverride, std::string(*ExplicitInkVersion)};
        }
        else if (const auto& EnvVersion = EnvironmentSnapshot.rawValue(ConfigKind::InkVersion); EnvVersion.has_value())
        {
            VersionInput = RequestLimitInput{ConfigValueSource::Environment, *EnvVersion};
        }
        if (VersionInput.has_value())
        {
            const char* DisplayKey = VersionInput->Source == ConfigValueSource::Environment ? ConfigManager::environmentName<ConfigKind::InkVersion>() : "InkVersion";
            auto ParsedVersion = parseVersionInput(DisplayKey, *VersionInput);
            if (!ParsedVersion)
            {
                return std::unexpected(std::move(ParsedVersion.error()));
            }
            Resolved.InkVersion = *ParsedVersion;
            Resolved.Inputs.InkVersion = std::move(*VersionInput);
        }

#define INK_CONFIG_LIMIT(Group, Kind, EnvironmentName, Type, DefaultValue, Minimum)                                         \
    static_assert(parseUnsignedDecimal<Type>(#DefaultValue) == Type{DefaultValue} && DefaultValue >= Minimum);              \
    if (auto Input = selectOverride(ConfigKind::Kind, EnvironmentSnapshot, ManifestOverrides.Kind, ExplicitOverrides.Kind)) \
    {                                                                                                                       \
        const char* DisplayKey = Input->Source == ConfigValueSource::Environment ? EnvironmentName : #Kind;                 \
        auto Value = parseLimit<Type>(ConfigKind::Kind, DisplayKey, *Input, Minimum, ManifestPath);                         \
        if (!Value)                                                                                                         \
        {                                                                                                                   \
            return std::unexpected(std::move(Value.error()));                                                               \
        }                                                                                                                   \
        Resolved.Group.Kind = *Value;                                                                                       \
        Resolved.Inputs.Kind = std::move(*Input);                                                                           \
    }
#include "ink/core/config/config.def"
#undef INK_CONFIG_LIMIT
        return Resolved;
    }
} // namespace ink::core
