#include "ink/core/config/request_config.h"
#include "ink/core/diagnostic/diagnostic_builder.h"

#include <charconv>
#include <limits>
#include <system_error>
#include <utility>

namespace ink::core
{
    namespace
    {
        struct SelectedBudgetInput
        {
                ConfigValueSource Source = ConfigValueSource::Default;
                std::string RawValue;
        };

        SelectedBudgetInput selectSource(ConfigKind Kind, const ConfigEnvironmentSnapshot& EnvironmentSnapshot, const std::optional<std::string>& ManifestValue, const std::optional<std::string>& ExplicitValue)
        {
            if (ExplicitValue.has_value())
            {
                return {ConfigValueSource::ExplicitOverride, *ExplicitValue};
            }
            if (ManifestValue.has_value())
            {
                return {ConfigValueSource::Manifest, *ManifestValue};
            }
            if (const auto& EnvValue = EnvironmentSnapshot.rawValue(Kind); EnvValue.has_value())
            {
                return {ConfigValueSource::Environment, *EnvValue};
            }
            return {ConfigValueSource::Default, std::string(ConfigManager::defaultValue(Kind))};
        }

        std::expected<std::uint64_t, std::string> parseBudgetUInt64(std::string_view Text, std::uint64_t MinValue, std::uint64_t MaxValue)
        {
            if (Text.empty())
            {
                return std::unexpected(std::string("value must be a non-empty unsigned decimal integer"));
            }
            for (const char Ch : Text)
            {
                if (Ch < '0' || Ch > '9')
                {
                    return std::unexpected(std::string("value must contain only ASCII decimal digits without sign or whitespace"));
                }
            }
            std::uint64_t Value = 0;
            const auto Result = std::from_chars(Text.data(), Text.data() + Text.size(), Value);
            if (Result.ec == std::errc::result_out_of_range)
            {
                return std::unexpected("value exceeds maximum representable limit (" + std::to_string(MaxValue) + ")");
            }
            if (Result.ec != std::errc{} || Result.ptr != Text.data() + Text.size())
            {
                return std::unexpected(std::string("value is not a valid unsigned decimal integer"));
            }
            if (Value < MinValue)
            {
                return std::unexpected("value must be at least " + std::to_string(MinValue));
            }
            if (Value > MaxValue)
            {
                return std::unexpected("value exceeds maximum representable limit (" + std::to_string(MaxValue) + ")");
            }
            return Value;
        }

        template <typename TargetType>
        std::expected<TargetType, RequestConfigError> resolveBudgetField(ConfigKind Kind, const char* KeyName, const ConfigEnvironmentSnapshot& EnvironmentSnapshot, const std::optional<std::string>& ManifestValue, const std::optional<std::string>& ExplicitValue, std::uint64_t MinValue, std::uint64_t MaxValue, std::string_view ManifestPath, ConfigValueSource& OutSource)
        {
            const SelectedBudgetInput Selected = selectSource(Kind, EnvironmentSnapshot, ManifestValue, ExplicitValue);
            OutSource = Selected.Source;
            auto Parsed = parseBudgetUInt64(Selected.RawValue, MinValue, MaxValue);
            if (!Parsed)
            {
                return std::unexpected(RequestConfigError{Kind, Selected.Source, KeyName, Selected.RawValue, std::string(configValueSourceName(Selected.Source)) + " value '" + Selected.RawValue + "' for '" + KeyName + "': " + Parsed.error(), std::string(ManifestPath)});
            }
            return static_cast<TargetType>(*Parsed);
        }

        std::uint64_t parseDefaultOrFallback(ConfigKind Kind, std::uint64_t Fallback) noexcept
        {
            const std::string_view DefaultText = ConfigManager::defaultValue(Kind);
            std::uint64_t Value = 0;
            const auto Result = std::from_chars(DefaultText.data(), DefaultText.data() + DefaultText.size(), Value);
            if (Result.ec != std::errc{} || Result.ptr != DefaultText.data() + DefaultText.size())
            {
                return Fallback;
            }
            return Value;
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
        const auto Index = static_cast<std::size_t>(Kind);
        if (Index < Values.size())
        {
            Values[Index] = std::move(RawValue);
        }
    }

    const std::optional<std::string>& ConfigEnvironmentSnapshot::rawValue(ConfigKind Kind) const noexcept
    {
        static const std::optional<std::string> Empty;
        const auto Index = static_cast<std::size_t>(Kind);
        if (Index >= Values.size())
        {
            return Empty;
        }
        return Values[Index];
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

    std::expected<ResolvedRequestConfig, RequestConfigError> resolveRequestConfig(const ConfigEnvironmentSnapshot& EnvironmentSnapshot, const RequestLimitOverrides& ManifestOverrides, const RequestLimitOverrides& ExplicitOverrides, std::string_view ManifestPath)
    {
        ResolvedRequestConfig Resolved;
        constexpr std::uint64_t MaxU32 = std::numeric_limits<std::uint32_t>::max();
        constexpr std::uint64_t MaxU64 = std::numeric_limits<std::uint64_t>::max();

        auto PreprocDepth = resolveBudgetField<std::uint32_t>(ConfigKind::PreprocessorMaxNestingDepth, "PreprocessorMaxNestingDepth", EnvironmentSnapshot, ManifestOverrides.PreprocessorMaxNestingDepth, ExplicitOverrides.PreprocessorMaxNestingDepth, 1U, MaxU32, ManifestPath, Resolved.PreprocessorMaxNestingDepthSource);
        if (!PreprocDepth)
        {
            return std::unexpected(std::move(PreprocDepth.error()));
        }
        Resolved.Frontend.PreprocessorMaxNestingDepth = *PreprocDepth;

        auto ParserDepth = resolveBudgetField<std::uint32_t>(ConfigKind::ParserMaxRecursionDepth, "ParserMaxRecursionDepth", EnvironmentSnapshot, ManifestOverrides.ParserMaxRecursionDepth, ExplicitOverrides.ParserMaxRecursionDepth, 1U, MaxU32, ManifestPath, Resolved.ParserMaxRecursionDepthSource);
        if (!ParserDepth)
        {
            return std::unexpected(std::move(ParserDepth.error()));
        }
        Resolved.Frontend.ParserMaxRecursionDepth = *ParserDepth;

        auto Steps = resolveBudgetField<std::uint64_t>(ConfigKind::ComptimeMaxSteps, "ComptimeMaxSteps", EnvironmentSnapshot, ManifestOverrides.ComptimeMaxSteps, ExplicitOverrides.ComptimeMaxSteps, 1U, MaxU64, ManifestPath, Resolved.ComptimeMaxStepsSource);
        if (!Steps)
        {
            return std::unexpected(std::move(Steps.error()));
        }
        Resolved.Sema.ComptimeMaxSteps = *Steps;

        auto CallDepth = resolveBudgetField<std::uint32_t>(ConfigKind::ComptimeMaxCallDepth, "ComptimeMaxCallDepth", EnvironmentSnapshot, ManifestOverrides.ComptimeMaxCallDepth, ExplicitOverrides.ComptimeMaxCallDepth, 1U, MaxU32, ManifestPath, Resolved.ComptimeMaxCallDepthSource);
        if (!CallDepth)
        {
            return std::unexpected(std::move(CallDepth.error()));
        }
        Resolved.Sema.ComptimeMaxCallDepth = *CallDepth;

        auto HeapBytes = resolveBudgetField<std::uint64_t>(ConfigKind::ComptimeMaxHeapBytes, "ComptimeMaxHeapBytes", EnvironmentSnapshot, ManifestOverrides.ComptimeMaxHeapBytes, ExplicitOverrides.ComptimeMaxHeapBytes, 0U, MaxU64, ManifestPath, Resolved.ComptimeMaxHeapBytesSource);
        if (!HeapBytes)
        {
            return std::unexpected(std::move(HeapBytes.error()));
        }
        Resolved.Sema.ComptimeMaxHeapBytes = *HeapBytes;

        auto HeapSlots = resolveBudgetField<std::uint64_t>(ConfigKind::ComptimeMaxHeapSlots, "ComptimeMaxHeapSlots", EnvironmentSnapshot, ManifestOverrides.ComptimeMaxHeapSlots, ExplicitOverrides.ComptimeMaxHeapSlots, 0U, MaxU64, ManifestPath, Resolved.ComptimeMaxHeapSlotsSource);
        if (!HeapSlots)
        {
            return std::unexpected(std::move(HeapSlots.error()));
        }
        Resolved.Sema.ComptimeMaxHeapSlots = *HeapSlots;

        auto TemplateDepth = resolveBudgetField<std::uint32_t>(ConfigKind::TemplateMaxInstantiationDepth, "TemplateMaxInstantiationDepth", EnvironmentSnapshot, ManifestOverrides.TemplateMaxInstantiationDepth, ExplicitOverrides.TemplateMaxInstantiationDepth, 1U, MaxU32, ManifestPath, Resolved.TemplateMaxInstantiationDepthSource);
        if (!TemplateDepth)
        {
            return std::unexpected(std::move(TemplateDepth.error()));
        }
        Resolved.Sema.TemplateMaxInstantiationDepth = *TemplateDepth;

        return Resolved;
    }

    FrontendConfigLimits defaultFrontendConfigLimits() noexcept
    {
        return FrontendConfigLimits{
            static_cast<std::uint32_t>(parseDefaultOrFallback(ConfigKind::PreprocessorMaxNestingDepth, 256U)),
            static_cast<std::uint32_t>(parseDefaultOrFallback(ConfigKind::ParserMaxRecursionDepth, 128U)),
        };
    }

    SemaConfigLimits defaultSemaConfigLimits() noexcept
    {
        return SemaConfigLimits{
            parseDefaultOrFallback(ConfigKind::ComptimeMaxSteps, 1000000U),
            static_cast<std::uint32_t>(parseDefaultOrFallback(ConfigKind::ComptimeMaxCallDepth, 256U)),
            parseDefaultOrFallback(ConfigKind::ComptimeMaxHeapBytes, 67108864U),
            parseDefaultOrFallback(ConfigKind::ComptimeMaxHeapSlots, 1048576U),
            static_cast<std::uint32_t>(parseDefaultOrFallback(ConfigKind::TemplateMaxInstantiationDepth, 128U)),
        };
    }
} // namespace ink::core
