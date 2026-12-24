#include "../../diagnostic_coverage.h"
#include "../support/environment_test_support.h"

#include "ink/core/config/config_manager.h"
#include "ink/core/config/request_config.h"
#include "ink/core/diagnostic/diagnostic_formatter.h"

#include <cstdint>
#include <limits>
#include <type_traits>

namespace ink::core::test
{
    // Config readers return concrete values; callers do not handle a missing-value state.
    static_assert(std::is_same_v<decltype(ConfigManager::get<ConfigKind::ASTArenaInitialSlabBytes>()), std::string>);
    static_assert(std::is_same_v<decltype(ConfigManager::getSize<ConfigKind::ASTArenaInitialSlabBytes>()), std::size_t>);
    static_assert(std::is_same_v<decltype(ConfigManager::getUInt64<ConfigKind::ComptimeMaxSteps>()), std::uint64_t>);
    static_assert(std::is_same_v<decltype(ConfigManager::getVersion<ConfigKind::InkVersion>()), Version>);
    static_assert(ConfigManager::defaultValue<ConfigKind::InkVersion>() == "0.0.1");
    static_assert(ConfigManager::defaultValue<ConfigKind::ASTArenaInitialSlabBytes>() == "4096");
    static_assert(FrontendConfigLimits{0U, 0U}.clamped().PreprocessorMaxNestingDepth == 1U);
    static_assert(FrontendConfigLimits{0U, 0U}.clamped().ParserMaxRecursionDepth == 1U);

    // All readers print the missing key diagnostic and terminate for unregistered enum values.
    TEST(ConfigManagerDeathTest, MissingKeysReportICEAndPanic)
    {
        EXPECT_DEATH(ConfigManager::getSize<ConfigKind::Count>(), "internal compiler error\\[INK-C0001\\]");
        EXPECT_DEATH(ConfigManager::getVersion<ConfigKind::Count>(), "internal compiler error\\[INK-C0001\\]");
        EXPECT_DEATH(ConfigManager::get<static_cast<ConfigKind>(-1)>(), "internal compiler error\\[INK-C0001\\]");
        EXPECT_DEATH(ConfigManager::getSize<static_cast<ConfigKind>(-1)>(), "internal compiler error\\[INK-C0001\\]");
        EXPECT_DEATH(ConfigManager::getVersion<static_cast<ConfigKind>(-1)>(), "internal compiler error\\[INK-C0001\\]");
        INK_ASSERT_ICE(ConfigManager::get<ConfigKind::Count>(), ConfigNotFound, ::testing::ContainsRegex("internal compiler error\\[INK-C0001\\]: configuration key .* is not registered"));
    }

    // Reading a non-size definition through the size and uint64 readers reports the invalid size default and terminates.
    TEST(ConfigManagerDeathTest, InvalidSizeDefaultsReportICEAndPanic)
    {
        ScopedEnvironmentVariable Environment("INK_VERSION");
        ASSERT_TRUE(Environment.set(nullptr));
        EXPECT_DEATH(ConfigManager::getUInt64<ConfigKind::InkVersion>(), "internal compiler error\\[INK-C0002\\]: configuration 'INK_VERSION' has invalid size default '0\\.0\\.1'");
        INK_ASSERT_ICE(ConfigManager::getSize<ConfigKind::InkVersion>(), ConfigInvalidSizeDefault, ::testing::ContainsRegex("internal compiler error\\[INK-C0002\\]: configuration 'INK_VERSION' has invalid size default '0\\.0\\.1'"));
    }

    // Reading a non-version definition through the version reader reports the invalid default and terminates.
    TEST(ConfigManagerDeathTest, InvalidVersionDefaultsReportICEAndPanic)
    {
        ScopedEnvironmentVariable Environment("INK_AST_ARENA_INITIAL_SLAB_BYTES");
        ASSERT_TRUE(Environment.set(nullptr));
        INK_ASSERT_ICE(ConfigManager::getVersion<ConfigKind::ASTArenaInitialSlabBytes>(), ConfigInvalidVersionDefault, ::testing::ContainsRegex("internal compiler error\\[INK-C0003\\]: configuration .* has invalid version default '4096'"));
    }

    // An absent environment override returns the default registered in config.def.
    TEST(ConfigManagerTest, UsesDefaultWhenEnvironmentIsAbsent)
    {
        ScopedEnvironmentVariable Environment("INK_AST_ARENA_INITIAL_SLAB_BYTES");
        ASSERT_TRUE(Environment.set(nullptr));
        EXPECT_EQ(ConfigManager::get<ConfigKind::ASTArenaInitialSlabBytes>(), "4096");
        EXPECT_EQ(ConfigManager::getSize<ConfigKind::ASTArenaInitialSlabBytes>(), 4096U);
    }

    // Reads observe changed environment values while previously returned strings retain their own storage.
    TEST(ConfigManagerTest, CopiesOverridesAndReadsCurrentEnvironment)
    {
        ScopedEnvironmentVariable Environment("INK_AST_ARENA_INITIAL_SLAB_BYTES");
        ASSERT_TRUE(Environment.set("32"));
        const auto First = ConfigManager::get<ConfigKind::ASTArenaInitialSlabBytes>();
        EXPECT_EQ(First, "32");
        EXPECT_EQ(ConfigManager::getSize<ConfigKind::ASTArenaInitialSlabBytes>(), 32U);
        ASSERT_TRUE(Environment.set("64"));
        EXPECT_EQ(ConfigManager::get<ConfigKind::ASTArenaInitialSlabBytes>(), "64");
        EXPECT_EQ(ConfigManager::getSize<ConfigKind::ASTArenaInitialSlabBytes>(), 64U);
        EXPECT_EQ(First, "32");
        ASSERT_TRUE(Environment.set(nullptr));
        EXPECT_EQ(ConfigManager::get<ConfigKind::ASTArenaInitialSlabBytes>(), "4096");
    }

    // Unsigned size conversion preserves both zero and the largest representable size.
    TEST(ConfigManagerTest, AcceptsUnsignedSizeBoundaries)
    {
        ScopedEnvironmentVariable Environment("INK_AST_ARENA_INITIAL_SLAB_BYTES");
        ASSERT_TRUE(Environment.set("0"));
        EXPECT_EQ(ConfigManager::getSize<ConfigKind::ASTArenaInitialSlabBytes>(), 0U);
        const std::string Maximum = std::to_string(std::numeric_limits<std::size_t>::max());
        ASSERT_TRUE(Environment.set(Maximum.c_str()));
        EXPECT_EQ(ConfigManager::getSize<ConfigKind::ASTArenaInitialSlabBytes>(), std::numeric_limits<std::size_t>::max());
    }

    // Invalid decimal syntax and overflow preserve raw overrides but use the default for size reads.
    TEST(ConfigManagerTest, FallsBackForInvalidSizeOverrides)
    {
        ScopedEnvironmentVariable Environment("INK_AST_ARENA_INITIAL_SLAB_BYTES");
        const std::string InvalidValues[] = {
            "invalid",
            "-1",
            "+1",
            "1.5",
            "32extra",
            " 32",
            "32 ",
            std::to_string(std::numeric_limits<std::size_t>::max()) + "0",
        };
        for (const std::string& Value : InvalidValues)
        {
            SCOPED_TRACE(Value);
            ASSERT_TRUE(Environment.set(Value.c_str()));
            EXPECT_EQ(ConfigManager::get<ConfigKind::ASTArenaInitialSlabBytes>(), Value);
            EXPECT_EQ(ConfigManager::getSize<ConfigKind::ASTArenaInitialSlabBytes>(), 4096U);
        }
    }

    // The Ink version uses its registered triplet default when the environment variable is absent.
    TEST(ConfigManagerTest, UsesDefaultInkVersionWhenEnvironmentIsAbsent)
    {
        ScopedEnvironmentVariable Environment("INK_VERSION");
        ASSERT_TRUE(Environment.set(nullptr));
        EXPECT_EQ(ConfigManager::get<ConfigKind::InkVersion>(), "0.0.1");
        EXPECT_EQ(ConfigManager::getVersion<ConfigKind::InkVersion>(), Version(0, 0, 1));
    }

    // Each version read observes the current environment while earlier values and copies remain independent.
    TEST(ConfigManagerTest, CopiesVersionOverridesAndReadsCurrentEnvironment)
    {
        ScopedEnvironmentVariable Environment("INK_VERSION");
        ASSERT_TRUE(Environment.set("2.3.4"));
        auto First = ConfigManager::getVersion<ConfigKind::InkVersion>();
        const auto Copy = First;
        ASSERT_TRUE(Environment.set("9.8.7"));
        EXPECT_EQ(ConfigManager::getVersion<ConfigKind::InkVersion>(), Version(9, 8, 7));
        EXPECT_EQ(First, Version(2, 3, 4));
        First = Version(10, 20, 30);
        EXPECT_EQ(Copy, Version(2, 3, 4));
        EXPECT_EQ(ConfigManager::getVersion<ConfigKind::InkVersion>(), Version(9, 8, 7));
        ASSERT_TRUE(Environment.set(nullptr));
        EXPECT_EQ(ConfigManager::getVersion<ConfigKind::InkVersion>(), Version(0, 0, 1));
    }

    // Version conversion accepts zero and the full unsigned 32-bit range in all three components.
    TEST(ConfigManagerTest, AcceptsVersionComponentBoundaries)
    {
        ScopedEnvironmentVariable Environment("INK_VERSION");
        ASSERT_TRUE(Environment.set("0.0.0"));
        EXPECT_EQ(ConfigManager::getVersion<ConfigKind::InkVersion>(), Version(0, 0, 0));
        ASSERT_TRUE(Environment.set("4294967295.4294967295.4294967295"));
        constexpr auto Maximum = std::numeric_limits<std::uint32_t>::max();
        EXPECT_EQ(ConfigManager::getVersion<ConfigKind::InkVersion>(), Version(Maximum, Maximum, Maximum));
    }

    // Invalid triplets and overflowing components preserve raw overrides but fall back to the Ink version default.
    TEST(ConfigManagerTest, FallsBackForInvalidVersionOverrides)
    {
        ScopedEnvironmentVariable Environment("INK_VERSION");
        const char* InvalidValues[] = {
            "invalid",
            "1",
            "1.2",
            "1.2.3.4",
            ".2.3",
            "1..3",
            "1.2.",
            "-1.2.3",
            "+1.2.3",
            "1.-2.3",
            "1.2.+3",
            " 1.2.3",
            "1.2.3 ",
            "1.2.3extra",
            "4294967296.0.0",
            "0.4294967296.0",
            "0.0.4294967296",
            "18446744073709551616.0.0",
        };
        for (const char* Value : InvalidValues)
        {
            SCOPED_TRACE(Value);
            ASSERT_TRUE(Environment.set(Value));
            EXPECT_EQ(ConfigManager::get<ConfigKind::InkVersion>(), Value);
            EXPECT_EQ(ConfigManager::getVersion<ConfigKind::InkVersion>(), Version(0, 0, 1));
        }
    }

    // Frontend limit and AST arena sizing entries use their registered defaults when absent from the environment.
    TEST(ConfigManagerTest, UsesFrontendDefaultsWhenEnvironmentIsAbsent)
    {
        ScopedEnvironmentVariable InitialSlab("INK_AST_ARENA_INITIAL_SLAB_BYTES");
        ScopedEnvironmentVariable MaxSlab("INK_AST_ARENA_MAX_SLAB_BYTES");
        ScopedEnvironmentVariable GrowthFactor("INK_AST_ARENA_SLAB_GROWTH_FACTOR");
        ScopedEnvironmentVariable PreprocessorDepth("INK_PREPROCESSOR_MAX_NESTING_DEPTH");
        ScopedEnvironmentVariable ParserDepth("INK_PARSER_MAX_RECURSION_DEPTH");
        ASSERT_TRUE(InitialSlab.set(nullptr));
        ASSERT_TRUE(MaxSlab.set(nullptr));
        ASSERT_TRUE(GrowthFactor.set(nullptr));
        ASSERT_TRUE(PreprocessorDepth.set(nullptr));
        ASSERT_TRUE(ParserDepth.set(nullptr));
        EXPECT_EQ(ConfigManager::getSize<ConfigKind::ASTArenaInitialSlabBytes>(), 4096U);
        EXPECT_EQ(ConfigManager::getSize<ConfigKind::ASTArenaMaxSlabBytes>(), 65536U);
        EXPECT_EQ(ConfigManager::getSize<ConfigKind::ASTArenaSlabGrowthFactor>(), 2U);
        EXPECT_EQ(ConfigManager::getSize<ConfigKind::PreprocessorMaxNestingDepth>(), 256U);
        EXPECT_EQ(ConfigManager::getSize<ConfigKind::ParserMaxRecursionDepth>(), 128U);
    }

    // Semantic budget keys return their 64-bit defaults and full uint64 boundaries through getUInt64.
    TEST(ConfigManagerTest, ReadsSemanticLimitDefaultsAndUInt64Boundaries)
    {
        ScopedEnvironmentVariable Steps("INK_COMPTIME_MAX_STEPS");
        ScopedEnvironmentVariable CallDepth("INK_COMPTIME_MAX_CALL_DEPTH");
        ScopedEnvironmentVariable HeapBytes("INK_COMPTIME_MAX_HEAP_BYTES");
        ScopedEnvironmentVariable HeapSlots("INK_COMPTIME_MAX_HEAP_SLOTS");
        ScopedEnvironmentVariable TemplateDepth("INK_TEMPLATE_MAX_INSTANTIATION_DEPTH");
        ASSERT_TRUE(Steps.set(nullptr));
        ASSERT_TRUE(CallDepth.set(nullptr));
        ASSERT_TRUE(HeapBytes.set(nullptr));
        ASSERT_TRUE(HeapSlots.set(nullptr));
        ASSERT_TRUE(TemplateDepth.set(nullptr));

        EXPECT_EQ(ConfigManager::getUInt64<ConfigKind::ComptimeMaxSteps>(), 1000000U);
        EXPECT_EQ(ConfigManager::getUInt64<ConfigKind::ComptimeMaxCallDepth>(), 256U);
        EXPECT_EQ(ConfigManager::getUInt64<ConfigKind::ComptimeMaxHeapBytes>(), 67108864U);
        EXPECT_EQ(ConfigManager::getUInt64<ConfigKind::ComptimeMaxHeapSlots>(), 1048576U);
        EXPECT_EQ(ConfigManager::getUInt64<ConfigKind::TemplateMaxInstantiationDepth>(), 128U);

        const std::string MaxU64 = std::to_string(std::numeric_limits<std::uint64_t>::max());
        ASSERT_TRUE(HeapBytes.set(MaxU64.c_str()));
        EXPECT_EQ(ConfigManager::getUInt64<ConfigKind::ComptimeMaxHeapBytes>(), std::numeric_limits<std::uint64_t>::max());
        ASSERT_TRUE(HeapBytes.set("0"));
        EXPECT_EQ(ConfigManager::getUInt64<ConfigKind::ComptimeMaxHeapBytes>(), 0U);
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
#define INK_CONFIG(Kind, EnvironmentName, DefaultValue)
#define INK_CONFIG_LIMIT(Group, Kind, EnvironmentName, Type, DefaultValue, Minimum)           \
    EXPECT_EQ(Defaults->Inputs.Kind.Source, ConfigValueSource::Default);                      \
    EXPECT_EQ(Defaults->Inputs.Kind.RawValue, ConfigManager::defaultValue(ConfigKind::Kind)); \
    EXPECT_EQ(ResolvedRequestConfig{}.Inputs.Kind.RawValue, #DefaultValue);                   \
    Check(ConfigKind::Kind, &RequestLimitOverrides::Kind, Minimum, std::numeric_limits<Type>::max());
#include "ink/core/config/config.def"
#undef INK_CONFIG_LIMIT
#undef INK_CONFIG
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
    // POSIX permits present-but-empty environment values, unlike the Windows CRT environment setter.
    TEST(ConfigManagerTest, PreservesEmptyOverrideAndFallsBackForSize)
    {
        ScopedEnvironmentVariable Environment("INK_AST_ARENA_INITIAL_SLAB_BYTES");
        ASSERT_TRUE(Environment.set(""));
        EXPECT_EQ(ConfigManager::get<ConfigKind::ASTArenaInitialSlabBytes>(), "");
        EXPECT_EQ(ConfigManager::getSize<ConfigKind::ASTArenaInitialSlabBytes>(), 4096U);
    }

    // A present-but-empty override remains visible as text while typed version reads use their defaults.
    TEST(ConfigManagerTest, PreservesEmptyOverrideAndFallsBackForVersion)
    {
        ScopedEnvironmentVariable Environment("INK_VERSION");
        ASSERT_TRUE(Environment.set(""));
        EXPECT_EQ(ConfigManager::get<ConfigKind::InkVersion>(), "");
        EXPECT_EQ(ConfigManager::getVersion<ConfigKind::InkVersion>(), Version(0, 0, 1));
    }
#endif
} // namespace ink::core::test
