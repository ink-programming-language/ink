#include "ink/core/source/line_index.h"
#include "ink/core/support/file_io.h"
#include "ink/core/support/native_path.h"
#include "ink/toolchain/formats/json_mini.h"
#include "ink/toolchain/testing/test_reporter.h"

#include <algorithm>
#include <cstdio>
#include <iomanip>
#include <locale>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>

namespace ink::toolchain::testing
{
    namespace
    {
        std::string_view suiteKindLabel(TestSuiteKind Kind) noexcept
        {
            switch (Kind)
            {
            case TestSuiteKind::Unit:
                return "unit";
            case TestSuiteKind::Integration:
                return "integration";
            case TestSuiteKind::DocTest:
                return "doc";
            case TestSuiteKind::CompileFailUi:
                return "ui";
            }
            return "unit";
        }

        struct CachedLineIndex
        {
                std::size_t ByteLength = 0U;
                std::vector<std::size_t> LineStarts;
        };

        std::optional<std::pair<std::size_t, std::size_t>> resolveLineColumn(const std::string& SourcePath, core::SourceRange Span, std::unordered_map<std::string, std::optional<CachedLineIndex>>& FileCache)
        {
            if (SourcePath.empty() || !Span.isValid())
            {
                return std::nullopt;
            }
            auto It = FileCache.find(SourcePath);
            if (It == FileCache.end())
            {
                std::optional<CachedLineIndex> Entry;
                if (auto NativePath = core::pathFromUtf8(SourcePath); NativePath.has_value())
                {
                    if (auto ReadRes = core::readFileText(*NativePath); ReadRes.has_value())
                    {
                        Entry = CachedLineIndex{ReadRes->size(), core::computeLineStarts(*ReadRes)};
                    }
                }
                It = FileCache.emplace(SourcePath, std::move(Entry)).first;
            }
            if (!It->second.has_value())
            {
                return std::nullopt;
            }
            const CachedLineIndex& Index = *It->second;
            const std::size_t Offset = Span.getBegin().getByteOffset();
            if (Offset > Index.ByteLength || Index.LineStarts.empty())
            {
                return std::nullopt;
            }
            const auto Upper = std::upper_bound(Index.LineStarts.begin(), Index.LineStarts.end(), Offset);
            const std::size_t LineIndex = static_cast<std::size_t>((Upper - Index.LineStarts.begin()) - 1);
            return std::make_pair(LineIndex + 1U, (Offset - Index.LineStarts[LineIndex]) + 1U);
        }

        bool isFailureStatus(TestStatus Status) noexcept
        {
            return Status == TestStatus::Failed || Status == TestStatus::TimedOut || Status == TestStatus::Crashed;
        }

        std::string_view statusLabel(TestStatus Status) noexcept
        {
            switch (Status)
            {
            case TestStatus::Passed:
                return "ok";
            case TestStatus::Failed:
                return "FAILED";
            case TestStatus::TimedOut:
                return "TIMED_OUT";
            case TestStatus::Skipped:
                return "ignored";
            case TestStatus::Crashed:
                return "CRASHED";
            case TestStatus::Listed:
                return "listed";
            case TestStatus::Compiled:
                return "compiled";
            }
            return "unknown";
        }

        std::string escapeXml(std::string_view Text)
        {
            std::string Out;
            Out.reserve(Text.size() + 16U);
            for (const char Ch : Text)
            {
                const unsigned char Byte = static_cast<unsigned char>(Ch);
                if (Byte < 0x20U && Byte != '\t' && Byte != '\n' && Byte != '\r')
                {
                    // XML 1.0 forbids NUL and other C0 control characters; replace with U+FFFD.
                    Out.append("\xEF\xBF\xBD");
                    continue;
                }
                switch (Ch)
                {
                case '&':
                    Out.append("&amp;");
                    break;
                case '<':
                    Out.append("&lt;");
                    break;
                case '>':
                    Out.append("&gt;");
                    break;
                case '"':
                    Out.append("&quot;");
                    break;
                case '\'':
                    Out.append("&apos;");
                    break;
                default:
                    Out.push_back(Ch);
                    break;
                }
            }
            return Out;
        }

        struct SummaryCounts
        {
                std::size_t Passed = 0U;
                std::size_t Failed = 0U;
                std::size_t Skipped = 0U;
                std::size_t Listed = 0U;
                std::size_t Compiled = 0U;
                std::uint64_t TotalMicros = 0U;
        };

        SummaryCounts countOutcomes(const TestRunResult& Result) noexcept
        {
            SummaryCounts C;
            for (const auto& O : Result.Outcomes)
            {
                C.TotalMicros += O.DurationMicros;
                switch (O.Status)
                {
                case TestStatus::Passed:
                    ++C.Passed;
                    break;
                case TestStatus::Skipped:
                    ++C.Skipped;
                    break;
                case TestStatus::Listed:
                    ++C.Listed;
                    break;
                case TestStatus::Compiled:
                    ++C.Compiled;
                    break;
                case TestStatus::Failed:
                case TestStatus::TimedOut:
                case TestStatus::Crashed:
                    ++C.Failed;
                    break;
                }
            }
            return C;
        }

        class PrettyTestReporter final : public TestReporter
        {
            public:
                std::string formatSummary(const TestRunResult& Result) const override
                {
                    const auto C = countOutcomes(Result);
                    std::ostringstream Os;
                    Os.imbue(std::locale::classic());
                    Os << "running " << Result.Outcomes.size() << " test(s)\n";
                    for (const auto& O : Result.Outcomes)
                    {
                        Os << "test " << O.Descriptor.CanonicalTestName << " ... " << statusLabel(O.Status);
                        if (O.TrapReason.has_value())
                        {
                            Os << " (trap=" << *O.TrapReason << ")";
                        }
                        Os << "\n";
                    }
                    if (C.Failed > 0U)
                    {
                        Os << "\nfailures:\n";
                        for (const auto& O : Result.Outcomes)
                        {
                            if (isFailureStatus(O.Status))
                            {
                                Os << "    " << O.Descriptor.CanonicalTestName;
                                if (O.FailureSummary.has_value() && !O.FailureSummary->empty())
                                {
                                    Os << ": " << *O.FailureSummary;
                                }
                                Os << "\n";
                            }
                        }
                    }
                    const bool AllOk = (C.Failed == 0U && !Result.Cancelled);
                    Os << "\ntest result: " << (Result.Cancelled ? "CANCELLED" : (AllOk ? "ok" : "FAILED")) << ". " << C.Passed << " passed; " << C.Failed << " failed; " << C.Skipped << " ignored; finished in " << std::fixed << std::setprecision(3) << (static_cast<double>(C.TotalMicros) / 1'000'000.0) << "s\n";
                    return Os.str();
                }
        };

        class TerseTestReporter final : public TestReporter
        {
            public:
                std::string formatSummary(const TestRunResult& Result) const override
                {
                    const auto C = countOutcomes(Result);
                    std::ostringstream Os;
                    for (const auto& O : Result.Outcomes)
                    {
                        if (O.Status == TestStatus::Passed)
                        {
                            Os << '.';
                        }
                        else if (O.Status == TestStatus::Skipped)
                        {
                            Os << 'i';
                        }
                        else if (O.Status == TestStatus::Listed)
                        {
                            Os << 'L';
                        }
                        else if (O.Status == TestStatus::Compiled)
                        {
                            Os << 'C';
                        }
                        else if (O.Status == TestStatus::TimedOut)
                        {
                            Os << 'T';
                        }
                        else
                        {
                            Os << 'F';
                        }
                    }
                    Os << "\n"
                       << (Result.Cancelled ? "CANCELLED" : (C.Failed == 0U ? "ok" : "FAILED")) << " (" << C.Passed << " passed, " << C.Failed << " failed, " << C.Skipped << " ignored)\n";
                    return Os.str();
                }
        };

        class JsonTestReporter final : public TestReporter
        {
            public:
                std::string formatSummary(const TestRunResult& Result) const override
                {
                    using formats::JsonArray;
                    using formats::JsonObject;
                    using formats::JsonValue;

                    const auto C = countOutcomes(Result);
                    std::unordered_map<std::string, std::optional<CachedLineIndex>> SourceCache;
                    JsonArray Tests;
                    Tests.reserve(Result.Outcomes.size());
                    for (const auto& O : Result.Outcomes)
                    {
                        JsonObject Entry;
                        Entry["package"] = JsonValue{O.Descriptor.PackageName};
                        Entry["name"] = JsonValue{O.Descriptor.CanonicalTestName};
                        Entry["kind"] = JsonValue{std::string(suiteKindLabel(O.Descriptor.Kind))};
                        Entry["status"] = JsonValue{std::string(statusLabel(O.Status))};
                        Entry["ignored"] = JsonValue{O.Descriptor.Ignored};
                        Entry["expect_trap"] = JsonValue{O.Descriptor.ExpectTrap};
                        Entry["duration_us"] = JsonValue{static_cast<std::int64_t>(O.DurationMicros)};
                        if (!O.Descriptor.SourcePath.empty())
                        {
                            Entry["source_path"] = JsonValue{O.Descriptor.SourcePath};
                            if (O.Descriptor.Span.isValid())
                            {
                                Entry["byte_begin"] = JsonValue{static_cast<std::int64_t>(O.Descriptor.Span.getBegin().getByteOffset())};
                                Entry["byte_end"] = JsonValue{static_cast<std::int64_t>(O.Descriptor.Span.getEnd().getByteOffset())};
                                if (auto LineCol = resolveLineColumn(O.Descriptor.SourcePath, O.Descriptor.Span, SourceCache); LineCol.has_value())
                                {
                                    Entry["line"] = JsonValue{static_cast<std::int64_t>(LineCol->first)};
                                    Entry["column"] = JsonValue{static_cast<std::int64_t>(LineCol->second)};
                                }
                            }
                        }
                        if (O.ExecutablePath.has_value() && !O.ExecutablePath->empty())
                        {
                            Entry["executable"] = JsonValue{*O.ExecutablePath};
                            JsonArray ExecArgs;
                            ExecArgs.reserve(O.ExecutionArgs.size());
                            for (const auto& Arg : O.ExecutionArgs)
                            {
                                ExecArgs.push_back(JsonValue{Arg});
                            }
                            Entry["args"] = JsonValue{std::move(ExecArgs)};
                        }
                        if (O.TrapReason.has_value())
                        {
                            Entry["trap_reason"] = JsonValue{static_cast<std::int64_t>(*O.TrapReason)};
                        }
                        if (O.FailureSummary.has_value())
                        {
                            Entry["failure"] = JsonValue{*O.FailureSummary};
                        }
                        if (!O.CapturedStdout.empty())
                        {
                            Entry["stdout"] = JsonValue{O.CapturedStdout};
                        }
                        if (!O.CapturedStderr.empty())
                        {
                            Entry["stderr"] = JsonValue{O.CapturedStderr};
                        }
                        Tests.push_back(JsonValue{std::move(Entry)});
                    }
                    JsonObject Root;
                    Root["complete"] = JsonValue{!Result.Cancelled};
                    Root["cancelled"] = JsonValue{Result.Cancelled};
                    Root["passed"] = JsonValue{static_cast<std::int64_t>(C.Passed)};
                    Root["failed"] = JsonValue{static_cast<std::int64_t>(C.Failed)};
                    Root["skipped"] = JsonValue{static_cast<std::int64_t>(C.Skipped)};
                    if (C.Listed > 0U)
                    {
                        Root["listed"] = JsonValue{static_cast<std::int64_t>(C.Listed)};
                    }
                    if (C.Compiled > 0U)
                    {
                        Root["compiled"] = JsonValue{static_cast<std::int64_t>(C.Compiled)};
                    }
                    Root["duration_us"] = JsonValue{static_cast<std::int64_t>(C.TotalMicros)};
                    Root["tests"] = JsonValue{std::move(Tests)};
                    return formats::serializeJson(JsonValue{std::move(Root)}) + "\n";
                }
        };

        class JUnitTestReporter final : public TestReporter
        {
            public:
                std::string formatSummary(const TestRunResult& Result) const override
                {
                    const auto C = countOutcomes(Result);
                    std::ostringstream Os;
                    Os.imbue(std::locale::classic());
                    Os << "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n";
                    Os << "<testsuite name=\"ink-test\" tests=\"" << Result.Outcomes.size() << "\" failures=\"" << C.Failed << "\" skipped=\"" << C.Skipped << "\" complete=\"" << (Result.Cancelled ? "false" : "true") << "\" cancelled=\"" << (Result.Cancelled ? "true" : "false") << "\" time=\"" << std::fixed << std::setprecision(6) << (static_cast<double>(C.TotalMicros) / 1'000'000.0) << "\">\n";
                    for (const auto& O : Result.Outcomes)
                    {
                        Os << "  <testcase classname=\"" << escapeXml(O.Descriptor.PackageName) << "\" name=\"" << escapeXml(O.Descriptor.CanonicalTestName) << "\" time=\"" << std::fixed << std::setprecision(6) << (static_cast<double>(O.DurationMicros) / 1'000'000.0) << "\">";
                        if (O.Status == TestStatus::Skipped || O.Status == TestStatus::Listed || O.Status == TestStatus::Compiled)
                        {
                            Os << "<skipped/>";
                        }
                        else if (isFailureStatus(O.Status))
                        {
                            Os << "<failure message=\"" << escapeXml(O.FailureSummary.value_or(std::string(statusLabel(O.Status)))) << "\"/>";
                        }
                        if (!O.CapturedStdout.empty())
                        {
                            Os << "<system-out>" << escapeXml(O.CapturedStdout) << "</system-out>";
                        }
                        if (!O.CapturedStderr.empty())
                        {
                            Os << "<system-err>" << escapeXml(O.CapturedStderr) << "</system-err>";
                        }
                        Os << "</testcase>\n";
                    }
                    Os << "</testsuite>\n";
                    return Os.str();
                }
        };
    } // namespace

    std::unique_ptr<TestReporter> createTestReporter(TestReportFormat Format)
    {
        switch (Format)
        {
        case TestReportFormat::Pretty:
            return std::make_unique<PrettyTestReporter>();
        case TestReportFormat::Terse:
            return std::make_unique<TerseTestReporter>();
        case TestReportFormat::Json:
            return std::make_unique<JsonTestReporter>();
        case TestReportFormat::JUnit:
            return std::make_unique<JUnitTestReporter>();
        }
        return std::make_unique<PrettyTestReporter>();
    }
} // namespace ink::toolchain::testing
