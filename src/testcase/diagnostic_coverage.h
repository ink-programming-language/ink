#ifndef INK_TESTCASE_DIAGNOSTIC_COVERAGE_H
#define INK_TESTCASE_DIAGNOSTIC_COVERAGE_H

#include "ink/core/diagnostic/diagnostic.h"

#include <gtest/gtest.h>
#include <string>

namespace ink::test
{
    namespace detail
    {
        void recordDiagnostic(core::DiagnosticKind Kind);
    } // namespace detail

    void expectDiagnostic(const core::Diagnostic& Actual, core::DiagnosticKind Expected);
    ::testing::Matcher<const std::string&> iceMatches(core::DiagnosticKind Expected, ::testing::Matcher<const std::string&> Message);
} // namespace ink::test

// Record in the parent only after both the process death and the diagnostic text have matched.
#define INK_ASSERT_ICE(Statement, Kind, Message)                                                      \
    do                                                                                                \
    {                                                                                                 \
        ASSERT_DEATH(Statement, ::ink::test::iceMatches(::ink::core::DiagnosticKind::Kind, Message)); \
        ::ink::test::detail::recordDiagnostic(::ink::core::DiagnosticKind::Kind);                     \
    } while (false)

#endif
