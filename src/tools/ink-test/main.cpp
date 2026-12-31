#include "ink/toolchain/cli/arguments.h"
#include "ink/toolchain/cli/option_parser.h"
#include "ink/core/diagnostic/diagnostic.h"
#include "ink/core/diagnostic/diagnostic_consumer.h"
#include "ink/core/diagnostic/diagnostic_engine.h"
#include "ink/core/diagnostic/structured_diagnostic_formatter.h"
#include "ink/core/diagnostic/tool_exit_code.h"
#include "ink/core/source/source_manager.h"
#include "ink/core/support/file_io.h"
#include "ink/core/support/native_path.h"
#include "ink/core/support/version.h"
#include "ink/toolchain/driver/driver_options.h"
#include "ink/toolchain/testing/test_reporter.h"
#include "ink/toolchain/testing/test_runner.h"
#include "ink/toolchain/workspace/artifact_cache.h"
#include "ink/toolchain/workspace/workspace_graph.h"

#include <spdlog/logger.h>
#include <spdlog/sinks/ostream_sink.h>
#include <spdlog/sinks/stdout_sinks.h>

#include <charconv>
#include <expected>
#include <filesystem>
#include <fstream>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace
{
    namespace fs = std::filesystem;
    namespace ws = ink::toolchain::workspace;
    namespace tst = ink::toolchain::testing;

    using ink::core::ColorPolicy;
    using ink::core::Diagnostic;
    using ink::core::DiagnosticKind;
    using ink::core::DiagnosticOutputStyle;
    using ink::core::ToolExitCode;

    void emitDiagnostics(spdlog::logger& ErrLog, const ink::core::SourceManager& Sources, std::span<const Diagnostic> Diags, DiagnosticOutputStyle Style, ColorPolicy Color, bool Cancelled = false, bool SuppressSarif = false)
    {
        const ink::core::StructuredDiagnosticFormatter Formatter(Sources, Style, ink::toolchain::cli::useColor(Style, Color));
        for (const auto& Line : Formatter.formatBatch(Diags, "ink-test", ink::core::DefaultInkVersion.toString(), Cancelled, SuppressSarif))
        {
            ErrLog.info("{}", Line);
        }
    }

    std::expected<tst::TestRunRequest, Diagnostic> parseArgs(std::span<const std::string> Args, const std::optional<fs::path>& ExePath, ink::toolchain::cli::CommonOptions& Common, std::string& OutHelpText)
    {
        namespace cli = ink::toolchain::cli;
        cli::prescanDiagnosticFormat(Args, Common.ErrorStyle, Common.Color);
        tst::TestRunRequest Parsed;
        Parsed.BuildOptions.ExecutablePath = ExePath;
        ws::WorkspacePlanParseState PlanState;
        bool AnyExplicitSuite = false;
        bool WantUnit = false;
        bool WantIntegration = false;
        bool WantDoc = false;
        bool WantUi = false;

        ws::WorkspacePlanRegisterOptions WsOpts;

        static constexpr cli::Choice<tst::TestReportFormat> ReportFormats[] = {
            {"pretty", tst::TestReportFormat::Pretty},
            {"terse", tst::TestReportFormat::Terse},
            {"json", tst::TestReportFormat::Json},
            {"junit", tst::TestReportFormat::JUnit},
        };

        cli::OptionParser Parser("Usage: ink-test [OPTIONS] [FILTER...] [-- HARNESS_ARGS...]");
        cli::registerCommonOptions(Parser, Common);
        ws::registerWorkspacePlanOptions(Parser, Parsed.BuildOptions, PlanState, WsOpts);
        Parser.flag("--unit", [&]() -> std::expected<void, Diagnostic>
                    {
                        AnyExplicitSuite = true;
                        WantUnit = true;
                        return {};
                    },
                    "Run unit tests");
        Parser.flag("--integration", [&]() -> std::expected<void, Diagnostic>
                    {
                        AnyExplicitSuite = true;
                        WantIntegration = true;
                        return {};
                    },
                    "Run integration tests");
        Parser.flag("--doc", [&]() -> std::expected<void, Diagnostic>
                    {
                        AnyExplicitSuite = true;
                        WantDoc = true;
                        return {};
                    },
                    "Run doc tests");
        Parser.flag("--ui", [&]() -> std::expected<void, Diagnostic>
                    {
                        AnyExplicitSuite = true;
                        WantUi = true;
                        return {};
                    },
                    "Run compile-fail UI diagnostic tests");
        Parser.flag("--exact", Parsed.ExactFilter, "Match filters against exact canonical test names");
        Parser.flag("--list", Parsed.ListOnly, "List matching tests without running them");
        Parser.flag("--no-run", Parsed.CompileOnly, "Compile tests without running executables");
        Parser.flag("--nocapture", Parsed.NoCapture, "Stream test process output directly");
        Parser.flag("--fail-fast", Parsed.FailFast, "Cancel remaining tests after first failure");
        Parser.flag("--include-ignored", Parsed.IncludeIgnored, "Run ignored tests as well");
        Parser.flag("--ignored", Parsed.OnlyIgnored, "Run only ignored tests");
        Parser.uint32("--test-threads", "<N>", Parsed.TestThreads, "Maximum concurrent test executions");
        Parser.uint64("--timeout-ms", "<N>", Parsed.TimeoutMillis, "Per-test timeout in milliseconds");
        Parser.optionalString("--runner", "<CMD>", Parsed.ExternalRunnerPrefix, "External runner command prefix");
        Parser.optionalString("--output-report", "<PATH>", Parsed.ReportOutputPath, "Write formatted report to file");
        Parser.optionalString("--capture-stdout", "<PATH>", Parsed.StdoutCapturePath, "Capture test stdout to file");
        Parser.optionalString("--capture-stderr", "<PATH>", Parsed.StderrCapturePath, "Capture test stderr to file");
        Parser.choice("--format", "<pretty|terse|json|junit>", ReportFormats, Parsed.ReportFormat, "Test summary output format");

        OutHelpText = Parser.helpText();
        auto Res = Parser.parse(Args, cli::OptionParseOptions{.CaptureDoubleDashTail = true});
        if (!Res)
        {
            return std::unexpected(std::move(Res.error()));
        }
        Parsed.Filters = std::move(Res->Positionals);
        Parsed.HarnessArgs = std::move(Res->PassthroughArgs);

        if (AnyExplicitSuite)
        {
            Parsed.RunUnit = WantUnit;
            Parsed.RunIntegration = WantIntegration;
            Parsed.RunDocTests = WantDoc;
            Parsed.RunCompileFailUi = WantUi;
        }

        Parsed.BuildOptions.BuildUnitTests = Parsed.RunUnit;
        Parsed.BuildOptions.DiscoverIntegrationTests = Parsed.RunIntegration;
        Parsed.BuildOptions.BuildDocTests = Parsed.RunDocTests;
        Parsed.BuildOptions.DiscoverUiTests = Parsed.RunCompileFailUi;
        if (auto Valid = Common.validate(); !Valid)
        {
            return std::unexpected(std::move(Valid.error()));
        }
        Parsed.ErrorStyle = Common.ErrorStyle;
        return Parsed;
    }
} // namespace

int main(int Argc, char** Argv)
{
    auto StdoutSink = std::make_shared<spdlog::sinks::stdout_sink_mt>();
    auto StderrSink = std::make_shared<spdlog::sinks::stderr_sink_mt>();
    spdlog::logger OutLog("ink_test_stdout", StdoutSink);
    spdlog::logger ErrLog("ink_test_stderr", StderrSink);
    OutLog.set_pattern("%v");
    ErrLog.set_pattern("%v");

    const auto Collected = ink::toolchain::cli::collectUtf8Arguments(Argc, Argv);
    if (!Collected || Collected->empty())
    {
        ErrLog.info("error: failed to decode command-line arguments as UTF-8");
        return ToolExitCode::InvocationFailed;
    }
    const auto ExePath = ink::toolchain::cli::resolveExecutablePath((*Collected)[0]);

    ink::toolchain::cli::CommonOptions Common;
    std::string HelpText;
    auto ParsedRes = parseArgs(std::span<const std::string>(*Collected).subspan(1U), ExePath, Common, HelpText);
    if (!ParsedRes)
    {
        ink::core::SourceManager Sources;
        std::vector<Diagnostic> Diags{std::move(ParsedRes.error())};
        emitDiagnostics(ErrLog, Sources, Diags, Common.ErrorStyle, Common.Color);
        return ink::core::mergeBatchExitCode(Diags, false, true);
    }
    auto& Parsed = *ParsedRes;
    if (Common.ShowVersion)
    {
        OutLog.info("ink-test {}", ink::core::DefaultInkVersion.toString());
        return ToolExitCode::Success;
    }
    if (Common.ShowHelp)
    {
        OutLog.info("{}", HelpText);
        return ToolExitCode::Success;
    }

    ink::core::SourceManager Sources;
    if (auto Ch = tst::precheckTestChannels(Parsed, Common.LogFile); !Ch)
    {
        std::vector<Diagnostic> Diags{std::move(Ch.error())};
        emitDiagnostics(ErrLog, Sources, Diags, Parsed.ErrorStyle, Common.Color);
        return ToolExitCode::InvocationFailed;
    }

    auto WorkingDirectory = ink::toolchain::cli::currentDirectory();
    if (!WorkingDirectory)
    {
        emitDiagnostics(ErrLog, Sources, std::span(&WorkingDirectory.error(), 1U), Common.ErrorStyle, Common.Color);
        return ToolExitCode::InvocationFailed;
    }
    const auto& Cwd = *WorkingDirectory;
    auto GraphRes = ws::WorkspaceResolver::resolve(Cwd, Parsed.BuildOptions);
    if (!GraphRes)
    {
        std::vector<Diagnostic> Diags{std::move(GraphRes.error())};
        emitDiagnostics(ErrLog, Sources, Diags, Parsed.ErrorStyle, Common.Color);
        return ink::core::mergeBatchExitCode(Diags, false, true);
    }
    const auto& Graph = *GraphRes;

    const std::optional<std::string> ExplicitTargetDir = Parsed.BuildOptions.TargetDir.empty() ? std::nullopt : std::optional<std::string>(Parsed.BuildOptions.TargetDir);
    auto TargetDirRes = ws::resolveWorkspaceTargetDir(ExplicitTargetDir, Parsed.BuildOptions.ExplicitManifestPath, Cwd, Graph.RootSpec.WorkspaceRootDir);
    if (!TargetDirRes)
    {
        std::vector<Diagnostic> Diags{std::move(TargetDirRes.error())};
        emitDiagnostics(ErrLog, Sources, Diags, Parsed.ErrorStyle, Common.Color);
        return ToolExitCode::InvocationFailed;
    }
    const std::string& TargetDir = *TargetDirRes;
    ws::ArtifactCacheStore Cache(TargetDir);

    std::ofstream TraceFile;
    std::shared_ptr<spdlog::logger> TraceLog;
    if (Common.Verbose && Common.LogFile.has_value())
    {
        TraceFile.open(ink::core::validatedPath(*Common.LogFile), std::ios::app | std::ios::binary);
        if (!TraceFile)
        {
            std::vector<Diagnostic> Diags{ink::toolchain::cli::invalidOption("--log-file", "could not open log file")};
            emitDiagnostics(ErrLog, Sources, Diags, Parsed.ErrorStyle, Common.Color);
            return ToolExitCode::InvocationFailed;
        }
        auto FileSink = std::make_shared<spdlog::sinks::ostream_sink_mt>(TraceFile);
        TraceLog = std::make_shared<spdlog::logger>("ink_test_trace", FileSink);
        TraceLog->set_pattern("%v");
    }
    if (Common.Verbose)
    {
        auto& VerboseLog = TraceLog != nullptr ? *TraceLog : ErrLog;
        VerboseLog.info("ink-test: {} workspace package(s), target-dir={}", Graph.Nodes.size(), TargetDir);
    }

    if (Parsed.RunCompileFailUi)
    {
        auto UiCasesRes = tst::buildUiCaseInputsFromGraph(Graph, Cache, Parsed.BuildOptions);
        if (!UiCasesRes)
        {
            std::vector<Diagnostic> Diags{std::move(UiCasesRes.error())};
            emitDiagnostics(ErrLog, Sources, Diags, Parsed.ErrorStyle, Common.Color);
            return ToolExitCode::InvocationFailed;
        }
        Parsed.UiCases = std::move(*UiCasesRes);
    }

    ink::core::CollectingDiagnosticConsumer DiagSink;
    ink::core::DiagnosticEngine DiagEngine(Sources);
    ink::core::ScopedDiagnosticConsumer Sub(DiagEngine, DiagSink);

    tst::TestDiscoveryHook Discovery;
    tst::TestRunner Runner(Graph, Cache, DiagEngine, Discovery, nullptr, &Sources);
    auto RunRes = Runner.execute(Parsed);
    auto Diags = DiagSink.takeDiagnostics();

    if (!RunRes)
    {
        Diags.push_back(std::move(RunRes.error()));
        emitDiagnostics(ErrLog, Sources, Diags, Parsed.ErrorStyle, Common.Color);
        return ink::core::mergeBatchExitCode(Diags, false, true);
    }

    auto emitReport = [&](const std::string& Report, bool Cancelled) -> bool
    {
        if (Parsed.ReportOutputPath.has_value())
        {
            const fs::path RepPath = ink::core::validatedPath(*Parsed.ReportOutputPath);
            if (RepPath.has_parent_path())
            {
                std::error_code Ec;
                fs::create_directories(RepPath.parent_path(), Ec);
                if (Ec)
                {
                    Diags.push_back(ink::core::makeDiagnostic<DiagnosticKind::DriverArtifactWriteFailed>({}, *Parsed.ReportOutputPath, "could not create test report directory: " + Ec.message()));
                    emitDiagnostics(ErrLog, Sources, Diags, Parsed.ErrorStyle, Common.Color, Cancelled);
                    return false;
                }
            }
            if (auto Written = ink::core::writeFileText(RepPath, Report); !Written)
            {
                Diags.push_back(ink::core::makeDiagnostic<DiagnosticKind::DriverArtifactWriteFailed>({}, *Parsed.ReportOutputPath, "could not write test report"));
                emitDiagnostics(ErrLog, Sources, Diags, Parsed.ErrorStyle, Common.Color, Cancelled);
                return false;
            }
            return true;
        }
        std::string_view View = Report;
        if (View.ends_with("\r\n"))
        {
            View.remove_suffix(2U);
        }
        else if (View.ends_with('\n'))
        {
            View.remove_suffix(1U);
        }
        OutLog.info("{}", View);
        return true;
    };

    if (Parsed.ListOnly)
    {
        if (Parsed.ReportFormat == tst::TestReportFormat::Json)
        {
            auto Reporter = tst::createTestReporter(tst::TestReportFormat::Json);
            const std::string Report = Reporter->formatSummary(*RunRes);
            if (!emitReport(Report, false))
            {
                return ink::core::mergeBatchExitCode(Diags, false, true);
            }
        }
        else
        {
            for (const auto& O : RunRes->Outcomes)
            {
                OutLog.info("{}", O.Descriptor.CanonicalTestName);
            }
        }
        emitDiagnostics(ErrLog, Sources, Diags, Parsed.ErrorStyle, Common.Color);
        return ink::core::mergeBatchExitCode(Diags, false);
    }

    auto Reporter = tst::createTestReporter(Parsed.ReportFormat);
    const std::string Report = Reporter->formatSummary(*RunRes);
    if (!emitReport(Report, RunRes->Cancelled))
    {
        return ink::core::mergeBatchExitCode(Diags, RunRes->Cancelled, true);
    }

    std::size_t FailedCount = 0U;
    for (const auto& O : RunRes->Outcomes)
    {
        if (O.Status == tst::TestStatus::Failed || O.Status == tst::TestStatus::TimedOut || O.Status == tst::TestStatus::Crashed)
        {
            ++FailedCount;
        }
    }
    if (FailedCount > 0U)
    {
        Diags.push_back(ink::core::makeDiagnostic<DiagnosticKind::ToolTestExecutionFailed>({}, static_cast<std::uint64_t>(FailedCount), static_cast<std::uint64_t>(RunRes->Outcomes.size())));
    }
    emitDiagnostics(ErrLog, Sources, Diags, Parsed.ErrorStyle, Common.Color, RunRes->Cancelled);
    return ink::core::mergeBatchExitCode(Diags, RunRes->Cancelled, FailedCount > 0U);
}
