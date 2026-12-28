#ifndef INK_TESTCASE_DIAGNOSTIC_COVERAGE_H
#define INK_TESTCASE_DIAGNOSTIC_COVERAGE_H

#include "ink/core/diagnostic/diagnostic.h"
#include "ink/core/support/macro_utils.h"

#include <expected>
#include <gtest/gtest.h>
#include <string>
#include <string_view>

namespace ink::test
{
    namespace detail
    {
        void recordLayer(std::string_view Layer);
        void recordDiagnostic(core::DiagnosticKind Kind);
        ::testing::AssertionResult checkDiagnostic(const core::Diagnostic& Actual, core::DiagnosticKind Expected);

        template <typename Value>
        ::testing::AssertionResult checkErrorDiagnostic(const std::expected<Value, core::Diagnostic>& Result, core::DiagnosticKind Expected)
        {
            INK_RETURN_IF(Result.has_value(), ::testing::AssertionFailure() << "unexpected success, expected " << core::diagnosticCode(Expected));
            return checkDiagnostic(Result.error(), Expected);
        }
    } // namespace detail

    void expectDiagnostic(const core::Diagnostic& Actual, core::DiagnosticKind Expected);
    ::testing::Matcher<const std::string&> iceMatches(core::DiagnosticKind Expected, ::testing::Matcher<const std::string&> Message);
} // namespace ink::test

// Keep the fatal assertion at the call site, including when the returned diagnostic has the wrong kind.
#define INK_ASSERT_ERROR_DIAGNOSTIC(Expression, Kind) ASSERT_TRUE(::ink::test::detail::checkErrorDiagnostic((Expression), ::ink::core::DiagnosticKind::Kind))

// Record in the parent only after both the process death and the diagnostic text have matched.
#define INK_ASSERT_ICE(Statement, Kind, Message)                                                      \
    do                                                                                                \
    {                                                                                                 \
        ASSERT_DEATH(Statement, ::ink::test::iceMatches(::ink::core::DiagnosticKind::Kind, Message)); \
        ::ink::test::detail::recordDiagnostic(::ink::core::DiagnosticKind::Kind);                     \
    } while (false)

#endif
