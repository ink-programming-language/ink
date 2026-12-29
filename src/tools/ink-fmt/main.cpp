#include "ink/core/config/config_manager.h"
#include "ink/core/diagnostic/diagnostic_builder.h"
#include "ink/core/diagnostic/diagnostic_consumer.h"
#include "ink/core/diagnostic/diagnostic_engine.h"
#include "ink/core/diagnostic/structured_diagnostic_formatter.h"
#include "ink/core/diagnostic/tool_exit_code.h"
#include "ink/core/source/source_manager.h"
#include "ink/core/support/native_path.h"
#include "ink/toolchain/fmt/source_formatter.h"

#include <spdlog/logger.h>
#include <spdlog/sinks/stdout_sinks.h>

#include <algorithm>
#include <charconv>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <io.h>
#include <windows.h>
#include <shellapi.h>
#else
#include <unistd.h>
#endif

namespace
{
    namespace fs = std::filesystem;
    namespace fmtlib = ink::toolchain::fmt;
    using ink::core::ToolExitCode;

    constexpr char ToolName[] = "ink-fmt";

    std::optional<std::vector<std::string>> collectUtf8Arguments([[maybe_unused]] int Argc, [[maybe_unused]] char** Argv)
    {
        std::vector<std::string> Args;
#if defined(_WIN32)
        int WideArgc = 0;
        LPWSTR* WideArgv = CommandLineToArgvW(GetCommandLineW(), &WideArgc);
        if (WideArgv == nullptr)
        {
            return std::nullopt;
        }
        Args.reserve(static_cast<std::size_t>(WideArgc));
        for (int I = 0; I < WideArgc; ++I)
        {
            auto Utf8 = ink::core::wideToUtf8(WideArgv[I]);
            if (!Utf8)
            {
                LocalFree(WideArgv);
                return std::nullopt;
            }
            Args.push_back(std::move(*Utf8));
        }
        LocalFree(WideArgv);
#else
        Args.assign(Argv, Argv + Argc);
#endif
        return Args;
    }

    bool stderrIsTty() noexcept
    {
#if defined(_WIN32)
        return _isatty(_fileno(stderr)) != 0;
#else
        return isatty(STDERR_FILENO) != 0;
#endif
    }

    bool shouldUseColor(ink::core::ColorPolicy Policy, ink::core::DiagnosticOutputStyle Style) noexcept
    {
        if (Style == ink::core::DiagnosticOutputStyle::JsonLines || Style == ink::core::DiagnosticOutputStyle::Sarif210)
        {
            return false;
        }
        if (Policy == ink::core::ColorPolicy::Always)
        {
            return true;
        }
        if (Policy == ink::core::ColorPolicy::Never)
        {
            return false;
        }
        return stderrIsTty();
    }

    void emitDiagnostics(spdlog::logger& ErrLog, const ink::core::SourceManager& Sources, std::span<const ink::core::Diagnostic> Entries, ink::core::DiagnosticOutputStyle Style, ink::core::ColorPolicy Color)
    {
        const ink::core::StructuredDiagnosticFormatter Formatter(Sources, Style, shouldUseColor(Color, Style));
        if (Style == ink::core::DiagnosticOutputStyle::Sarif210)
        {
            ErrLog.info("{}", Formatter.formatSarifLog(Entries, ToolName, ink::core::DefaultInkVersion.toString(), false));
            return;
        }
        for (const auto& Entry : Entries)
        {
            ErrLog.info("{}", Formatter.formatDiagnostic(Entry));
        }
    }

    std::string buildHelpText()
    {
        return "Usage: ink-fmt [OPTIONS] [FILES_OR_DIRS...]\n"
               "Options:\n"
               "  --check                        Check formatting without modifying files (INK-L0001 on diff)\n"
               "  --diff                         Print unified diff to stdout without modifying files\n"
               "  --stdin                        Read source from stdin and write formatted output to stdout\n"
               "  --config <PATH>                Load explicit .inkfmt.toml configuration file\n"
               "  --range <START_LINE:END_LINE>  Format only the inclusive 1-based line range\n"
               "  --indent-width <N>             Override indent width\n"
               "  --max-width <N>                Override max line width\n"
               "  --brace-style <same-line|allman> Override brace placement style\n"
               "  --error-format <human|short|json|sarif> Diagnostic output format\n"
               "  --color <auto|always|never>    Color policy\n"
               "  -h, --help                     Show help\n"
               "  -V, --version                  Show version\n";
    }

    std::optional<ink::core::SourceRange> lineRangeToByteRange(const ink::core::SourceBuffer& Buf, std::size_t StartLine, std::size_t EndLine)
    {
        if (StartLine == 0U || EndLine < StartLine)
        {
            return std::nullopt;
        }
        const auto& Starts = Buf.lineStarts();
        if (Starts.empty() || StartLine > Starts.size())
        {
            return std::nullopt;
        }
        const std::size_t BeginByte = Starts[StartLine - 1U];
        const std::size_t EndByte = (EndLine < Starts.size()) ? Starts[EndLine] : Buf.byteLength();
        return ink::core::SourceRange::fromByteOffsets(BeginByte, EndByte);
    }
} // namespace

int main(int Argc, char** Argv)
{
    auto StdoutSink = std::make_shared<spdlog::sinks::stdout_sink_mt>();
    auto StderrSink = std::make_shared<spdlog::sinks::stderr_sink_mt>();
    spdlog::logger OutLog("ink_fmt_stdout", StdoutSink);
    spdlog::logger ErrLog("ink_fmt_stderr", StderrSink);
    OutLog.set_pattern("%v");
    ErrLog.set_pattern("%v");
    OutLog.set_level(spdlog::level::info);
    ErrLog.set_level(spdlog::level::info);

    const auto ArgsOpt = collectUtf8Arguments(Argc, Argv);
    if (!ArgsOpt)
    {
        ErrLog.info("error: failed to decode command-line arguments");
        return ToolExitCode::InvocationFailed;
    }
    const auto& Args = *ArgsOpt;

    bool CheckOnly = false;
    bool PrintDiff = false;
    bool ReadStdin = false;
    bool ShowHelp = false;
    bool ShowVersion = false;
    std::optional<std::string> ConfigPath;
    std::optional<std::pair<std::size_t, std::size_t>> LineRange;
    std::optional<std::uint32_t> OverrideIndent;
    std::optional<std::uint32_t> OverrideMaxWidth;
    std::optional<fmtlib::BraceStyle> OverrideBrace;
    ink::core::DiagnosticOutputStyle ErrorStyle = ink::core::DiagnosticOutputStyle::Human;
    ink::core::ColorPolicy Color = ink::core::ColorPolicy::Auto;
    std::vector<std::string> InputPaths;

    ink::core::SourceManager Sources;
    ink::core::CollectingDiagnosticConsumer Collector;
    ink::core::DiagnosticEngine DiagEngine(Sources);
    ink::core::ScopedDiagnosticConsumer Sub(DiagEngine, Collector);

    for (std::size_t I = 1U; I < Args.size(); ++I)
    {
        const std::string_view Arg = Args[I];
        auto SplitFlag = [](std::string_view S) -> std::pair<std::string_view, std::optional<std::string_view>>
        {
            if (S.starts_with("--"))
            {
                if (const auto Eq = S.find('='); Eq != std::string_view::npos)
                {
                    return {S.substr(0U, Eq), S.substr(Eq + 1U)};
                }
            }
            return {S, std::nullopt};
        };
        const auto [Flag, InlineVal] = SplitFlag(Arg);
        auto TakeVal = [&]() -> std::optional<std::string_view>
        {
            if (InlineVal.has_value())
            {
                return *InlineVal;
            }
            if (I + 1U >= Args.size())
            {
                DiagEngine.report<ink::core::DiagnosticKind::DriverInvalidArgument>({}, std::string(Flag), "option requires a value");
                return std::nullopt;
            }
            return std::string_view(Args[++I]);
        };

        if (Flag == "-h" || Flag == "--help")
        {
            ShowHelp = true;
        }
        else if (Flag == "-V" || Flag == "--version")
        {
            ShowVersion = true;
        }
        else if (Flag == "-v" || Flag == "--verbose")
        {
            continue;
        }
        else if (Flag == "--check")
        {
            CheckOnly = true;
        }
        else if (Flag == "--diff")
        {
            PrintDiff = true;
        }
        else if (Flag == "--stdin")
        {
            ReadStdin = true;
        }
        else if (Flag == "--config")
        {
            if (auto V = TakeVal())
            {
                ConfigPath = std::string(*V);
            }
        }
        else if (Flag == "--range")
        {
            if (auto V = TakeVal())
            {
                const auto Colon = V->find(':');
                std::size_t S = 0U;
                std::size_t E = 0U;
                bool Ok = false;
                if (Colon != std::string_view::npos)
                {
                    const auto SPart = V->substr(0U, Colon);
                    const auto EPart = V->substr(Colon + 1U);
                    const auto R1 = std::from_chars(SPart.data(), SPart.data() + SPart.size(), S);
                    const auto R2 = std::from_chars(EPart.data(), EPart.data() + EPart.size(), E);
                    Ok = (R1.ec == std::errc{} && R1.ptr == SPart.data() + SPart.size() && R2.ec == std::errc{} && R2.ptr == EPart.data() + EPart.size() && S >= 1U && E >= S);
                }
                if (!Ok)
                {
                    DiagEngine.report<ink::core::DiagnosticKind::DriverInvalidArgument>({}, "--range", "expected START_LINE:END_LINE");
                }
                else
                {
                    LineRange = {S, E};
                }
            }
        }
        else if (Flag == "--indent-width")
        {
            if (auto V = TakeVal())
            {
                std::uint32_t N = 0U;
                const auto R = std::from_chars(V->data(), V->data() + V->size(), N);
                if (R.ec != std::errc{} || R.ptr != V->data() + V->size() || N == 0U || N > 16U)
                {
                    DiagEngine.report<ink::core::DiagnosticKind::DriverInvalidArgument>({}, "--indent-width", "invalid indent width");
                }
                else
                {
                    OverrideIndent = N;
                }
            }
        }
        else if (Flag == "--max-width")
        {
            if (auto V = TakeVal())
            {
                std::uint32_t N = 0U;
                const auto R = std::from_chars(V->data(), V->data() + V->size(), N);
                if (R.ec != std::errc{} || R.ptr != V->data() + V->size() || N < 20U)
                {
                    DiagEngine.report<ink::core::DiagnosticKind::DriverInvalidArgument>({}, "--max-width", "invalid max width");
                }
                else
                {
                    OverrideMaxWidth = N;
                }
            }
        }
        else if (Flag == "--brace-style")
        {
            if (auto V = TakeVal())
            {
                const auto Parsed = fmtlib::parseBraceStyle(*V);
                if (!Parsed)
                {
                    DiagEngine.report<ink::core::DiagnosticKind::DriverInvalidArgument>({}, "--brace-style", "expected 'same-line' or 'allman'");
                }
                else
                {
                    OverrideBrace = *Parsed;
                }
            }
        }
        else if (Flag == "--error-format")
        {
            if (auto V = TakeVal())
            {
                if (*V == "human")
                {
                    ErrorStyle = ink::core::DiagnosticOutputStyle::Human;
                }
                else if (*V == "short")
                {
                    ErrorStyle = ink::core::DiagnosticOutputStyle::Short;
                }
                else if (*V == "json")
                {
                    ErrorStyle = ink::core::DiagnosticOutputStyle::JsonLines;
                }
                else if (*V == "sarif")
                {
                    ErrorStyle = ink::core::DiagnosticOutputStyle::Sarif210;
                }
                else
                {
                    DiagEngine.report<ink::core::DiagnosticKind::DriverInvalidArgument>({}, "--error-format", "unsupported error format");
                }
            }
        }
        else if (Flag == "--color")
        {
            if (auto V = TakeVal())
            {
                if (*V == "auto")
                {
                    Color = ink::core::ColorPolicy::Auto;
                }
                else if (*V == "always")
                {
                    Color = ink::core::ColorPolicy::Always;
                }
                else if (*V == "never")
                {
                    Color = ink::core::ColorPolicy::Never;
                }
                else
                {
                    DiagEngine.report<ink::core::DiagnosticKind::DriverInvalidArgument>({}, "--color", "unsupported color policy");
                }
            }
        }
        else if (!Arg.starts_with('-'))
        {
            InputPaths.push_back(Args[I]);
        }
        else
        {
            DiagEngine.report<ink::core::DiagnosticKind::DriverInvalidArgument>({}, std::string(Flag), "unknown option");
        }
    }

    if (ShowHelp)
    {
        OutLog.info("{}", buildHelpText());
        return ToolExitCode::Success;
    }
    if (ShowVersion)
    {
        OutLog.info("ink-fmt {}", ink::core::DefaultInkVersion.toString());
        return ToolExitCode::Success;
    }

    auto EarlyDiags = Collector.takeDiagnostics();
    if (!EarlyDiags.empty())
    {
        emitDiagnostics(ErrLog, Sources, EarlyDiags, ErrorStyle, Color);
        return ToolExitCode::InvocationFailed;
    }

    fmtlib::FormatConfig BaseConfig;
    if (ConfigPath.has_value())
    {
        auto Loaded = fmtlib::SourceFormatter::loadConfig(*ConfigPath);
        if (!Loaded)
        {
            std::vector<ink::core::Diagnostic> Diags{std::move(Loaded.error())};
            emitDiagnostics(ErrLog, Sources, Diags, ErrorStyle, Color);
            return ToolExitCode::InvocationFailed;
        }
        BaseConfig = std::move(*Loaded);
    }
    else if (!InputPaths.empty())
    {
        if (auto Disc = fmtlib::SourceFormatter::discoverConfigFile(InputPaths.front()); Disc.has_value() && !Disc->empty())
        {
            if (auto Loaded = fmtlib::SourceFormatter::loadConfig(*Disc))
            {
                BaseConfig = std::move(*Loaded);
            }
        }
    }
    if (OverrideIndent.has_value())
    {
        BaseConfig.IndentWidth = *OverrideIndent;
    }
    if (OverrideMaxWidth.has_value())
    {
        BaseConfig.MaxLineWidth = *OverrideMaxWidth;
    }
    if (OverrideBrace.has_value())
    {
        BaseConfig.Braces = *OverrideBrace;
    }

    const fmtlib::SourceFormatter Formatter(BaseConfig);

    if (ReadStdin)
    {
        std::string Text((std::istreambuf_iterator<char>(std::cin)), std::istreambuf_iterator<char>());
        auto Added = Sources.tryAddSource("<stdin>", Text);
        if (!Added)
        {
            DiagEngine.report<ink::core::DiagnosticKind::DriverSourceReadFailed>({}, "<stdin>", Added.error().Message);
            auto Diags = Collector.takeDiagnostics();
            emitDiagnostics(ErrLog, Sources, Diags, ErrorStyle, Color);
            return ToolExitCode::InvocationFailed;
        }
        std::optional<ink::core::SourceRange> Restrict;
        if (LineRange.has_value())
        {
            const auto Buf = Sources.findSource(*Added);
            Restrict = lineRangeToByteRange(*Buf, LineRange->first, LineRange->second);
        }
        const auto Res = Formatter.formatSource(Sources, DiagEngine, *Added, Restrict);
        auto Diags = Collector.takeDiagnostics();
        if (!Res.Succeeded)
        {
            emitDiagnostics(ErrLog, Sources, Diags, ErrorStyle, Color);
            return ToolExitCode::CheckFailed;
        }
        if (CheckOnly && Res.Changed)
        {
            DiagEngine.report<ink::core::DiagnosticKind::ToolFormatCheckDiff>(*Added, {}, "<stdin>");
            Diags = Collector.takeDiagnostics();
            emitDiagnostics(ErrLog, Sources, Diags, ErrorStyle, Color);
            return ToolExitCode::CheckFailed;
        }
        if (PrintDiff)
        {
            if (Res.Changed)
            {
                OutLog.info("{}", fmtlib::SourceFormatter::buildUnifiedDiff("<stdin>", Text, Res.FormattedUtf8));
            }
        }
        else
        {
            // Output exact formatted text without injecting an extra trailing newline beyond FormattedUtf8.
            std::string OutText = Res.FormattedUtf8;
            if (!OutText.empty() && OutText.back() == '\n')
            {
                OutText.pop_back();
            }
            OutLog.info("{}", OutText);
        }
        emitDiagnostics(ErrLog, Sources, Diags, ErrorStyle, Color);
        return ToolExitCode::Success;
    }

    if (InputPaths.empty())
    {
        DiagEngine.report<ink::core::DiagnosticKind::DriverMissingInput>({}, ToolName, "no input files or directories specified (use --stdin for standard input)");
        auto Diags = Collector.takeDiagnostics();
        emitDiagnostics(ErrLog, Sources, Diags, ErrorStyle, Color);
        return ToolExitCode::InvocationFailed;
    }

    // Expand directories recursively to deterministic sorted .ink files.
    std::vector<fs::path> Files;
    for (const std::string& Raw : InputPaths)
    {
        auto PathOpt = ink::core::pathFromUtf8(Raw);
        if (!PathOpt)
        {
            DiagEngine.report<ink::core::DiagnosticKind::DriverSourceReadFailed>({}, Raw, "invalid UTF-8 path");
            continue;
        }
        std::error_code Ec;
        if (fs::is_directory(*PathOpt, Ec) && !Ec)
        {
            for (const auto& Entry : fs::recursive_directory_iterator(*PathOpt, Ec))
            {
                if (!Ec && Entry.is_regular_file(Ec) && !Ec && Entry.path().extension() == ".ink")
                {
                    Files.push_back(Entry.path());
                }
                Ec.clear();
            }
        }
        else if (fs::is_regular_file(*PathOpt, Ec) && !Ec)
        {
            Files.push_back(*PathOpt);
        }
        else
        {
            DiagEngine.report<ink::core::DiagnosticKind::DriverSourceReadFailed>({}, Raw, "file or directory does not exist");
        }
    }
    std::ranges::sort(Files);

    bool HadInvocationError = !Collector.diagnostics().empty();
    bool HadCheckFailure = false;

    for (const fs::path& File : Files)
    {
        const std::string PathUtf8 = ink::core::pathToUtf8(File).value_or("<invalid>");
        std::ifstream In(File, std::ios::binary);
        if (!In.is_open())
        {
            DiagEngine.report<ink::core::DiagnosticKind::DriverSourceReadFailed>({}, PathUtf8, "unable to open file");
            HadInvocationError = true;
            continue;
        }
        std::string Original((std::istreambuf_iterator<char>(In)), std::istreambuf_iterator<char>());
        In.close();

        auto Added = Sources.tryAddSource(PathUtf8, Original);
        if (!Added)
        {
            DiagEngine.report<ink::core::DiagnosticKind::DriverSourceReadFailed>({}, PathUtf8, Added.error().Message);
            HadInvocationError = true;
            continue;
        }
        std::optional<ink::core::SourceRange> Restrict;
        if (LineRange.has_value())
        {
            const auto Buf = Sources.findSource(*Added);
            Restrict = lineRangeToByteRange(*Buf, LineRange->first, LineRange->second);
        }
        const auto Res = Formatter.formatSource(Sources, DiagEngine, *Added, Restrict);
        if (!Res.Succeeded)
        {
            HadCheckFailure = true;
            continue;
        }
        if (Res.Changed)
        {
            if (CheckOnly)
            {
                DiagEngine.report<ink::core::DiagnosticKind::ToolFormatCheckDiff>(*Added, {}, PathUtf8);
                HadCheckFailure = true;
            }
            else if (PrintDiff)
            {
                std::string Diff = fmtlib::SourceFormatter::buildUnifiedDiff(PathUtf8, Original, Res.FormattedUtf8);
                if (!Diff.empty() && Diff.back() == '\n')
                {
                    Diff.pop_back();
                }
                OutLog.info("{}", Diff);
            }
            else
            {
                std::ofstream Out(File, std::ios::binary | std::ios::trunc);
                if (!Out.is_open())
                {
                    DiagEngine.report<ink::core::DiagnosticKind::DriverArtifactWriteFailed>({}, PathUtf8, "unable to write formatted file");
                    HadInvocationError = true;
                    continue;
                }
                Out.write(Res.FormattedUtf8.data(), static_cast<std::streamsize>(Res.FormattedUtf8.size()));
            }
        }
    }

    auto AllDiags = Collector.takeDiagnostics();
    emitDiagnostics(ErrLog, Sources, AllDiags, ErrorStyle, Color);
    if (HadInvocationError)
    {
        return ToolExitCode::InvocationFailed;
    }
    if (HadCheckFailure)
    {
        return ToolExitCode::CheckFailed;
    }
    return ToolExitCode::Success;
}
