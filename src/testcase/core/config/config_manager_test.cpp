#include "../support/environment_test_support.h"

#include "ink/core/config/config_manager.h"

#include <cstdint>
#include <limits>
#include <type_traits>

namespace ink::core::test
{
    // Config readers return concrete values; callers do not handle a missing-value state.
    static_assert(std::is_same_v<decltype(ConfigManager::get<ConfigKind::VMInitialCodeSegmentBytes>()), std::string>);
    static_assert(std::is_same_v<decltype(ConfigManager::getSize<ConfigKind::VMInitialCodeSegmentBytes>()), std::size_t>);
    static_assert(std::is_same_v<decltype(ConfigManager::getVersion<ConfigKind::InkVersion>()), Version>);

    // All readers print the missing key diagnostic and terminate for unregistered enum values.
    TEST(ConfigManagerDeathTest, MissingKeysReportICEAndPanic)
    {
        EXPECT_DEATH(ConfigManager::get<ConfigKind::Count>(), "internal compiler error\\[INK-C0001\\]: configuration key .* is not registered");
        EXPECT_DEATH(ConfigManager::getSize<ConfigKind::Count>(), "internal compiler error\\[INK-C0001\\]");
        EXPECT_DEATH(ConfigManager::getVersion<ConfigKind::Count>(), "internal compiler error\\[INK-C0001\\]");
        EXPECT_DEATH(ConfigManager::get<static_cast<ConfigKind>(-1)>(), "internal compiler error\\[INK-C0001\\]");
        EXPECT_DEATH(ConfigManager::getSize<static_cast<ConfigKind>(-1)>(), "internal compiler error\\[INK-C0001\\]");
        EXPECT_DEATH(ConfigManager::getVersion<static_cast<ConfigKind>(-1)>(), "internal compiler error\\[INK-C0001\\]");
    }

    // Reading a non-version definition through the version reader reports the invalid default and terminates.
    TEST(ConfigManagerDeathTest, InvalidVersionDefaultsReportICEAndPanic)
    {
        ScopedEnvironmentVariable Environment("INK_VM_INITIAL_CODE_SEGMENT_BYTES");
        ASSERT_TRUE(Environment.set(nullptr));
        EXPECT_DEATH(ConfigManager::getVersion<ConfigKind::VMInitialCodeSegmentBytes>(), "internal compiler error\\[INK-C0003\\]: configuration .* has invalid version default '1048576'");
    }

    // An absent environment override returns the default registered in config.def.
    TEST(ConfigManagerTest, UsesDefaultWhenEnvironmentIsAbsent)
    {
        ScopedEnvironmentVariable Environment("INK_VM_INITIAL_CODE_SEGMENT_BYTES");
        ASSERT_TRUE(Environment.set(nullptr));
        EXPECT_EQ(ConfigManager::get<ConfigKind::VMInitialCodeSegmentBytes>(), "1048576");
        EXPECT_EQ(ConfigManager::getSize<ConfigKind::VMInitialCodeSegmentBytes>(), 1048576U);
    }

    // Reads observe changed environment values while previously returned strings retain their own storage.
    TEST(ConfigManagerTest, CopiesOverridesAndReadsCurrentEnvironment)
    {
        ScopedEnvironmentVariable Environment("INK_VM_INITIAL_CODE_SEGMENT_BYTES");
        ASSERT_TRUE(Environment.set("32"));
        const auto First = ConfigManager::get<ConfigKind::VMInitialCodeSegmentBytes>();
        EXPECT_EQ(First, "32");
        EXPECT_EQ(ConfigManager::getSize<ConfigKind::VMInitialCodeSegmentBytes>(), 32U);
        ASSERT_TRUE(Environment.set("64"));
        EXPECT_EQ(ConfigManager::get<ConfigKind::VMInitialCodeSegmentBytes>(), "64");
        EXPECT_EQ(ConfigManager::getSize<ConfigKind::VMInitialCodeSegmentBytes>(), 64U);
        EXPECT_EQ(First, "32");
        ASSERT_TRUE(Environment.set(nullptr));
        EXPECT_EQ(ConfigManager::get<ConfigKind::VMInitialCodeSegmentBytes>(), "1048576");
    }

    // Unsigned size conversion preserves both zero and the largest representable size.
    TEST(ConfigManagerTest, AcceptsUnsignedSizeBoundaries)
    {
        ScopedEnvironmentVariable Environment("INK_VM_INITIAL_CODE_SEGMENT_BYTES");
        ASSERT_TRUE(Environment.set("0"));
        EXPECT_EQ(ConfigManager::getSize<ConfigKind::VMInitialCodeSegmentBytes>(), 0U);
        const std::string Maximum = std::to_string(std::numeric_limits<std::size_t>::max());
        ASSERT_TRUE(Environment.set(Maximum.c_str()));
        EXPECT_EQ(ConfigManager::getSize<ConfigKind::VMInitialCodeSegmentBytes>(), std::numeric_limits<std::size_t>::max());
    }

    // Invalid decimal syntax and overflow preserve raw overrides but use the default for size reads.
    TEST(ConfigManagerTest, FallsBackForInvalidSizeOverrides)
    {
        ScopedEnvironmentVariable Environment("INK_VM_INITIAL_CODE_SEGMENT_BYTES");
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
            EXPECT_EQ(ConfigManager::get<ConfigKind::VMInitialCodeSegmentBytes>(), Value);
            EXPECT_EQ(ConfigManager::getSize<ConfigKind::VMInitialCodeSegmentBytes>(), 1048576U);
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

#ifndef _WIN32
    // POSIX permits present-but-empty environment values, unlike the Windows CRT environment setter.
    TEST(ConfigManagerTest, PreservesEmptyOverrideAndFallsBackForSize)
    {
        ScopedEnvironmentVariable Environment("INK_VM_INITIAL_CODE_SEGMENT_BYTES");
        ASSERT_TRUE(Environment.set(""));
        EXPECT_EQ(ConfigManager::get<ConfigKind::VMInitialCodeSegmentBytes>(), "");
        EXPECT_EQ(ConfigManager::getSize<ConfigKind::VMInitialCodeSegmentBytes>(), 1048576U);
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
