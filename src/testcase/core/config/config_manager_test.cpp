#include "../../diagnostic_coverage.h"
#include "../support/environment_test_support.h"

#include "ink/core/config/config_manager.h"
#include "ink/core/config/request_config.h"
#include "ink/core/diagnostic/diagnostic_formatter.h"

#include <cstdint>
#include <limits>
#include <string>
#include <string_view>

namespace ink::core::test
{
    static_assert(std::string_view(ConfigManager::environmentName<ConfigKind::InkVersion>()) == "INK_VERSION");
    static_assert(ConfigManager::defaultValue<ConfigKind::InkVersion>() == "0.0.3");
    static_assert(DefaultInkVersion == Version(0, 0, 3));
    static_assert(FrontendConfigLimits{0U, 0U}.clamped().PreprocessorMaxNestingDepth == 1U);
    static_assert(FrontendConfigLimits{0U, 0U}.clamped().ParserMaxRecursionDepth == 1U);

    // All runtime config lookups and snapshot accesses print ConfigNotFound ICE and terminate for unregistered enum values.
    TEST(ConfigManagerDeathTest, MissingKeysReportICEAndPanic)
    {
        EXPECT_DEATH(static_cast<void>(ConfigManager::environmentName(ConfigKind::Count)), "internal compiler error\\[INK-C0001\\]");
        EXPECT_DEATH(static_cast<void>(ConfigManager::defaultValue(ConfigKind::Count)), "internal compiler error\\[INK-C0001\\]");
        EXPECT_DEATH(static_cast<void>(ConfigManager::captureEnvironmentValue(static_cast<ConfigKind>(-1))), "internal compiler error\\[INK-C0001\\]");
        ConfigEnvironmentSnapshot Snapshot;
        EXPECT_DEATH(Snapshot.setRaw(ConfigKind::Count, "1"), "internal compiler error\\[INK-C0001\\]");
        EXPECT_DEATH(static_cast<void>(Snapshot.rawValue(ConfigKind::Count)), "internal compiler error\\[INK-C0001\\]");
        INK_ASSERT_ICE(static_cast<void>(ConfigManager::captureEnvironmentValue(ConfigKind::Count)), ConfigNotFound, ::testing::ContainsRegex("internal compiler error\\[INK-C0001\\]: configuration key .* is not registered"));
    }

    // Raw environment capture reflects absence, present overrides, and later changes without altering defaults.
    TEST(ConfigManagerTest, CapturesRawEnvironmentValuesAndDefaults)
    {
        ScopedEnvironmentVariable Environment(ConfigManager::environmentName<ConfigKind::InkVersion>());
        ASSERT_TRUE(Environment.set(nullptr));
        EXPECT_EQ(ConfigManager::defaultValue(ConfigKind::InkVersion), "0.0.3");
        EXPECT_FALSE(ConfigManager::captureEnvironmentValue(ConfigKind::InkVersion).has_value());

        ASSERT_TRUE(Environment.set("2.3.4"));
        EXPECT_EQ(ConfigManager::captureEnvironmentValue(ConfigKind::InkVersion), "2.3.4");
        ASSERT_TRUE(Environment.set("9.8.7"));
        EXPECT_EQ(ConfigManager::captureEnvironmentValue(ConfigKind::InkVersion), "9.8.7");
        ASSERT_TRUE(Environment.set(nullptr));
        EXPECT_FALSE(ConfigManager::captureEnvironmentValue(ConfigKind::InkVersion).has_value());
    }

    // InkVersion resolves through the same request resolver: ExplicitInkVersion > INK_VERSION > DefaultInkVersion, rejecting malformed active values without fallback.
    TEST(ConfigManagerTest, ResolvesAndValidatesInkVersionThroughRequestConfig)
    {
        const auto Defaults = resolveRequestConfig({}, {}, {});
        ASSERT_TRUE(Defaults.has_value());
        EXPECT_EQ(Defaults->InkVersion, DefaultInkVersion);
        EXPECT_EQ(Defaults->Inputs.InkVersion.Source, ConfigValueSource::Default);
        EXPECT_EQ(Defaults->Inputs.InkVersion.RawValue, "0.0.3");

        // Boundary versions from the environment snapshot are parsed cleanly.
        constexpr auto Maximum = std::numeric_limits<std::uint32_t>::max();
        ConfigEnvironmentSnapshot Snapshot;
        Snapshot.setRaw(ConfigKind::InkVersion, "0.0.0");
        const auto ZeroVer = resolveRequestConfig(Snapshot, {}, {});
        ASSERT_TRUE(ZeroVer.has_value());
        EXPECT_EQ(ZeroVer->InkVersion, Version(0, 0, 0));
        EXPECT_EQ(ZeroVer->Inputs.InkVersion.Source, ConfigValueSource::Environment);

        Snapshot.setRaw(ConfigKind::InkVersion, "4294967295.4294967295.4294967295");
        const auto MaxVer = resolveRequestConfig(Snapshot, {}, {});
        ASSERT_TRUE(MaxVer.has_value());
        EXPECT_EQ(MaxVer->InkVersion, Version(Maximum, Maximum, Maximum));

        // ExplicitInkVersion overrides and shadows an invalid INK_VERSION environment variable.
        Snapshot.setRaw(ConfigKind::InkVersion, "not-a-version");
        const auto Shadowed = resolveRequestConfig(Snapshot, {}, {}, {}, std::string_view("2.3.4"));
        ASSERT_TRUE(Shadowed.has_value());
        EXPECT_EQ(Shadowed->InkVersion, Version(2, 3, 4));
        EXPECT_EQ(Shadowed->Inputs.InkVersion.Source, ConfigValueSource::ExplicitOverride);
        EXPECT_EQ(Shadowed->Inputs.InkVersion.RawValue, "2.3.4");

        // Active invalid environment and explicit version strings fail cleanly with INK-D0008.
        const char* InvalidValues[] = {
            "",
            "invalid",
            "1",
            "1.2",
            "1.2.3.4",
            ".2.3",
            "1..3",
            "1.2.",
            "-1.2.3",
            "+1.2.3",
            " 1.2.3",
            "1.2.3 ",
            "1.2.3extra",
            "4294967296.0.0",
            "0.4294967296.0",
            "0.0.4294967296",
        };
        for (const char* Value : InvalidValues)
        {
            SCOPED_TRACE(Value);
            Snapshot.setRaw(ConfigKind::InkVersion, Value);
            const auto EnvFailed = resolveRequestConfig(Snapshot, {}, {});
            ASSERT_FALSE(EnvFailed.has_value());
            EXPECT_EQ(EnvFailed.error().Kind, ConfigKind::InkVersion);
            EXPECT_EQ(EnvFailed.error().Source, ConfigValueSource::Environment);
            EXPECT_EQ(EnvFailed.error().KeyName, "INK_VERSION");
            EXPECT_EQ(EnvFailed.error().toDiagnostic().Kind, DiagnosticKind::DriverInvalidConfigOverride);

            const auto ExplicitFailed = resolveRequestConfig({}, {}, {}, {}, std::string_view(Value));
            ASSERT_FALSE(ExplicitFailed.has_value());
            EXPECT_EQ(ExplicitFailed.error().Kind, ConfigKind::InkVersion);
            EXPECT_EQ(ExplicitFailed.error().Source, ConfigValueSource::ExplicitOverride);
            EXPECT_EQ(ExplicitFailed.error().KeyName, "InkVersion");
            EXPECT_EQ(ExplicitFailed.error().toDiagnostic().Kind, DiagnosticKind::DriverInvalidConfigOverride);
        }
    }

    // Every registered budget uses its typed default, minimum and destination width in the request resolver.
    TEST(ConfigManagerTest, ValidatesEveryRequestLimitAgainstItsDeclaredRange)
    {
        const auto Defaults = resolveRequestConfig({}, {}, {});
        ASSERT_TRUE(Defaults.has_value());
        EXPECT_EQ(Defaults->Frontend, FrontendConfigLimits{});
        EXPECT_EQ(Defaults->Sema, SemaConfigLimits{});
        const auto Check = [](ConfigKind Kind, std::optional<std::string> RequestLimitOverrides::* Field, std::uint64_t Minimum, std::uint64_t Maximum)
        {
            SCOPED_TRACE(ConfigManager::environmentName(Kind));
            RequestLimitOverrides Override;
            Override.*Field = std::to_string(Minimum);
            ASSERT_TRUE(resolveRequestConfig({}, {}, Override).has_value());
            Override.*Field = std::to_string(Maximum);
            ASSERT_TRUE(resolveRequestConfig({}, {}, Override).has_value());
            for (const std::string& BadValue : {std::string("-1"), std::string(" 1"), std::string("+1"), std::string("1x"), std::string(), Maximum == std::numeric_limits<std::uint64_t>::max() ? std::string("18446744073709551616") : std::to_string(Maximum + 1U)})
            {
                Override.*Field = BadValue;
                const auto Failed = resolveRequestConfig({}, {}, Override);
                ASSERT_FALSE(Failed.has_value());
                EXPECT_EQ(Failed.error().Kind, Kind);
                EXPECT_EQ(Failed.error().RawValue, BadValue);
                EXPECT_EQ(Failed.error().Source, ConfigValueSource::ExplicitOverride);
            }
            Override.*Field = "0";
            EXPECT_EQ(resolveRequestConfig({}, {}, Override).has_value(), Minimum == 0);
        };
#define INK_CONFIG_LIMIT(Group, Kind, EnvironmentName, SnakeKey, CliFlag, TomlKey, Type, DefaultValue, Minimum) \
    EXPECT_EQ(Defaults->Inputs.Kind.Source, ConfigValueSource::Default);                                        \
    EXPECT_EQ(Defaults->Inputs.Kind.RawValue, ConfigManager::defaultValue(ConfigKind::Kind));                   \
    EXPECT_EQ(ResolvedRequestConfig{}.Inputs.Kind.RawValue, #DefaultValue);                                     \
    Check(ConfigKind::Kind, &RequestLimitOverrides::Kind, Minimum, std::numeric_limits<Type>::max());
#include "ink/core/config/config.def"
#undef INK_CONFIG_LIMIT
    }

    // Capturing an environment value detaches the request from later process changes, including invalid overrides.
    TEST(ConfigManagerTest, CapturesTheUnparsedEnvironmentOnce)
    {
        ScopedEnvironmentVariable ParserDepth(ConfigManager::environmentName(ConfigKind::ParserMaxRecursionDepth));
        ASSERT_TRUE(ParserDepth.set("0004"));
        const auto Snapshot = ConfigEnvironmentSnapshot::captureCurrentEnvironment();
        ASSERT_TRUE(ParserDepth.set("invalid"));
        EXPECT_EQ(Snapshot.rawValue(ConfigKind::ParserMaxRecursionDepth), "0004");
        EXPECT_EQ(ConfigEnvironmentSnapshot::captureCurrentEnvironment().rawValue(ConfigKind::ParserMaxRecursionDepth), "invalid");
    }

    // Model an explicitly empty environment value even on hosts whose environment setter deletes it. Only absent values select defaults.
    TEST(ConfigManagerTest, DistinguishesEmptyAndAbsentSnapshotLimits)
    {
        ConfigEnvironmentSnapshot Snapshot;
        constexpr auto Kind = ConfigKind::ParserMaxRecursionDepth;
        Snapshot.setRaw(Kind, "");
        ASSERT_TRUE(Snapshot.rawValue(Kind).has_value());
        EXPECT_TRUE(Snapshot.rawValue(Kind)->empty());
        const auto Empty = resolveRequestConfig(Snapshot, {}, {});
        ASSERT_FALSE(Empty);
        EXPECT_EQ(Empty.error().Kind, Kind);
        EXPECT_EQ(Empty.error().Source, ConfigValueSource::Environment);
        EXPECT_TRUE(Empty.error().RawValue.empty());

        RequestLimitOverrides Manifest;
        Manifest.ParserMaxRecursionDepth = "16";
        const auto Shadowed = resolveRequestConfig(Snapshot, Manifest, {});
        ASSERT_TRUE(Shadowed);
        EXPECT_EQ(Shadowed->Frontend.ParserMaxRecursionDepth, 16U);
        EXPECT_EQ(Shadowed->Inputs.ParserMaxRecursionDepth.Source, ConfigValueSource::Manifest);

        Snapshot.setRaw(Kind, std::nullopt);
        EXPECT_FALSE(Snapshot.rawValue(Kind));
        const auto Absent = resolveRequestConfig(Snapshot, {}, {});
        ASSERT_TRUE(Absent);
        EXPECT_EQ(Absent->Inputs.ParserMaxRecursionDepth.Source, ConfigValueSource::Default);
        EXPECT_EQ(Absent->Frontend.ParserMaxRecursionDepth, FrontendConfigLimits{}.ParserMaxRecursionDepth);
    }

    // Request config merges explicit > manifest > environment > default, isolates requests, accepts zero heap budgets and small explicit template depths, and ignores shadowed invalid values.
    TEST(ConfigManagerTest, ResolvesRequestConfigPrecedenceIsolationAndBoundaries)
    {
        ConfigEnvironmentSnapshot SnapshotA;
        SnapshotA.setRaw(ConfigKind::ComptimeMaxSteps, "not_a_number");
        SnapshotA.setRaw(ConfigKind::ComptimeMaxCallDepth, "512");
        SnapshotA.setRaw(ConfigKind::ComptimeMaxHeapBytes, "0");
        SnapshotA.setRaw(ConfigKind::ComptimeMaxHeapSlots, "0");
        SnapshotA.setRaw(ConfigKind::TemplateMaxInstantiationDepth, "200");
        SnapshotA.setRaw(ConfigKind::PreprocessorMaxNestingDepth, "64");

        RequestLimitOverrides ManifestA;
        ManifestA.ComptimeMaxSteps = "2000";
        ManifestA.TemplateMaxInstantiationDepth = "64";
        ManifestA.ParserMaxRecursionDepth = "96";

        RequestLimitOverrides ExplicitA;
        ExplicitA.TemplateMaxInstantiationDepth = "00016";

        // Shadowed invalid env value for ComptimeMaxSteps does not fail when overridden by ManifestA.
        const auto ResolvedA = resolveRequestConfig(SnapshotA, ManifestA, ExplicitA, "pkg/ink.toml");
        ASSERT_TRUE(ResolvedA.has_value());
        EXPECT_EQ(ResolvedA->Sema.ComptimeMaxSteps, 2000U);
        EXPECT_EQ(ResolvedA->Inputs.ComptimeMaxSteps.Source, ConfigValueSource::Manifest);
        EXPECT_EQ(ResolvedA->Sema.ComptimeMaxCallDepth, 512U);
        EXPECT_EQ(ResolvedA->Inputs.ComptimeMaxCallDepth.Source, ConfigValueSource::Environment);
        EXPECT_EQ(ResolvedA->Sema.ComptimeMaxHeapBytes, 0U);
        EXPECT_EQ(ResolvedA->Sema.ComptimeMaxHeapSlots, 0U);
        EXPECT_EQ(ResolvedA->Sema.TemplateMaxInstantiationDepth, 16U);
        EXPECT_EQ(ResolvedA->Inputs.TemplateMaxInstantiationDepth.Source, ConfigValueSource::ExplicitOverride);
        ExplicitA.TemplateMaxInstantiationDepth.reset();
        EXPECT_EQ(ResolvedA->Inputs.TemplateMaxInstantiationDepth.RawValue, "00016");
        EXPECT_EQ(ResolvedA->Inputs.ComptimeMaxSteps.RawValue, "2000");
        EXPECT_EQ(ResolvedA->Inputs.ComptimeMaxCallDepth.RawValue, "512");
        EXPECT_EQ(ResolvedA->Frontend.PreprocessorMaxNestingDepth, 64U);
        EXPECT_EQ(ResolvedA->Frontend.ParserMaxRecursionDepth, 96U);

        // A second independent request sees only its own defaults and explicit values without cross-request leakage.
        const ConfigEnvironmentSnapshot EmptySnapshot;
        const auto ResolvedB = resolveRequestConfig(EmptySnapshot, {}, {});
        ASSERT_TRUE(ResolvedB.has_value());
        EXPECT_EQ(ResolvedB->Frontend, FrontendConfigLimits{});
        EXPECT_EQ(ResolvedB->Sema, SemaConfigLimits{});

        // Active invalid environment value reports INK-D0008 with the INK_* environment variable name once without duplication.
        const auto EnvFailure = resolveRequestConfig(SnapshotA, {}, {});
        ASSERT_FALSE(EnvFailure.has_value());
        EXPECT_EQ(EnvFailure.error().Source, ConfigValueSource::Environment);
        EXPECT_EQ(EnvFailure.error().KeyName, "INK_COMPTIME_MAX_STEPS");
        const Diagnostic EnvDiag = EnvFailure.error().toDiagnostic();
        EXPECT_EQ(EnvDiag.Kind, DiagnosticKind::DriverInvalidConfigOverride);
        const std::string EnvMessage = formatDiagnosticMessage(EnvDiag).Message;
        const std::size_t FirstKeyPos = EnvMessage.find("INK_COMPTIME_MAX_STEPS");
        ASSERT_NE(FirstKeyPos, std::string::npos);
        EXPECT_EQ(EnvMessage.find("INK_COMPTIME_MAX_STEPS", FirstKeyPos + 1U), std::string::npos);

        // Active invalid manifest value reports INK-W0002 with the manifest key name included in the description.
        RequestLimitOverrides BadManifest;
        BadManifest.ComptimeMaxSteps = "0";
        const auto ManifestFailure = resolveRequestConfig(EmptySnapshot, BadManifest, {}, "app/ink.toml");
        ASSERT_FALSE(ManifestFailure.has_value());
        EXPECT_EQ(ManifestFailure.error().Source, ConfigValueSource::Manifest);
        const Diagnostic ManifestDiag = ManifestFailure.error().toDiagnostic();
        EXPECT_EQ(ManifestDiag.Kind, DiagnosticKind::WorkspaceManifestParseFailed);
        EXPECT_NE(formatDiagnosticMessage(ManifestDiag).Message.find("ComptimeMaxSteps"), std::string::npos);

        RequestLimitOverrides BadSteps;
        BadSteps.ComptimeMaxSteps = "18446744073709551616";
        const auto Overflow = resolveRequestConfig(EmptySnapshot, {}, BadSteps);
        ASSERT_FALSE(Overflow.has_value());
        EXPECT_EQ(Overflow.error().toDiagnostic().Kind, DiagnosticKind::DriverInvalidConfigOverride);
        EXPECT_NE(Overflow.error().Description.find("18446744073709551615"), std::string::npos);
    }

#ifndef _WIN32
    // POSIX permits present-but-empty environment values, which captureCurrentEnvironment preserves as empty strings rather than absent values.
    TEST(ConfigManagerTest, CapturesPresentEmptyEnvironmentValuesOnPosix)
    {
        ScopedEnvironmentVariable Environment(ConfigManager::environmentName<ConfigKind::InkVersion>());
        ASSERT_TRUE(Environment.set(""));
        const auto Captured = ConfigManager::captureEnvironmentValue(ConfigKind::InkVersion);
        ASSERT_TRUE(Captured.has_value());
        EXPECT_TRUE(Captured->empty());
    }
#endif
} // namespace ink::core::test
