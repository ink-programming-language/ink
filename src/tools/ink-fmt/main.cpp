#include "ink/core/config/config_manager.h"
#include "ink/core/diagnostic/diagnostic_builder.h"
#include "ink/core/diagnostic/diagnostic_consumer.h"
#include "ink/core/diagnostic/diagnostic_engine.h"
#include "ink/core/diagnostic/structured_diagnostic_formatter.h"
#include "ink/core/diagnostic/tool_exit_code.h"
#include "ink/core/source/source_manager.h"
#include "ink/core/support/file_io.h"
#include "ink/core/support/file_update.h"
#include "ink/core/support/native_path.h"
#include "ink/core/support/version.h"
#include "ink/toolchain/cli/arguments.h"
#include "ink/toolchain/cli/option_parser.h"
#include "ink/toolchain/fmt/source_formatter.h"

#include <spdlog/logger.h>
#include <spdlog/pattern_formatter.h>
#include <spdlog/sinks/ostream_sink.h>
#include <spdlog/sinks/stdout_sinks.h>

#include <algorithm>
#include <charconv>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace
{
    namespace fs = std::filesystem;
    namespace cli = ink::toolchain::cli;
    namespace fmtlib = ink::toolchain::fmt;
    using ink::core::ToolExitCode;

    constexpr char ToolName[] = "ink-fmt";

    void emitDiagnostics(spdlog::logger& ErrLog, const ink::core::SourceManager& Sources, std::span<const ink::core::Diagnostic> Entries, ink::core::DiagnosticOutputStyle Style, ink::core::ColorPolicy Color, bool SuppressSarif = false)
    {
        const ink::core::StructuredDiagnosticFormatter Formatter(Sources, Style, cli::useColor(Style, Color));
        for (const auto& Line : Formatter.formatBatch(Entries, ToolName, ink::core::DefaultInkVersion.toString(), false, SuppressSarif))
        {
            ErrLog.info("{}", Line);
        }
    }

    bool globMatches(std::string_view Pattern, std::string_view Text) noexcept
    {
        std::size_t P = 0U;
        std::size_t T = 0U;
        std::size_t StarP = std::string_view::npos;
        std::size_t StarT = 0U;
        while (T < Text.size())
        {
            if (P < Pattern.size() && (Pattern[P] == '?' || Pattern[P] == Text[T]))
            {
                ++P;
                ++T;
            }
            else if (P < Pattern.size() && Pattern[P] == '*')
            {
                while (P < Pattern.size() && Pattern[P] == '*')
                {
                    ++P;
                }
                StarP = P;
                StarT = T;
            }
            else if (StarP != std::string_view::npos)
            {
                P = StarP;
                T = ++StarT;
            }
            else
            {
                return false;
            }
        }
        while (P < Pattern.size() && Pattern[P] == '*')
        {
            ++P;
        }
        return P == Pattern.size();
    }

    bool isExcludedByGlobs(std::string_view NormalizedPath, std::span<const std::string> Globs) noexcept
    {
        for (const std::string& Pat : Globs)
        {
            if (Pat.empty())
            {
                continue;
            }
            if (globMatches(Pat, NormalizedPath))
            {
                return true;
            }
            const std::size_t Slash = NormalizedPath.rfind('/');
            const std::string_view Base = Slash == std::string_view::npos ? NormalizedPath : NormalizedPath.substr(Slash + 1U);
            if (Pat.find('/') == std::string::npos && globMatches(Pat, Base))
            {
                return true;
            }
        }
        return false;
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
    spdlog::logger RawOutLog("ink_fmt_raw_stdout", StdoutSink);
    spdlog::logger ErrLog("ink_fmt_stderr", StderrSink);
    OutLog.set_pattern("%v");
    RawOutLog.set_formatter(std::make_unique<spdlog::pattern_formatter>("%v", spdlog::pattern_time_type::local, ""));
    ErrLog.set_pattern("%v");
    OutLog.set_level(spdlog::level::info);
    RawOutLog.set_level(spdlog::level::info);
    ErrLog.set_level(spdlog::level::info);

    const auto ArgsOpt = cli::collectUtf8Arguments(Argc, Argv);
    if (!ArgsOpt)
    {
        ErrLog.info("error: failed to decode command-line arguments");
        return ToolExitCode::InvocationFailed;
    }
    const auto& Args = *ArgsOpt;

    bool CheckOnly = false;
    bool PrintDiff = false;
    bool ReadStdin = false;
    cli::CommonOptions Common;
    std::optional<std::string> ConfigPath;
    std::optional<std::pair<std::size_t, std::size_t>> LineRange;
    std::optional<std::uint32_t> OverrideIndent;
    std::optional<std::uint32_t> OverrideMaxWidth;
    std::optional<fmtlib::BraceStyle> OverrideBrace;

    ink::core::SourceManager Sources;
    ink::core::CollectingDiagnosticConsumer Collector;
    ink::core::DiagnosticEngine DiagEngine(Sources);
    ink::core::ScopedDiagnosticConsumer Sub(DiagEngine, Collector);

    cli::OptionParser Parser("Usage: ink-fmt [OPTIONS] [FILES_OR_DIRS...]");
    cli::registerCommonOptions(Parser, Common);
    Parser.flag(cli::FmtCliOptionNames::Check, CheckOnly, "Check formatting without modifying files (INK-L0001 on diff)");
    Parser.flag(cli::FmtCliOptionNames::Diff, PrintDiff, "Print unified diff to stdout without modifying files");
    Parser.flag(cli::FmtCliOptionNames::Stdin, ReadStdin, "Read source from stdin and write formatted output to stdout");
    Parser.optionalString(cli::FmtCliOptionNames::Config, "<PATH>", ConfigPath, "Load explicit .inkfmt.toml configuration file");
    Parser.value(cli::FmtCliOptionNames::Range, "<START_LINE:END_LINE>", [&LineRange](std::string_view V) -> std::expected<void, ink::core::Diagnostic>
                 {
                     const auto Colon = V.find(':');
                     std::size_t S = 0U;
                     std::size_t E = 0U;
                     bool Ok = false;
                     if (Colon != std::string_view::npos)
                     {
                         const auto SPart = V.substr(0U, Colon);
                         const auto EPart = V.substr(Colon + 1U);
                         const auto R1 = std::from_chars(SPart.data(), SPart.data() + SPart.size(), S);
                         const auto R2 = std::from_chars(EPart.data(), EPart.data() + EPart.size(), E);
                         Ok = (R1.ec == std::errc{} && R1.ptr == SPart.data() + SPart.size() && R2.ec == std::errc{} && R2.ptr == EPart.data() + EPart.size() && S >= 1U && E >= S);
                     }
                     if (!Ok)
                     {
                         return std::unexpected(cli::invalidOption("--range", "expected START_LINE:END_LINE"));
                     }
                     LineRange = {S, E};
                     return {};
                 },
                 "Format only the inclusive 1-based line range");
    Parser.optionalUint32(cli::FmtCliOptionNames::IndentWidth, "<N>", OverrideIndent, "Override indent width", 1U, 16U);
    Parser.optionalUint32(cli::FmtCliOptionNames::MaxWidth, "<N>", OverrideMaxWidth, "Override max line width", 20U);
    Parser.value(cli::FmtCliOptionNames::BraceStyle, "<same-line|allman>", [&OverrideBrace](std::string_view V) -> std::expected<void, ink::core::Diagnostic>
                 {
                     const auto Parsed = fmtlib::parseBraceStyle(V);
                     if (!Parsed)
                     {
                         return std::unexpected(cli::invalidOption("--brace-style", "expected 'same-line' or 'allman'"));
                     }
                     OverrideBrace = *Parsed;
                     return {};
                 },
                 "Override brace placement style");

    const auto CliArgs = std::span<const std::string>(Args).subspan(1U);
    cli::prescanDiagnosticFormat(CliArgs, Common.ErrorStyle, Common.Color);
    auto ParseRes = Parser.parse(CliArgs, cli::OptionParseOptions{.CaptureDoubleDashTail = false});
    if (!ParseRes)
    {
        DiagEngine.report(std::move(ParseRes.error()));
    }
    else if (auto Valid = Common.validate(); !Valid)
    {
        DiagEngine.report(std::move(Valid.error()));
    }

    auto EarlyDiags = Collector.takeDiagnostics();
    if (!EarlyDiags.empty())
    {
        emitDiagnostics(ErrLog, Sources, EarlyDiags, Common.ErrorStyle, Common.Color);
        return ToolExitCode::InvocationFailed;
    }

    if (Common.ShowHelp)
    {
        OutLog.info("{}", Parser.helpText());
        return ToolExitCode::Success;
    }
    if (Common.ShowVersion)
    {
        OutLog.info("ink-fmt {}", ink::core::DefaultInkVersion.toString());
        return ToolExitCode::Success;
    }

    std::ofstream TraceFile;
    std::shared_ptr<spdlog::logger> TraceLog;
    if (Common.Verbose && Common.LogFile.has_value())
    {
        TraceFile.open(ink::core::validatedPath(*Common.LogFile), std::ios::app | std::ios::binary);
        if (!TraceFile)
        {
            DiagEngine.report(cli::invalidOption("--log-file", "could not open log file"));
            auto Diags = Collector.takeDiagnostics();
            emitDiagnostics(ErrLog, Sources, Diags, Common.ErrorStyle, Common.Color);
            return ToolExitCode::InvocationFailed;
        }
        auto FileSink = std::make_shared<spdlog::sinks::ostream_sink_mt>(TraceFile);
        TraceLog = std::make_shared<spdlog::logger>("ink_fmt_trace", FileSink);
        TraceLog->set_pattern("%v");
    }
    auto& VerboseLog = TraceLog != nullptr ? *TraceLog : ErrLog;

    const auto& InputPaths = ParseRes->Positionals;
    if (Common.Verbose)
    {
        VerboseLog.info("ink-fmt: mode={} inputs={}", ReadStdin ? "stdin" : "files", InputPaths.size());
    }

    auto ApplyCliOverrides = [&](fmtlib::FormatConfig& Cfg)
    {
        if (OverrideIndent.has_value())
        {
            Cfg.IndentWidth = *OverrideIndent;
        }
        if (OverrideMaxWidth.has_value())
        {
            Cfg.MaxLineWidth = *OverrideMaxWidth;
        }
        if (OverrideBrace.has_value())
        {
            Cfg.Braces = *OverrideBrace;
        }
    };

    fmtlib::FormatConfig ExplicitConfig;
    if (ConfigPath.has_value())
    {
        auto Loaded = fmtlib::SourceFormatter::loadConfig(*ConfigPath);
        if (!Loaded)
        {
            std::vector<ink::core::Diagnostic> Diags{std::move(Loaded.error())};
            emitDiagnostics(ErrLog, Sources, Diags, Common.ErrorStyle, Common.Color);
            return ToolExitCode::InvocationFailed;
        }
        ExplicitConfig = std::move(*Loaded);
        ApplyCliOverrides(ExplicitConfig);
    }

    std::unordered_map<std::string, fmtlib::FormatConfig> DiscoveredConfigCache;
    auto ResolveConfigForPath = [&](std::string_view TargetPath) -> std::expected<fmtlib::FormatConfig, ink::core::Diagnostic>
    {
        if (ConfigPath.has_value())
        {
            return ExplicitConfig;
        }
        fmtlib::FormatConfig Cfg;
        if (auto Disc = fmtlib::SourceFormatter::discoverConfigFile(TargetPath); Disc.has_value() && !Disc->empty())
        {
            if (const auto It = DiscoveredConfigCache.find(*Disc); It != DiscoveredConfigCache.end())
            {
                return It->second;
            }
            auto Loaded = fmtlib::SourceFormatter::loadConfig(*Disc);
            if (!Loaded)
            {
                return std::unexpected(std::move(Loaded.error()));
            }
            Cfg = std::move(*Loaded);
            ApplyCliOverrides(Cfg);
            DiscoveredConfigCache.emplace(*Disc, Cfg);
            return Cfg;
        }
        ApplyCliOverrides(Cfg);
        return Cfg;
    };

    if (ReadStdin)
    {
        std::string Text((std::istreambuf_iterator<char>(std::cin)), std::istreambuf_iterator<char>());
        auto Added = Sources.tryAddSource("<stdin>", Text);
        if (!Added)
        {
            DiagEngine.report<ink::core::DiagnosticKind::DriverSourceReadFailed>({}, "<stdin>", Added.error().Message);
            auto Diags = Collector.takeDiagnostics();
            emitDiagnostics(ErrLog, Sources, Diags, Common.ErrorStyle, Common.Color);
            return ToolExitCode::InvocationFailed;
        }
        std::optional<ink::core::SourceRange> Restrict;
        if (LineRange.has_value())
        {
            const auto Buf = Sources.findSource(*Added);
            Restrict = lineRangeToByteRange(*Buf, LineRange->first, LineRange->second);
        }
        fmtlib::FormatConfig StdinCfg;
        if (ConfigPath.has_value())
        {
            StdinCfg = ExplicitConfig;
        }
        else if (auto Cwd = cli::currentDirectory(); Cwd.has_value())
        {
            auto CfgRes = ResolveConfigForPath(*Cwd);
            if (!CfgRes)
            {
                std::vector<ink::core::Diagnostic> Diags{std::move(CfgRes.error())};
                emitDiagnostics(ErrLog, Sources, Diags, Common.ErrorStyle, Common.Color);
                return ToolExitCode::InvocationFailed;
            }
            StdinCfg = std::move(*CfgRes);
        }
        else
        {
            ApplyCliOverrides(StdinCfg);
        }
        const fmtlib::SourceFormatter Formatter(StdinCfg);
        const auto Res = Formatter.formatSource(Sources, DiagEngine, *Added, Restrict);
        auto Diags = Collector.takeDiagnostics();
        if (!Res.Succeeded)
        {
            emitDiagnostics(ErrLog, Sources, Diags, Common.ErrorStyle, Common.Color);
            return ToolExitCode::CheckFailed;
        }
        if (CheckOnly)
        {
            if (Res.Changed)
            {
                DiagEngine.report<ink::core::DiagnosticKind::ToolFormatCheckDiff>(*Added, {}, "<stdin>");
                Diags = Collector.takeDiagnostics();
                emitDiagnostics(ErrLog, Sources, Diags, Common.ErrorStyle, Common.Color);
                return ToolExitCode::CheckFailed;
            }
            emitDiagnostics(ErrLog, Sources, Diags, Common.ErrorStyle, Common.Color);
            return ToolExitCode::Success;
        }
        if (PrintDiff)
        {
            if (Res.Changed)
            {
                const std::string Diff = fmtlib::SourceFormatter::buildUnifiedDiff("<stdin>", Text, Res.FormattedUtf8);
                RawOutLog.info("{}", Diff);
            }
        }
        else
        {
            RawOutLog.info("{}", Res.FormattedUtf8);
        }
        emitDiagnostics(ErrLog, Sources, Diags, Common.ErrorStyle, Common.Color);
        return ToolExitCode::Success;
    }

    if (InputPaths.empty())
    {
        DiagEngine.report<ink::core::DiagnosticKind::DriverMissingInput>({}, ToolName, "no input files or directories specified (use --stdin for standard input)");
        auto Diags = Collector.takeDiagnostics();
        emitDiagnostics(ErrLog, Sources, Diags, Common.ErrorStyle, Common.Color);
        return ToolExitCode::InvocationFailed;
    }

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
            for (fs::recursive_directory_iterator It(*PathOpt, Ec), End; !Ec && It != End; It.increment(Ec))
            {
                if (It->is_regular_file(Ec) && !Ec && It->path().extension() == ".ink")
                {
                    Files.push_back(It->path());
                }
                if (Ec)
                {
                    break;
                }
            }
            if (Ec)
            {
                DiagEngine.report<ink::core::DiagnosticKind::DriverSourceReadFailed>({}, Raw, Ec.message());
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
        auto CfgRes = ResolveConfigForPath(PathUtf8);
        if (!CfgRes)
        {
            DiagEngine.report(std::move(CfgRes.error()));
            HadInvocationError = true;
            continue;
        }
        const std::string NormPath = ink::core::normalizeForwardSlashes(PathUtf8);
        if (isExcludedByGlobs(NormPath, CfgRes->ExcludeGlobs))
        {
            continue;
        }
        const fmtlib::SourceFormatter Formatter(*CfgRes);

        auto OriginalRes = ink::core::readFileText(File);
        if (!OriginalRes)
        {
            DiagEngine.report<ink::core::DiagnosticKind::DriverSourceReadFailed>({}, PathUtf8, "unable to open file");
            HadInvocationError = true;
            continue;
        }
        const std::string& Original = *OriginalRes;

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
                if (auto Saved = ink::core::replaceUnchangedFile(File, Original, Res.FormattedUtf8); !Saved)
                {
                    DiagEngine.report<ink::core::DiagnosticKind::DriverArtifactWriteFailed>({}, PathUtf8, Saved.error().message());
                    HadInvocationError = true;
                }
            }
        }
    }

    auto AllDiags = Collector.takeDiagnostics();
    emitDiagnostics(ErrLog, Sources, AllDiags, Common.ErrorStyle, Common.Color);
    return ink::core::mergeBatchExitCode(AllDiags, false, HadInvocationError || HadCheckFailure);
}
