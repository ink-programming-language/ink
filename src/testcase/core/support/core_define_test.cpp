#include "ink/core/support/core_define.h"
#include "ink/core/support/core_define_fmt.h"
#include "ink/core/diagnostic/diagnostic_engine.h"

#include <gtest/gtest.h>
#include <spdlog/spdlog.h>

#include <array>
#include <atomic>
#include <bit>
#include <cstddef>
#include <cstdlib>
#include <string>
#include <string_view>
#include <thread>

#if defined(__APPLE__)
#include <TargetConditionals.h>
#endif

namespace ink::core::test
{
    namespace
    {
        static_assert(INK_BUILD_DEBUG + INK_BUILD_DEVELOPMENT + INK_BUILD_SHIPPING == 1);
        static_assert(INK_ENABLE_ASSERTIONS == !INK_BUILD_SHIPPING);
        static_assert(INK_PLATFORM_POINTER_SIZE == sizeof(void*));
        static_assert(INK_PLATFORM_LITTLE_ENDIAN + INK_PLATFORM_BIG_ENDIAN == 1);
        static_assert(INK_PLATFORM_LITTLE_ENDIAN == (std::endian::native == std::endian::little));
        static_assert(INK_PLATFORM_BIG_ENDIAN == (std::endian::native == std::endian::big));

#if defined(_WIN32)
        static_assert(INK_PLATFORM_WINDOWS == 1);
        static_assert(INK_PLATFORM_LINUX + INK_PLATFORM_MACOS + INK_PLATFORM_ANDROID + INK_PLATFORM_IOS == 0);
#elif defined(__ANDROID__)
        static_assert(INK_PLATFORM_ANDROID == 1);
        static_assert(INK_PLATFORM_WINDOWS + INK_PLATFORM_LINUX + INK_PLATFORM_MACOS + INK_PLATFORM_IOS == 0);
#elif defined(__linux__)
        static_assert(INK_PLATFORM_LINUX == 1);
        static_assert(INK_PLATFORM_WINDOWS + INK_PLATFORM_MACOS + INK_PLATFORM_ANDROID + INK_PLATFORM_IOS == 0);
#elif defined(__APPLE__) && TARGET_OS_IOS
        static_assert(INK_PLATFORM_IOS == 1);
        static_assert(INK_PLATFORM_WINDOWS + INK_PLATFORM_LINUX + INK_PLATFORM_MACOS + INK_PLATFORM_ANDROID == 0);
#elif defined(__APPLE__) && TARGET_OS_OSX
        static_assert(INK_PLATFORM_MACOS == 1);
        static_assert(INK_PLATFORM_WINDOWS + INK_PLATFORM_LINUX + INK_PLATFORM_ANDROID + INK_PLATFORM_IOS == 0);
#endif

#if defined(__clang__)
        static_assert(INK_COMPILER_CLANG == 1 && INK_COMPILER_MSVC == 0 && INK_COMPILER_GCC == 0);
#elif defined(_MSC_VER)
        static_assert(INK_COMPILER_MSVC == 1 && INK_COMPILER_CLANG == 0 && INK_COMPILER_GCC == 0);
#elif defined(__GNUC__)
        static_assert(INK_COMPILER_GCC == 1 && INK_COMPILER_MSVC == 0 && INK_COMPILER_CLANG == 0);
#endif

#if defined(__apple_build_version__)
        static_assert(INK_COMPILER_APPLE_CLANG == 1);
#else
        static_assert(INK_COMPILER_APPLE_CLANG == 0);
#endif

#if defined(_MSC_VER)
        static_assert(INK_COMPILER_MSVC_ABI == 1);
#else
        static_assert(INK_COMPILER_MSVC_ABI == 0);
#endif

        // Verify core_define.h does not pollute ordinary C++ identifier names or leak Windows headers.
#if defined(WIN32_LEAN_AND_MEAN) || defined(CreateFile) || defined(ERROR)
#error "core_define.h must not leak Windows.h macros into callers"
#endif

        struct UnpollutedMethodNames
        {
            public:
                constexpr int check(int Value) const noexcept
                {
                    return Value + 1;
                }

                constexpr int ensure(int Value) const noexcept
                {
                    return Value + 2;
                }

                constexpr int panic(int Value) const noexcept
                {
                    return Value + 3;
                }
        };

        static_assert(UnpollutedMethodNames{}.check(1) == 2);
        static_assert(UnpollutedMethodNames{}.ensure(1) == 3);
        static_assert(UnpollutedMethodNames{}.panic(1) == 4);

        struct ExplicitCondition
        {
            public:
                bool Value;
                int* Conversions;

                explicit operator bool() const noexcept
                {
                    ++*Conversions;
                    return Value;
                }
        };

        std::size_t countOccurrences(std::string_view Text, std::string_view Needle)
        {
            std::size_t Count = 0;
            std::size_t Position = 0;
            while ((Position = Text.find(Needle, Position)) != std::string_view::npos)
            {
                ++Count;
                Position += Needle.size();
            }
            return Count;
        }

        constexpr bool evaluateSuccessfulAssertions()
        {
            INK_CHECK(true);
            INK_CHECK_MSGF(true, "check {}", 1);
            return INK_ENSURE(true) && INK_ENSURE_MSGF(true, "ensure {}", 3) && INK_ENSURE_ALWAYS(true) && INK_ENSURE_ALWAYS_MSGF(true, "always ensure {}", 4);
        }

        template <unsigned Tag>
        bool failTemplateEnsure()
        {
            return INK_ENSURE_MSGF(false, "template {}", Tag);
        }

        template <typename EngineType>
        void reportConditionalDiagnostic(EngineType& Engine, SourceId Source, SourceRange Range)
        {
            INK_REPORT_IF(true, Engine, DiagnosticKind::InvalidUtf8, Source, Range);
        }

        template <typename EngineType>
        void reportConditionalICE(bool ShouldReport, EngineType& Engine)
        {
            INK_REPORT_ICE_IF(ShouldReport, Engine, DiagnosticKind::SemaIcePhaseInvariantViolation, {}, "conditional report test", "typed ICE report");
        }

        static_assert(INK_ENSURE(true));
        static_assert(INK_ENSURE_ALWAYS(true));
        static_assert(INK_ENSURE_ALWAYS_MSGF(true, "always ensure"));
        static_assert(evaluateSuccessfulAssertions());
    } // namespace

    // A false panic guard converts its condition once and leaves the message unevaluated even in shipping builds.
    TEST(CoreDefineTest, ConditionalPanicSkipsMessageOnSuccess)
    {
        int Conversions = 0;
        int Messages = 0;
        const ExplicitCondition Condition{false, &Conversions};
        INK_PANIC_IF(Condition, std::to_string(++Messages));
        EXPECT_EQ(Conversions, 1);
        EXPECT_EQ(Messages, 0);
    }

    // A true panic guard reports the original message and call site regardless of the assertion setting.
    TEST(CoreDefineDeathTest, ConditionalPanicRetainsCallSite)
    {
        EXPECT_DEATH(INK_PANIC_IF(true, "conditional panic"), "conditional panic");
        const std::string ExpectedLocation = "panic at .*core_define_test.cpp:" + std::to_string(__LINE__ + 1);
        EXPECT_DEATH(INK_PANIC_IF(true, "location"), ExpectedLocation);
    }

    // Generated configuration identifies the selected build mode and the actual platform and compiler metadata.
    TEST(CoreDefineTest, GeneratedConfigurationProvidesBuildAndToolchainMetadata)
    {
#if INK_BUILD_DEBUG
        EXPECT_STREQ(INK_BUILD_MODE_NAME, "debug");
#elif INK_BUILD_DEVELOPMENT
        EXPECT_STREQ(INK_BUILD_MODE_NAME, "development");
#else
        EXPECT_STREQ(INK_BUILD_MODE_NAME, "shipping");
#endif
        EXPECT_FALSE(std::string_view(INK_PLATFORM_NAME).empty());
        EXPECT_FALSE(std::string_view(INK_COMPILER_ID).empty());
        EXPECT_FALSE(std::string_view(INK_COMPILER_VERSION).empty());
    }

    // Conditional reporting evaluates its condition once and skips the engine and diagnostic arguments when false.
    TEST(CoreDefineTest, ReportIfEvaluatesReportsAndArgumentsOnlyWhenTriggered)
    {
        DiagnosticEngine Engine;
        CollectingDiagnosticConsumer Consumer;
        Engine.addConsumer(Consumer);
        int Conditions = 0;
        int Engines = 0;
        int Arguments = 0;
        const auto GetEngine = [&]() -> DiagnosticEngine&
        {
            ++Engines;
            return Engine;
        };
        INK_REPORT_IF(++Conditions == 0, GetEngine(), DiagnosticKind::PreprocessorInvalidCondition, {}, std::to_string(++Arguments));
        EXPECT_EQ(Conditions, 1);
        EXPECT_EQ(Engines, 0);
        EXPECT_EQ(Arguments, 0);
        EXPECT_TRUE(Consumer.diagnostics().empty());
        INK_REPORT_IF(++Conditions > 0, GetEngine(), DiagnosticKind::PreprocessorInvalidCondition, {}, std::to_string(++Arguments));
        EXPECT_EQ(Conditions, 2);
        EXPECT_EQ(Engines, 1);
        EXPECT_EQ(Arguments, 1);
        ASSERT_EQ(Consumer.diagnostics().size(), 1U);
        EXPECT_EQ(Consumer.diagnostics().front().Kind, DiagnosticKind::PreprocessorInvalidCondition);
    }

    // Conditional reporting supports explicit bool conversions and remains one statement inside an unbraced if/else.
    TEST(CoreDefineTest, ReportIfSupportsExplicitConditionsAndDoesNotCaptureOuterElse)
    {
        DiagnosticEngine Engine;
        CollectingDiagnosticConsumer Consumer;
        Engine.addConsumer(Consumer);
        int Conversions = 0;
        int UnexpectedBranches = 0;
        ExplicitCondition Condition{false, &Conversions};
        if (true)
            INK_REPORT_IF(Condition, Engine, DiagnosticKind::PreprocessorInvalidCondition, {}, "explicit condition");
        else
            ++UnexpectedBranches;
        Condition.Value = true;
        if (true)
            INK_REPORT_IF(Condition, Engine, DiagnosticKind::PreprocessorInvalidCondition, {}, "explicit condition");
        else
            ++UnexpectedBranches;
        EXPECT_EQ(Conversions, 2);
        EXPECT_EQ(Consumer.diagnostics().size(), 1U);
        EXPECT_EQ(UnexpectedBranches, 0);
    }

    // Reporting through a dependent engine forwards source metadata and accepts diagnostics with no formatting arguments.
    TEST(CoreDefineTest, ReportIfForwardsSourceMetadataThroughDependentEngines)
    {
        DiagnosticEngine Engine;
        CollectingDiagnosticConsumer Consumer;
        Engine.addConsumer(Consumer);
        DiagnosticEngine& View = Engine;
        const SourceId Source{42};
        const auto Range = SourceRange::fromByteOffsets(3, 7);
        reportConditionalDiagnostic(View, Source, Range);
        ASSERT_EQ(Consumer.diagnostics().size(), 1U);
        const auto& DiagnosticEntry = Consumer.diagnostics().front();
        EXPECT_EQ(DiagnosticEntry.Kind, DiagnosticKind::InvalidUtf8);
        EXPECT_EQ(DiagnosticEntry.Source, Source);
        EXPECT_EQ(DiagnosticEntry.Span, Range);
        EXPECT_TRUE(DiagnosticEntry.Arguments.empty());
    }

    // Conditional ICE reporting skips false-branch side effects and forwards a triggered report to the fatal diagnostic API.
    TEST(CoreDefineDeathTest, ReportICEIfSkipsFalseBranchesAndTerminatesWhenTriggered)
    {
        DiagnosticEngine Engine;
        int Conditions = 0;
        int Engines = 0;
        int Arguments = 0;
        const auto GetEngine = [&]() -> DiagnosticEngine&
        {
            ++Engines;
            return Engine;
        };
        INK_REPORT_ICE_IF(++Conditions == 0, GetEngine(), DiagnosticKind::SemaIcePhaseInvariantViolation, {}, "conditional report test", std::to_string(++Arguments));
        EXPECT_EQ(Conditions, 1);
        EXPECT_EQ(Engines, 0);
        EXPECT_EQ(Arguments, 0);
        EXPECT_DEATH(reportConditionalICE(true, Engine), "INK-S9901.*typed ICE report");
    }

    // All check variants evaluate successful conditions once when enabled and skip formatting arguments.
    TEST(CoreDefineTest, ChecksEvaluateConditionsOnlyWhenEnabled)
    {
        int Conditions = 0;
        int Arguments = 0;
        INK_CHECK(++Conditions > 0);
        INK_CHECK_MSGF(++Conditions > 0, "unused {}", ++Arguments);
        EXPECT_EQ(Conditions, INK_ENABLE_ASSERTIONS ? 2 : 0);
        EXPECT_EQ(Arguments, 0);
    }

    // Conditions with an explicit bool conversion are accepted and converted at most once per evaluated macro.
    TEST(CoreDefineTest, AcceptsExplicitBoolConditions)
    {
        int Conversions = 0;
        ExplicitCondition Condition{true, &Conversions};
        INK_CHECK(Condition);
        INK_CHECK_MSGF(Condition, "check");
        EXPECT_TRUE(INK_ENSURE(Condition));
        EXPECT_TRUE(INK_ENSURE_MSGF(Condition, "ensure"));
        EXPECT_TRUE(INK_ENSURE_ALWAYS(Condition));
        EXPECT_TRUE(INK_ENSURE_ALWAYS_MSGF(Condition, "always ensure"));
        EXPECT_EQ(Conversions, 4 + (INK_ENABLE_ASSERTIONS ? 2 : 0));
    }

    // Statement macros remain a single statement when used directly in an if/else branch.
    TEST(CoreDefineTest, StatementMacrosDoNotCaptureOuterElse)
    {
        int UnexpectedBranches = 0;
        if (true)
            INK_CHECK(true);
        else
            ++UnexpectedBranches;
        if (true)
            INK_CHECK_MSGF(true, "check");
        else
            ++UnexpectedBranches;
        EXPECT_EQ(UnexpectedBranches, 0);
    }

#if !INK_ENABLE_ASSERTIONS
    // Disabled checks ignore false expressions and their messages without evaluating side effects or reporting failures.
    TEST(CoreDefineTest, DisabledChecksDoNotEvaluateConditionsOrReportFailures)
    {
        int Conditions = 0;
        int Arguments = 0;
        testing::internal::CaptureStderr();
        INK_CHECK(++Conditions < 0);
        INK_CHECK_MSGF(++Conditions < 0, "ignored {}", ++Arguments);
        const std::string Output = testing::internal::GetCapturedStderr();
        EXPECT_EQ(Conditions, 0);
        EXPECT_EQ(Arguments, 0);
        EXPECT_TRUE(Output.empty());
    }
#endif

    // Successful ensure expressions return true once and never evaluate formatting arguments or write a report.
    TEST(CoreDefineTest, SuccessfulEnsuresSkipReportingAndFormatting)
    {
        int Conditions = 0;
        int Arguments = 0;
        testing::internal::CaptureStderr();
        const bool First = INK_ENSURE(++Conditions > 0);
        const bool Second = INK_ENSURE_MSGF(++Conditions > 0, "unused {}", ++Arguments);
        const bool Third = INK_ENSURE_ALWAYS(++Conditions > 0);
        const bool Fourth = INK_ENSURE_ALWAYS_MSGF(++Conditions > 0, "unused {}", ++Arguments);
        const std::string Output = testing::internal::GetCapturedStderr();
        EXPECT_TRUE(First);
        EXPECT_TRUE(Second);
        EXPECT_TRUE(Third);
        EXPECT_TRUE(Fourth);
        EXPECT_EQ(Conditions, 4);
        EXPECT_EQ(Arguments, 0);
        EXPECT_TRUE(Output.empty());
    }

    // Each ordinary ensure call site reports its first failure only and returns false for every later failure.
    TEST(CoreDefineTest, OrdinaryEnsureReportsOncePerCallSite)
    {
        const auto Run = []()
        {
            int Conditions = 0;
            int Arguments = 0;
            int Failures = 0;
            testing::internal::CaptureStderr();
            for (int Iteration = 0; Iteration < 4; ++Iteration)
            {
                if (!INK_ENSURE(++Conditions < 0))
                {
                    ++Failures;
                }
                if (!INK_ENSURE_MSGF(++Conditions < 0, "first failure {}", ++Arguments))
                {
                    ++Failures;
                }
            }
            const std::string Output = testing::internal::GetCapturedStderr();
            const bool Ok = Conditions == 8 && Failures == 8 && Arguments == (INK_ENABLE_ASSERTIONS ? 1 : 0) && countOccurrences(Output, "ensure failed:") == (INK_ENABLE_ASSERTIONS ? 2U : 0U)
#if INK_ENABLE_ASSERTIONS
                            && Output.find("first failure 1") != std::string::npos
#else
                            && Output.empty()
#endif
                ;
            std::_Exit(Ok ? 0 : 1);
        };
        EXPECT_EXIT(Run(), ::testing::ExitedWithCode(0), ".*");
    }

    // A successful first evaluation does not consume the later first-failure report for the same ensure call site.
    TEST(CoreDefineTest, SuccessDoesNotConsumeOrdinaryEnsureReport)
    {
        const auto Run = []()
        {
            int Arguments = 0;
            std::array<bool, 3> Results{};
            testing::internal::CaptureStderr();
            for (std::size_t Index = 0; Index < Results.size(); ++Index)
            {
                Results[Index] = INK_ENSURE_MSGF(Index == 0, "failure {}", ++Arguments);
            }
            const std::string Output = testing::internal::GetCapturedStderr();
            const bool Ok = Results[0] && !Results[1] && !Results[2] && Arguments == (INK_ENABLE_ASSERTIONS ? 1 : 0) && countOccurrences(Output, "ensure failed:") == (INK_ENABLE_ASSERTIONS ? 1U : 0U);
            std::_Exit(Ok ? 0 : 1);
        };
        EXPECT_EXIT(Run(), ::testing::ExitedWithCode(0), ".*");
    }

    // Separate template specializations each own one first-failure report even though they share the same source line.
    TEST(CoreDefineTest, TemplateSpecializationsKeepIndependentEnsureReports)
    {
        const auto Run = []()
        {
            int Failures = 0;
            testing::internal::CaptureStderr();
            for (int Iteration = 0; Iteration < 3; ++Iteration)
            {
                if (!failTemplateEnsure<1>())
                {
                    ++Failures;
                }
                if (!failTemplateEnsure<2>())
                {
                    ++Failures;
                }
            }
            const std::string Output = testing::internal::GetCapturedStderr();
            const bool Ok = Failures == 6 && countOccurrences(Output, "ensure failed:") == (INK_ENABLE_ASSERTIONS ? 2U : 0U)
#if INK_ENABLE_ASSERTIONS
                            && Output.find("template 1") != std::string::npos && Output.find("template 2") != std::string::npos
#endif
                ;
            std::_Exit(Ok ? 0 : 1);
        };
        EXPECT_EXIT(Run(), ::testing::ExitedWithCode(0), ".*");
    }

    // Always ensure returns false and reports each failure, while disabled ensuring still evaluates every condition.
    TEST(CoreDefineTest, AlwaysEnsureReportsEveryFailure)
    {
        int Conditions = 0;
        int Arguments = 0;
        int Failures = 0;
        testing::internal::CaptureStderr();
        for (int Iteration = 0; Iteration < 3; ++Iteration)
        {
            if (!INK_ENSURE_ALWAYS(++Conditions < 0))
            {
                ++Failures;
            }
            if (!INK_ENSURE_ALWAYS_MSGF(++Conditions < 0, "failure {}", ++Arguments))
            {
                ++Failures;
            }
        }
        const std::string Output = testing::internal::GetCapturedStderr();
        EXPECT_EQ(Conditions, 6);
        EXPECT_EQ(Failures, 6);
        EXPECT_EQ(Arguments, INK_ENABLE_ASSERTIONS ? 3 : 0);
        EXPECT_EQ(countOccurrences(Output, "ensure failed:"), INK_ENABLE_ASSERTIONS ? 6U : 0U);
#if INK_ENABLE_ASSERTIONS
        EXPECT_NE(Output.find("failure 3"), std::string::npos);
#else
        EXPECT_TRUE(Output.empty());
#endif
    }

    // False conditions with explicit bool conversion are evaluated exactly once even after their report is suppressed.
    TEST(CoreDefineTest, FailedEnsureConvertsExplicitBoolOncePerEvaluation)
    {
        const auto Run = []()
        {
            int Conversions = 0;
            ExplicitCondition Condition{false, &Conversions};
            int Failures = 0;
            testing::internal::CaptureStderr();
            for (int Iteration = 0; Iteration < 3; ++Iteration)
            {
                if (!INK_ENSURE(Condition))
                {
                    ++Failures;
                }
            }
            const std::string Output = testing::internal::GetCapturedStderr();
            const bool Ok = Conversions == 3 && Failures == 3 && countOccurrences(Output, "ensure failed:") == (INK_ENABLE_ASSERTIONS ? 1U : 0U);
            std::_Exit(Ok ? 0 : 1);
        };
        EXPECT_EXIT(Run(), ::testing::ExitedWithCode(0), ".*");
    }

    // Concurrent failures at one ensure call site produce one report and evaluate the message arguments only once.
    TEST(CoreDefineTest, OrdinaryEnsureReportsOnceAcrossThreads)
    {
        const auto Run = []()
        {
            std::atomic<bool> Start{false};
            std::atomic<int> Conditions{0};
            std::atomic<int> Arguments{0};
            std::atomic<int> Failures{0};
            std::array<std::thread, 8> Workers;
            testing::internal::CaptureStderr();
            for (std::thread& Worker : Workers)
            {
                Worker = std::thread([&]()
                                     {
                                         while (!Start.load(std::memory_order_acquire))
                                         {
                                             std::this_thread::yield();
                                         }
                                         for (int Iteration = 0; Iteration < 16; ++Iteration)
                                         {
                                             if (!INK_ENSURE_MSGF(Conditions.fetch_add(1, std::memory_order_relaxed) < 0, "concurrent {}", Arguments.fetch_add(1, std::memory_order_relaxed)))
                                             {
                                                 Failures.fetch_add(1, std::memory_order_relaxed);
                                             }
                                         }
                                     });
            }
            Start.store(true, std::memory_order_release);
            for (std::thread& Worker : Workers)
            {
                Worker.join();
            }
            const std::string Output = testing::internal::GetCapturedStderr();
            const bool Ok = Conditions.load() == 128 && Failures.load() == 128 && Arguments.load() == (INK_ENABLE_ASSERTIONS ? 1 : 0) && countOccurrences(Output, "ensure failed:") == (INK_ENABLE_ASSERTIONS ? 1U : 0U);
            std::_Exit(Ok ? 0 : 1);
        };
        EXPECT_EXIT(Run(), ::testing::ExitedWithCode(0), ".*");
    }

#if INK_ENABLE_ASSERTIONS
    // Concurrent INK_ENSURE_ALWAYS calls serialize writes cleanly onto stderr via the shared emergency sink without interleaving lines.
    TEST(CoreDefineTest, AlwaysEnsureSerializesConcurrentReportsAcrossThreads)
    {
        std::atomic<bool> Start{false};
        std::array<std::thread, 6> Workers;
        testing::internal::CaptureStderr();
        for (std::size_t WorkerIndex = 0; WorkerIndex < Workers.size(); ++WorkerIndex)
        {
            Workers[WorkerIndex] = std::thread([&, WorkerIndex]()
                                               {
                                                   while (!Start.load(std::memory_order_acquire))
                                                   {
                                                       std::this_thread::yield();
                                                   }
                                                   for (int Iteration = 0; Iteration < 8; ++Iteration)
                                                   {
                                                       (void)INK_ENSURE_ALWAYS_MSGF(false, "worker={} iter={}", WorkerIndex, Iteration);
                                                   }
                                               });
        }
        Start.store(true, std::memory_order_release);
        for (std::thread& Worker : Workers)
        {
            Worker.join();
        }
        const std::string Output = testing::internal::GetCapturedStderr();
        EXPECT_EQ(countOccurrences(Output, "ensure failed: false"), 48U);
        EXPECT_EQ(countOccurrences(Output, "ensure at "), 48U);
    }

    // Ensure reports include the original expression, formatted braces, and the exact source line even with logging disabled.
    TEST(CoreDefineTest, EnsureReportsExpressionMessageAndLocationWithLoggingDisabled)
    {
        const auto Run = []()
        {
            spdlog::set_level(spdlog::level::off);
            testing::internal::CaptureStderr();
            const int ExpectedLine = __LINE__ + 1;
            const bool Result = INK_ENSURE_MSGF(2 + 2 == 5, "value {} {{ready}}", 42);
            const std::string Output = testing::internal::GetCapturedStderr();
            const bool Ok = !Result && Output.find("ensure failed: 2 + 2 == 5") != std::string::npos && Output.find("value 42 {ready}") != std::string::npos && Output.find("ensure at " + std::string(__FILE__) + ":" + std::to_string(ExpectedLine)) != std::string::npos;
            std::_Exit(Ok ? 0 : 1);
        };
        EXPECT_EXIT(Run(), ::testing::ExitedWithCode(0), ".*");
    }
#endif

#if INK_ENABLE_ASSERTIONS
    // Failed checks terminate after reporting their original expression and formatted message.
    TEST(CoreDefineDeathTest, ChecksTerminateWithExpressionAndMessage)
    {
        EXPECT_DEATH(INK_CHECK(2 + 2 == 5), "check failed: 2 \\+ 2 == 5");
        EXPECT_DEATH(INK_CHECK_MSGF(false, "value {} {{ready}}", 42), "value 42 \\{ready\\}");
        EXPECT_DEATH(INK_CHECK_MSGF(false, "message without arguments"), "message without arguments");
    }

    // Check diagnostics retain the call-site source line and cannot be hidden by the global logger level.
    TEST(CoreDefineDeathTest, ChecksReportLocationWithLoggingDisabled)
    {
        const auto Fail = []()
        {
            spdlog::set_level(spdlog::level::off);
            INK_CHECK_MSGF(false, "logging disabled {}", 23);
        };
        EXPECT_DEATH(Fail(), "logging disabled 23");
        const std::string ExpectedLocation = "panic at .*core_define_test.cpp:" + std::to_string(__LINE__ + 1);
        EXPECT_DEATH(INK_CHECK(false), ExpectedLocation);
    }
#endif
} // namespace ink::core::test
