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

    void emitDiagnostics(spdlog::logger& ErrLog, const ink::core::SourceManager& Sources, std::span<const Diagnostic> Diags, DiagnosticOutputStyle Style, ColorPolicy Color)
    {
        if (Diags.empty())
        {
            return;
        }
        ink::core::StructuredDiagnosticFormatter Formatter(Sources, Style, ink::toolchain::cli::useColor(Style, Color));
        if (Style == DiagnosticOutputStyle::Sarif210)
        {
            ErrLog.info("{}", Formatter.formatSarifLog(Diags, "ink-test", ink::core::DefaultInkVersion.toString(), false));
            return;
        }
        for (const auto& D : Diags)
        {
            ErrLog.info("{}", Formatter.formatDiagnostic(D));
        }
    }

    std::string buildHelpText()
    {
        return "Usage: ink-test [OPTIONS] [FILTER...] [-- HARNESS_ARGS...]\n"
               "Options:\n"
               "  --unit                         Run unit tests\n"
               "  --integration                  Run integration tests\n"
               "  --doc                          Run doc tests\n"
               "  --ui                           Run compile-fail UI diagnostic tests\n"
               "  --exact                        Match filters against exact canonical test names\n"
               "  --list                         List matching tests without running them\n"
               "  --no-run                       Compile tests (and verify UI tests) without running executables\n"
               "  --test-threads <N>             Maximum concurrent test executions\n"
               "  --timeout-ms <N>               Per-test timeout in milliseconds (default 60000)\n"
               "  --fail-fast                    Cancel remaining tests after first failure\n"
               "  --nocapture                    Stream test process output directly\n"
               "  --capture-stdout <PATH>        Capture test stdout to file\n"
               "  --capture-stderr <PATH>        Capture test stderr to file\n"
               "  --include-ignored              Run ignored tests as well\n"
               "  --ignored                      Run only ignored tests\n"
               "  --runner <CMD>                 External runner command prefix for cross-target execution\n"
               "  --format <pretty|terse|json|junit> Test summary output format\n"
               "  --output-report <PATH>         Write formatted report to file\n"
               "  -p, --package <PKG>            Select workspace package\n"
               "  --workspace                    Select all workspace members\n"
               "  --manifest-path <PATH>         Explicit ink.toml path\n"
               "  --target <TRIPLE>              Target triple\n"
               "  --sysroot <DIR>                Explicit Ink sysroot\n"
               "  --linker <lld|system|PATH>     Linker selection\n"
               "  --error-format <human|short|json|sarif> Diagnostic format\n"
               "  --color <auto|always|never>    Color policy\n"
               "  -h, --help                     Show help\n"
               "  -V, --version                  Show version";
    }

    std::expected<tst::TestRunRequest, Diagnostic> parseArgs(std::span<const std::string> Args, const std::optional<fs::path>& ExePath, ink::toolchain::cli::CommonOptions& Common)
    {
        namespace cli = ink::toolchain::cli;
        tst::TestRunRequest Parsed;
        Parsed.BuildOptions.ExecutablePath = ExePath;
        ws::WorkspacePlanParseState PlanState;
        bool AnyExplicitSuite = false;
        bool WantUnit = false;
        bool WantIntegration = false;
        bool WantDoc = false;
        bool WantUi = false;

        ws::WorkspacePlanRegisterOptions WsOpts;
        WsOpts.IncludeBuildControls = false;
        WsOpts.IncludeTargetCpuAndFeatures = false;
        WsOpts.IncludeCodegen = false;
        WsOpts.IncludeConfigAndLimits = false;
        WsOpts.IncludeLintOverrides = false;
        WsOpts.IncludeNativeToolchain = false;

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
    auto ParsedRes = parseArgs(std::span<const std::string>(*Collected).subspan(1U), ExePath, Common);
    if (!ParsedRes)
    {
        ink::core::SourceManager Sources;
        std::vector<Diagnostic> Diags{std::move(ParsedRes.error())};
        emitDiagnostics(ErrLog, Sources, Diags, Common.ErrorStyle, Common.Color);
        return ToolExitCode::InvocationFailed;
    }
    auto& Parsed = *ParsedRes;
    if (Common.ShowVersion)
    {
        OutLog.info("ink-test {}", ink::core::DefaultInkVersion.toString());
        return ToolExitCode::Success;
    }
    if (Common.ShowHelp)
    {
        OutLog.info("{}", buildHelpText());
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
        return ToolExitCode::InvocationFailed;
    }
    const auto& Graph = *GraphRes;

    std::string TargetDir = Parsed.BuildOptions.TargetDir;
    if (TargetDir.empty())
    {
        TargetDir = ink::toolchain::driver::pathToUtf8(ink::core::validatedPath(Graph.RootSpec.WorkspaceRootDir) / "target");
    }
    ws::ArtifactCacheStore Cache(TargetDir);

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
    tst::TestRunner Runner(Graph, Cache, DiagEngine, Discovery, nullptr);
    auto RunRes = Runner.execute(Parsed);
    auto Diags = DiagSink.takeDiagnostics();

    if (!RunRes)
    {
        Diags.push_back(std::move(RunRes.error()));
        emitDiagnostics(ErrLog, Sources, Diags, Parsed.ErrorStyle, Common.Color);
        return ToolExitCode::InvocationFailed;
    }

    if (Parsed.ListOnly)
    {
        for (const auto& O : RunRes->Outcomes)
        {
            OutLog.info("{}", O.Descriptor.CanonicalTestName);
        }
        return ToolExitCode::Success;
    }

    auto Reporter = tst::createTestReporter(Parsed.ReportFormat);
    const std::string Report = Reporter->formatSummary(*RunRes);
    if (Parsed.ReportOutputPath.has_value())
    {
        const fs::path RepPath = ink::core::validatedPath(*Parsed.ReportOutputPath);
        if (RepPath.has_parent_path())
        {
            std::error_code Ec;
            fs::create_directories(RepPath.parent_path(), Ec);
        }
        if (auto Written = ink::core::writeFileText(RepPath, Report); !Written)
        {
            const auto Error = ink::core::makeDiagnostic<DiagnosticKind::DriverArtifactWriteFailed>({}, *Parsed.ReportOutputPath, "could not write test report");
            emitDiagnostics(ErrLog, Sources, std::span(&Error, 1U), Parsed.ErrorStyle, Common.Color);
            return ToolExitCode::InvocationFailed;
        }
    }
    else
    {
        OutLog.info("{}", Report);
    }

    std::size_t FailedCount = 0U;
    for (const auto& O : RunRes->Outcomes)
    {
        if (O.Status != tst::TestStatus::Passed && O.Status != tst::TestStatus::Skipped)
        {
            ++FailedCount;
        }
    }
    if (FailedCount > 0U)
    {
        Diags.push_back(ink::core::makeDiagnostic<DiagnosticKind::ToolTestExecutionFailed>({}, static_cast<std::uint64_t>(FailedCount), static_cast<std::uint64_t>(RunRes->Outcomes.size())));
    }
    if (!Diags.empty())
    {
        emitDiagnostics(ErrLog, Sources, Diags, Parsed.ErrorStyle, Common.Color);
    }

    if (RunRes->Cancelled)
    {
        return ToolExitCode::Cancelled;
    }
    return FailedCount > 0U ? ToolExitCode::CheckFailed : ToolExitCode::Success;
}
