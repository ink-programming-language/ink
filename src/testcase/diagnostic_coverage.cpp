#include "diagnostic_coverage.h"

#include "ink/core/diagnostic/diagnostic_formatter.h"
#include "ink/core/support/macro_utils.h"

#include <gmock/gmock.h>
#include <spdlog/logger.h>
#include <spdlog/sinks/stdout_sinks.h>

#include <cctype>
#include <cstdlib>
#include <memory>

namespace ink::test
{
    static void recordCoverage(std::string_view Event, std::string_view Value)
    {
        INK_RETURN_IF(std::getenv("INK_TEST_DIAGNOSTIC_COVERAGE") == nullptr);
        static const auto Logger = []()
        {
            auto Output = std::make_unique<spdlog::logger>("coverage", std::make_shared<spdlog::sinks::stdout_sink_mt>());
            Output->set_pattern("%v");
            Output->flush_on(spdlog::level::info);
            return Output;
        }();
        Logger->info("{} {}", Event, Value);
    }

    void detail::recordDiagnostic(core::DiagnosticKind Kind)
    {
        recordCoverage("INK_CHECKED_DIAGNOSTIC", core::diagnosticCode(Kind));
    }

    void detail::recordLayer(std::string_view Layer)
    {
        recordCoverage("INK_CHECKED_LAYER", Layer);
    }

    ::testing::AssertionResult detail::checkDiagnostic(const core::Diagnostic& Actual, core::DiagnosticKind Expected)
    {
        const core::FormattedDiagnostic Formatted = core::formatDiagnosticMessage(Actual);
        INK_RETURN_IF(Actual.Kind != Expected, ::testing::AssertionFailure() << "expected " << core::diagnosticCode(Expected) << ", got " << Actual.code() << " " << Formatted.Message);
        INK_RETURN_IF(Formatted.Message.empty(), ::testing::AssertionFailure() << "empty diagnostic message for " << Actual.code());
        for (std::size_t Pos = Formatted.Message.find('{'); Pos != std::string::npos; Pos = Formatted.Message.find('{', Pos + 1U))
        {
            const std::size_t Close = Formatted.Message.find('}', Pos + 1U);
            if (Close == std::string::npos || Close == Pos + 1U)
            {
                continue;
            }
            bool AllIdent = true;
            for (std::size_t I = Pos + 1U; I < Close; ++I)
            {
                const unsigned char Ch = static_cast<unsigned char>(Formatted.Message[I]);
                if (!(std::isalnum(Ch) || Ch == '_'))
                {
                    AllIdent = false;
                    break;
                }
            }
            INK_RETURN_IF(AllIdent, ::testing::AssertionFailure() << "unformatted placeholder in diagnostic " << Actual.code() << ": " << Formatted.Message);
        }
        detail::recordDiagnostic(Actual.Kind);
        return ::testing::AssertionSuccess();
    }

    void expectDiagnostic(const core::Diagnostic& Actual, core::DiagnosticKind Expected)
    {
        ASSERT_TRUE(detail::checkDiagnostic(Actual, Expected));
    }

    ::testing::Matcher<const std::string&> iceMatches(core::DiagnosticKind Expected, ::testing::Matcher<const std::string&> Message)
    {
        return ::testing::AllOf(::testing::HasSubstr(std::string("internal compiler error[") + core::diagnosticCode(Expected) + "]"), Message);
    }
} // namespace ink::test
