#ifndef INK_CORE_CONFIG_REQUEST_CONFIG_H
#define INK_CORE_CONFIG_REQUEST_CONFIG_H

#include "ink/core/config/config_manager.h"
#include "ink/core/diagnostic/diagnostic.h"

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
            std::uint32_t PreprocessorMaxNestingDepth = 256U;
            std::uint32_t ParserMaxRecursionDepth = 128U;

            bool operator==(const FrontendConfigLimits& Other) const noexcept = default;
    };

    struct SemaConfigLimits
    {
            std::uint64_t ComptimeMaxSteps = 1000000U;
            std::uint32_t ComptimeMaxCallDepth = 256U;
            std::uint64_t ComptimeMaxHeapBytes = 67108864U;
            std::uint64_t ComptimeMaxHeapSlots = 1048576U;
            std::uint32_t TemplateMaxInstantiationDepth = 128U;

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
            std::optional<std::string> PreprocessorMaxNestingDepth;
            std::optional<std::string> ParserMaxRecursionDepth;
            std::optional<std::string> ComptimeMaxSteps;
            std::optional<std::string> ComptimeMaxCallDepth;
            std::optional<std::string> ComptimeMaxHeapBytes;
            std::optional<std::string> ComptimeMaxHeapSlots;
            std::optional<std::string> TemplateMaxInstantiationDepth;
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
            ConfigValueSource PreprocessorMaxNestingDepthSource = ConfigValueSource::Default;
            ConfigValueSource ParserMaxRecursionDepthSource = ConfigValueSource::Default;
            ConfigValueSource ComptimeMaxStepsSource = ConfigValueSource::Default;
            ConfigValueSource ComptimeMaxCallDepthSource = ConfigValueSource::Default;
            ConfigValueSource ComptimeMaxHeapBytesSource = ConfigValueSource::Default;
            ConfigValueSource ComptimeMaxHeapSlotsSource = ConfigValueSource::Default;
            ConfigValueSource TemplateMaxInstantiationDepthSource = ConfigValueSource::Default;
    };

    // Resolves and validates per-request frontend and semantic limits without reading or mutating global overrides.
    // Precedence: ExplicitOverrides > ManifestOverrides > EnvironmentSnapshot > config.def defaults.
    [[nodiscard]] std::expected<ResolvedRequestConfig, RequestConfigError> resolveRequestConfig(const ConfigEnvironmentSnapshot& EnvironmentSnapshot, const RequestLimitOverrides& ManifestOverrides, const RequestLimitOverrides& ExplicitOverrides, std::string_view ManifestPath = {});

    // Returns the default limits compiled into config.def without consulting environment overrides.
    FrontendConfigLimits defaultFrontendConfigLimits() noexcept;
    SemaConfigLimits defaultSemaConfigLimits() noexcept;
} // namespace ink::core

#endif
