#include "diagnostic_coverage.h"

#include "ink/core/diagnostic/diagnostic_formatter.h"

#include <gmock/gmock.h>
#include <spdlog/logger.h>
#include <spdlog/sinks/stdout_sinks.h>

#include <cctype>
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
        const core::FormattedDiagnostic Formatted = core::formatDiagnosticMessage(Actual);
        EXPECT_FALSE(Formatted.Message.empty()) << core::diagnosticCode(Actual.Kind);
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
            EXPECT_FALSE(AllIdent) << "unformatted placeholder in diagnostic " << core::diagnosticCode(Actual.Kind) << ": " << Formatted.Message;
        }
        detail::recordDiagnostic(Actual.Kind);
    }

    ::testing::Matcher<const std::string&> iceMatches(core::DiagnosticKind Expected, ::testing::Matcher<const std::string&> Message)
    {
        return ::testing::AllOf(::testing::HasSubstr(std::string("internal compiler error[") + core::diagnosticCode(Expected) + "]"), Message);
    }
} // namespace ink::test
