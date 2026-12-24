#include "diagnostic_coverage.h"

#include <gmock/gmock.h>
#include <spdlog/logger.h>
#include <spdlog/sinks/stdout_sinks.h>

#include <cstdlib>
#include <memory>

namespace ink::test
{
    void detail::recordDiagnostic(core::DiagnosticKind Kind)
    {
        if (std::getenv("INK_TEST_DIAGNOSTIC_COVERAGE") == nullptr)
        {
            return;
        }
        static const auto Logger = []()
        {
            auto Output = std::make_unique<spdlog::logger>("coverage", std::make_shared<spdlog::sinks::stdout_sink_mt>());
            Output->set_pattern("%v");
            Output->flush_on(spdlog::level::info);
            return Output;
        }();
        Logger->info("INK_CHECKED_DIAGNOSTIC {}", core::diagnosticCode(Kind));
    }

    void expectDiagnostic(const core::Diagnostic& Actual, core::DiagnosticKind Expected)
    {
        ASSERT_EQ(Actual.Kind, Expected);
        detail::recordDiagnostic(Actual.Kind);
    }

    ::testing::Matcher<const std::string&> iceMatches(core::DiagnosticKind Expected, ::testing::Matcher<const std::string&> Message)
    {
        return ::testing::AllOf(::testing::HasSubstr(std::string("internal compiler error[") + core::diagnosticCode(Expected) + "]"), Message);
    }
} // namespace ink::test
