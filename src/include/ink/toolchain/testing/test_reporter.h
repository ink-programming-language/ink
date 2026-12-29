#ifndef INK_TOOLCHAIN_TESTING_TEST_REPORTER_H
#define INK_TOOLCHAIN_TESTING_TEST_REPORTER_H

#include "ink/toolchain/testing/test_descriptor.h"

#include <cstdint>
#include <memory>
#include <string>

namespace ink::toolchain::testing
{
    enum class TestReportFormat : std::uint8_t
    {
        Pretty,
        Terse,
        Json,
        JUnit,
    };

    class TestReporter
    {
        public:
            virtual ~TestReporter() = default;
            virtual std::string formatSummary(const TestRunResult& Result) const = 0;
    };

    std::unique_ptr<TestReporter> createTestReporter(TestReportFormat Format);
} // namespace ink::toolchain::testing

#endif
