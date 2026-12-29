#include "ink/core/diagnostic/diagnostic.h"
#include "ink/core/diagnostic/diagnostic_consumer.h"
#include "ink/core/diagnostic/diagnostic_engine.h"
#include "ink/core/diagnostic/structured_diagnostic_formatter.h"
#include "ink/core/diagnostic/tool_exit_code.h"
#include "ink/core/source/source_manager.h"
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

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <shellapi.h>
#endif

namespace
{
    namespace fs = std::filesystem;
    namespace ws = ink::toolchain::workspace;
    namespace tst = ink::toolchain::testing;
    namespace drv = ink::toolchain::driver;

    using ink::core::ColorPolicy;
    using ink::core::Diagnostic;
    using ink::core::DiagnosticKind;
    using ink::core::DiagnosticOutputStyle;
    using ink::core::ToolExitCode;

    fs::path fromUtf8Path(std::string_view Text)
    {
        if (auto Parsed = ink::core::pathFromUtf8(Text))
        {
            return std::move(*Parsed);
        }
        return fs::path(std::string(Text));
    }

    std::string utf8Path(const fs::path& Path)
    {
        const auto U8 = Path.u8string();
        return std::string(reinterpret_cast<const char*>(U8.data()), U8.size());
    }

    std::expected<std::vector<std::string>, std::string> collectUtf8Arguments(int Argc, char** Argv)
    {
#if defined(_WIN32)
        (void)Argc;
        (void)Argv;
        int WideArgc = 0;
        LPWSTR* WideArgv = CommandLineToArgvW(GetCommandLineW(), &WideArgc);
        if (WideArgv == nullptr)
        {
            return std::unexpected("failed to retrieve Windows command line");
        }
        std::vector<std::string> Result;
        Result.reserve(static_cast<std::size_t>(WideArgc));
        for (int I = 0; I < WideArgc; ++I)
        {
            const int Needed = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, WideArgv[I], -1, nullptr, 0, nullptr, nullptr);
            if (Needed <= 0)
            {
                LocalFree(WideArgv);
                return std::unexpected("command-line argument contains invalid UTF-16");
            }
            std::string Str(static_cast<std::size_t>(Needed - 1), '\0');
            WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, WideArgv[I], -1, Str.data(), Needed, nullptr, nullptr);
            Result.push_back(std::move(Str));
        }
        LocalFree(WideArgv);
        return Result;
#else
        std::vector<std::string> Result;
        Result.reserve(static_cast<std::size_t>(Argc));
        for (int I = 0; I < Argc; ++I)
        {
            Result.emplace_back(Argv[I] != nullptr ? Argv[I] : "");
        }
        return Result;
#endif
    }

    std::optional<fs::path> resolveExecutablePath(std::string_view Argv0)
    {
#if defined(_WIN32)
        std::wstring Buf(32768U, L'\0');
        const DWORD Len = GetModuleFileNameW(nullptr, Buf.data(), static_cast<DWORD>(Buf.size()));
        if (Len > 0U && Len < Buf.size())
        {
            Buf.resize(Len);
            return fs::path(Buf);
        }
#endif
        if (Argv0.empty())
        {
            return std::nullopt;
        }
        std::error_code Ec;
        const fs::path Abs = fs::absolute(fromUtf8Path(Argv0), Ec);
        return Ec ? std::optional<fs::path>(fromUtf8Path(Argv0)) : std::optional<fs::path>(Abs);
    }

    void emitDiagnostics(spdlog::logger& ErrLog, const ink::core::SourceManager& Sources, std::span<const Diagnostic> Diags, DiagnosticOutputStyle Style, ColorPolicy Color)
    {
        if (Diags.empty())
        {
            return;
        }
        ink::core::StructuredDiagnosticFormatter Formatter(Sources, Style, Color == ColorPolicy::Always);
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

    struct TestCliParsed
    {
            tst::TestRunRequest Req;
            std::optional<std::string> LogFile;
            ColorPolicy Color = ColorPolicy::Auto;
            bool ShowHelp = false;
            bool ShowVersion = false;
    };

    std::expected<TestCliParsed, Diagnostic> parseArgs(std::span<const std::string> Args, const std::optional<fs::path>& ExePath)
    {
        TestCliParsed Parsed;
        Parsed.Req.BuildOptions.ExecutablePath = ExePath;
        bool AnyExplicitSuite = false;
        bool WantUnit = false;
        bool WantIntegration = false;
        bool WantDoc = false;
        bool WantUi = false;

        for (std::size_t I = 0U; I < Args.size(); ++I)
        {
            if (Args[I] == "--")
            {
                for (std::size_t J = I + 1U; J < Args.size(); ++J)
                {
                    Parsed.Req.HarnessArgs.push_back(Args[J]);
                }
                break;
            }
            const std::string_view Arg = Args[I];
            std::string_view Flag = Arg;
            std::optional<std::string_view> InlineVal;
            if (Arg.starts_with("--"))
            {
                if (const std::size_t Eq = Arg.find('='); Eq != std::string_view::npos)
                {
                    Flag = Arg.substr(0U, Eq);
                    InlineVal = Arg.substr(Eq + 1U);
                }
            }
            auto TakeVal = [&]() -> std::expected<std::string_view, Diagnostic>
            {
                if (InlineVal.has_value())
                {
                    return *InlineVal;
                }
                if (I + 1U >= Args.size())
                {
                    return std::unexpected(ink::core::makeDiagnostic<DiagnosticKind::DriverInvalidArgument>({}, std::string(Flag), "missing option value"));
                }
                return std::string_view(Args[++I]);
            };

            if (Flag == "-h" || Flag == "--help")
            {
                Parsed.ShowHelp = true;
                return Parsed;
            }
            if (Flag == "-V" || Flag == "--version")
            {
                Parsed.ShowVersion = true;
                return Parsed;
            }
            if (Flag == "--unit")
            {
                AnyExplicitSuite = true;
                WantUnit = true;
            }
            else if (Flag == "--integration")
            {
                AnyExplicitSuite = true;
                WantIntegration = true;
            }
            else if (Flag == "--doc")
            {
                AnyExplicitSuite = true;
                WantDoc = true;
            }
            else if (Flag == "--ui")
            {
                AnyExplicitSuite = true;
                WantUi = true;
            }
            else if (Flag == "--exact")
            {
                Parsed.Req.ExactFilter = true;
            }
            else if (Flag == "--list")
            {
                Parsed.Req.ListOnly = true;
            }
            else if (Flag == "--no-run")
            {
                Parsed.Req.CompileOnly = true;
            }
            else if (Flag == "--nocapture")
            {
                Parsed.Req.NoCapture = true;
            }
            else if (Flag == "--fail-fast")
            {
                Parsed.Req.FailFast = true;
            }
            else if (Flag == "--include-ignored")
            {
                Parsed.Req.IncludeIgnored = true;
            }
            else if (Flag == "--ignored")
            {
                Parsed.Req.OnlyIgnored = true;
            }
            else if (Flag == "--test-threads")
            {
                auto V = TakeVal();
                if (!V)
                {
                    return std::unexpected(std::move(V.error()));
                }
                std::uint32_t N = 0U;
                const auto [End, Ec] = std::from_chars(V->data(), V->data() + V->size(), N);
                if (Ec != std::errc{} || End != V->data() + V->size())
                {
                    return std::unexpected(ink::core::makeDiagnostic<DiagnosticKind::DriverInvalidArgument>({}, "--test-threads", "invalid integer"));
                }
                Parsed.Req.TestThreads = N;
            }
            else if (Flag == "--timeout-ms")
            {
                auto V = TakeVal();
                if (!V)
                {
                    return std::unexpected(std::move(V.error()));
                }
                std::uint64_t N = 0U;
                const auto [End, Ec] = std::from_chars(V->data(), V->data() + V->size(), N);
                if (Ec != std::errc{} || End != V->data() + V->size())
                {
                    return std::unexpected(ink::core::makeDiagnostic<DiagnosticKind::DriverInvalidArgument>({}, "--timeout-ms", "invalid integer"));
                }
                Parsed.Req.TimeoutMillis = N;
            }
            else if (Flag == "--runner")
            {
                auto V = TakeVal();
                if (!V)
                {
                    return std::unexpected(std::move(V.error()));
                }
                Parsed.Req.ExternalRunnerPrefix = std::string(*V);
            }
            else if (Flag == "--output-report")
            {
                auto V = TakeVal();
                if (!V)
                {
                    return std::unexpected(std::move(V.error()));
                }
                Parsed.Req.ReportOutputPath = std::string(*V);
            }
            else if (Flag == "--capture-stdout")
            {
                auto V = TakeVal();
                if (!V)
                {
                    return std::unexpected(std::move(V.error()));
                }
                Parsed.Req.StdoutCapturePath = std::string(*V);
            }
            else if (Flag == "--capture-stderr")
            {
                auto V = TakeVal();
                if (!V)
                {
                    return std::unexpected(std::move(V.error()));
                }
                Parsed.Req.StderrCapturePath = std::string(*V);
            }
            else if (Flag == "--log-file")
            {
                auto V = TakeVal();
                if (!V)
                {
                    return std::unexpected(std::move(V.error()));
                }
                Parsed.LogFile = std::string(*V);
            }
            else if (Flag == "--format")
            {
                auto V = TakeVal();
                if (!V)
                {
                    return std::unexpected(std::move(V.error()));
                }
                if (*V == "pretty")
                {
                    Parsed.Req.ReportFormat = tst::TestReportFormat::Pretty;
                }
                else if (*V == "terse")
                {
                    Parsed.Req.ReportFormat = tst::TestReportFormat::Terse;
                }
                else if (*V == "json")
                {
                    Parsed.Req.ReportFormat = tst::TestReportFormat::Json;
                }
                else if (*V == "junit")
                {
                    Parsed.Req.ReportFormat = tst::TestReportFormat::JUnit;
                }
                else
                {
                    return std::unexpected(ink::core::makeDiagnostic<DiagnosticKind::DriverInvalidArgument>({}, "--format", "expected pretty, terse, json, or junit"));
                }
            }
            else if (Flag == "-p" || Flag == "--package")
            {
                auto V = TakeVal();
                if (!V)
                {
                    return std::unexpected(std::move(V.error()));
                }
                Parsed.Req.BuildOptions.SelectedPackages.emplace_back(*V);
            }
            else if (Flag == "--workspace")
            {
                Parsed.Req.BuildOptions.AllWorkspaceMembers = true;
            }
            else if (Flag == "--manifest-path")
            {
                auto V = TakeVal();
                if (!V)
                {
                    return std::unexpected(std::move(V.error()));
                }
                Parsed.Req.BuildOptions.ExplicitManifestPath = std::string(*V);
            }
            else if (Flag == "--target-dir")
            {
                auto V = TakeVal();
                if (!V)
                {
                    return std::unexpected(std::move(V.error()));
                }
                Parsed.Req.BuildOptions.TargetDir = std::string(*V);
            }
            else if (Flag == "--target")
            {
                auto V = TakeVal();
                if (!V)
                {
                    return std::unexpected(std::move(V.error()));
                }
                Parsed.Req.BuildOptions.TargetSpec.Triple = std::string(*V);
            }
            else if (Flag == "--sysroot")
            {
                auto V = TakeVal();
                if (!V)
                {
                    return std::unexpected(std::move(V.error()));
                }
                Parsed.Req.BuildOptions.ExplicitSysroot = std::string(*V);
            }
            else if (Flag == "--linker")
            {
                auto V = TakeVal();
                if (!V)
                {
                    return std::unexpected(std::move(V.error()));
                }
                Parsed.Req.BuildOptions.LinkerChoice = std::string(*V);
            }
            else if (Flag == "--features")
            {
                auto V = TakeVal();
                if (!V)
                {
                    return std::unexpected(std::move(V.error()));
                }
                std::string_view Rest = *V;
                while (!Rest.empty())
                {
                    const std::size_t Comma = Rest.find(',');
                    const std::string_view Part = Comma == std::string_view::npos ? Rest : Rest.substr(0U, Comma);
                    if (!Part.empty())
                    {
                        Parsed.Req.BuildOptions.ExtraFeatures.emplace_back(Part);
                    }
                    if (Comma == std::string_view::npos)
                    {
                        break;
                    }
                    Rest.remove_prefix(Comma + 1U);
                }
            }
            else if (Flag == "--all-features")
            {
                Parsed.Req.BuildOptions.AllFeatures = true;
            }
            else if (Flag == "--no-default-features")
            {
                Parsed.Req.BuildOptions.NoDefaultFeatures = true;
            }
            else if (Flag == "--release")
            {
                Parsed.Req.BuildOptions.ProfileName = "release";
                Parsed.Req.BuildOptions.HasExplicitProfile = true;
            }
            else if (Flag == "--profile")
            {
                auto V = TakeVal();
                if (!V)
                {
                    return std::unexpected(std::move(V.error()));
                }
                Parsed.Req.BuildOptions.ProfileName = std::string(*V);
                Parsed.Req.BuildOptions.HasExplicitProfile = true;
            }
            else if (Flag == "--error-format")
            {
                auto V = TakeVal();
                if (!V)
                {
                    return std::unexpected(std::move(V.error()));
                }
                if (*V == "human")
                {
                    Parsed.Req.ErrorStyle = DiagnosticOutputStyle::Human;
                }
                else if (*V == "short")
                {
                    Parsed.Req.ErrorStyle = DiagnosticOutputStyle::Short;
                }
                else if (*V == "json")
                {
                    Parsed.Req.ErrorStyle = DiagnosticOutputStyle::JsonLines;
                }
                else if (*V == "sarif")
                {
                    Parsed.Req.ErrorStyle = DiagnosticOutputStyle::Sarif210;
                }
                else
                {
                    return std::unexpected(ink::core::makeDiagnostic<DiagnosticKind::DriverInvalidArgument>({}, "--error-format", "unknown error format"));
                }
            }
            else if (Flag == "--color")
            {
                auto V = TakeVal();
                if (!V)
                {
                    return std::unexpected(std::move(V.error()));
                }
                if (*V == "auto")
                {
                    Parsed.Color = ColorPolicy::Auto;
                }
                else if (*V == "always")
                {
                    Parsed.Color = ColorPolicy::Always;
                }
                else if (*V == "never")
                {
                    Parsed.Color = ColorPolicy::Never;
                }
                else
                {
                    return std::unexpected(ink::core::makeDiagnostic<DiagnosticKind::DriverInvalidArgument>({}, "--color", "unknown color policy"));
                }
            }
            else if (!Arg.starts_with('-'))
            {
                Parsed.Req.Filters.emplace_back(Arg);
            }
            else
            {
                return std::unexpected(ink::core::makeDiagnostic<DiagnosticKind::DriverInvalidArgument>({}, std::string(Flag), "unknown option"));
            }
        }

        if (AnyExplicitSuite)
        {
            Parsed.Req.RunUnit = WantUnit;
            Parsed.Req.RunIntegration = WantIntegration;
            Parsed.Req.RunDocTests = WantDoc;
            Parsed.Req.RunCompileFailUi = WantUi;
        }

        Parsed.Req.BuildOptions.BuildUnitTests = Parsed.Req.RunUnit;
        Parsed.Req.BuildOptions.DiscoverIntegrationTests = Parsed.Req.RunIntegration;
        Parsed.Req.BuildOptions.BuildDocTests = Parsed.Req.RunDocTests;
        Parsed.Req.BuildOptions.DiscoverUiTests = Parsed.Req.RunCompileFailUi;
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

    const auto Collected = collectUtf8Arguments(Argc, Argv);
    if (!Collected || Collected->empty())
    {
        ErrLog.info("error: failed to decode command-line arguments as UTF-8");
        return ToolExitCode::InvocationFailed;
    }
    const auto ExePath = resolveExecutablePath((*Collected)[0]);

    std::vector<std::string_view> RawViews;
    for (std::size_t I = 1U; I < Collected->size(); ++I)
    {
        RawViews.emplace_back((*Collected)[I]);
    }
    auto Expanded = drv::ResponseFileExpander::expand(RawViews, [](std::string_view Tok) -> bool
                                                      {
                                                          return Tok == "--";
                                                      });
    if (!Expanded)
    {
        ink::core::SourceManager Sources;
        std::vector<Diagnostic> Diags{std::move(Expanded.error())};
        emitDiagnostics(ErrLog, Sources, Diags, DiagnosticOutputStyle::Human, ColorPolicy::Auto);
        return ToolExitCode::InvocationFailed;
    }

    auto ParsedRes = parseArgs(*Expanded, ExePath);
    if (!ParsedRes)
    {
        ink::core::SourceManager Sources;
        std::vector<Diagnostic> Diags{std::move(ParsedRes.error())};
        emitDiagnostics(ErrLog, Sources, Diags, DiagnosticOutputStyle::Human, ColorPolicy::Auto);
        return ToolExitCode::InvocationFailed;
    }
    auto& Parsed = *ParsedRes;
    if (Parsed.ShowVersion)
    {
        OutLog.info("ink-test {}", ink::core::DefaultInkVersion.toString());
        return ToolExitCode::Success;
    }
    if (Parsed.ShowHelp)
    {
        OutLog.info("{}", buildHelpText());
        return ToolExitCode::Success;
    }

    ink::core::SourceManager Sources;
    if (auto Ch = tst::precheckTestChannels(Parsed.Req, Parsed.LogFile); !Ch)
    {
        std::vector<Diagnostic> Diags{std::move(Ch.error())};
        emitDiagnostics(ErrLog, Sources, Diags, Parsed.Req.ErrorStyle, Parsed.Color);
        return ToolExitCode::InvocationFailed;
    }

    const std::string Cwd = utf8Path(fs::current_path());
    auto GraphRes = ws::WorkspaceResolver::resolve(Cwd, Parsed.Req.BuildOptions);
    if (!GraphRes)
    {
        std::vector<Diagnostic> Diags{std::move(GraphRes.error())};
        emitDiagnostics(ErrLog, Sources, Diags, Parsed.Req.ErrorStyle, Parsed.Color);
        return ToolExitCode::InvocationFailed;
    }
    const auto& Graph = *GraphRes;

    std::string TargetDir = Parsed.Req.BuildOptions.TargetDir;
    if (TargetDir.empty())
    {
        TargetDir = utf8Path(fromUtf8Path(Graph.RootSpec.WorkspaceRootDir) / "target");
    }
    ws::ArtifactCacheStore Cache(TargetDir);

    if (Parsed.Req.RunCompileFailUi)
    {
        auto UiCasesRes = tst::buildUiCaseInputsFromGraph(Graph, Cache, Parsed.Req.BuildOptions);
        if (!UiCasesRes)
        {
            std::vector<Diagnostic> Diags{std::move(UiCasesRes.error())};
            emitDiagnostics(ErrLog, Sources, Diags, Parsed.Req.ErrorStyle, Parsed.Color);
            return ToolExitCode::InvocationFailed;
        }
        Parsed.Req.UiCases = std::move(*UiCasesRes);
    }

    ink::core::CollectingDiagnosticConsumer DiagSink;
    ink::core::DiagnosticEngine DiagEngine(Sources);
    ink::core::ScopedDiagnosticConsumer Sub(DiagEngine, DiagSink);

    tst::TestDiscoveryHook Discovery;
    tst::TestRunner Runner(Graph, Cache, DiagEngine, Discovery, nullptr);
    auto RunRes = Runner.execute(Parsed.Req);
    auto Diags = DiagSink.takeDiagnostics();

    if (!RunRes)
    {
        Diags.push_back(std::move(RunRes.error()));
        emitDiagnostics(ErrLog, Sources, Diags, Parsed.Req.ErrorStyle, Parsed.Color);
        return ToolExitCode::InvocationFailed;
    }

    if (Parsed.Req.ListOnly)
    {
        for (const auto& O : RunRes->Outcomes)
        {
            OutLog.info("{}", O.Descriptor.CanonicalTestName);
        }
        return ToolExitCode::Success;
    }

    auto Reporter = tst::createTestReporter(Parsed.Req.ReportFormat);
    const std::string Report = Reporter->formatSummary(*RunRes);
    if (Parsed.Req.ReportOutputPath.has_value())
    {
        const fs::path RepPath = fromUtf8Path(*Parsed.Req.ReportOutputPath);
        if (RepPath.has_parent_path())
        {
            std::error_code Ec;
            fs::create_directories(RepPath.parent_path(), Ec);
        }
        std::ofstream Out(RepPath, std::ios::binary | std::ios::trunc);
        Out.write(Report.data(), static_cast<std::streamsize>(Report.size()));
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
        emitDiagnostics(ErrLog, Sources, Diags, Parsed.Req.ErrorStyle, Parsed.Color);
    }

    if (RunRes->Cancelled)
    {
        return ToolExitCode::Cancelled;
    }
    return FailedCount > 0U ? ToolExitCode::CheckFailed : ToolExitCode::Success;
}
