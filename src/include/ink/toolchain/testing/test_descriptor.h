#ifndef INK_TOOLCHAIN_TESTING_TEST_DESCRIPTOR_H
#define INK_TOOLCHAIN_TESTING_TEST_DESCRIPTOR_H

#include "ink/core/diagnostic/diagnostic.h"
#include "ink/core/source/source_range.h"
#include "ink/toolchain/driver/arguments.h"

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace ink::toolchain::testing
{
    enum class TestSuiteKind : std::uint8_t
    {
        Unit,
        Integration,
        DocTest,
        CompileFailUi,
    };

    enum class TestStatus : std::uint8_t
    {
        Passed,
        Failed,
        TimedOut,
        Skipped,
        Crashed,
        Listed,
        Compiled,
    };

    struct TestCaseDescriptor
    {
            std::string PackageName;
            std::string CanonicalTestName;
            TestSuiteKind Kind = TestSuiteKind::Unit;
            std::string UnitDeclKeyBytes;
            std::string UnitDispatchSymbol;
            std::uint32_t UnitOrdinal = 0;
            bool ExpectTrap = false;
            bool Ignored = false;
            std::string SourcePath;
            core::SourceRange Span;
            std::vector<core::SourceRange> OriginalLines;
    };

    struct UnitDiscovery
    {
            std::array<std::uint8_t, 16> BuildUuid{};
            std::unordered_map<std::string, std::array<std::uint8_t, 16>> DependencyBuilds;
            std::string InputDigest;
            std::string OrderedCasesDigest;
            std::vector<TestCaseDescriptor> Cases;
    };

    struct UiCaseInput
    {
            TestCaseDescriptor Descriptor;
            driver::DriverCompileRequest Compile;
    };

    struct TestCaseOutcome
    {
            TestCaseDescriptor Descriptor;
            TestStatus Status = TestStatus::Passed;
            std::uint64_t DurationMicros = 0;
            std::string CapturedStdout;
            std::string CapturedStderr;
            std::optional<std::string> FailureSummary;
            std::optional<std::uint32_t> TrapReason;
            std::optional<std::string> ExecutablePath;
            std::vector<std::string> ExecutionArgs;
    };

    struct TestRunResult
    {
            std::vector<TestCaseOutcome> Outcomes;
            bool Cancelled = false;
    };
} // namespace ink::toolchain::testing

#endif
