#include "ink/core/diagnostic/diagnostic_consumer.h"
#include "ink/core/diagnostic/diagnostic_engine.h"
#include "ink/core/diagnostic/structured_diagnostic_formatter.h"
#include "ink/core/diagnostic/tool_exit_code.h"
#include "ink/core/source/source_manager.h"
#include "ink/core/support/json_string.h"
#include "ink/core/support/macro_utils.h"
#include "ink/core/support/native_path.h"
#include "ink/core/support/symbol_format.h"
#include "ink/core/support/version.h"
#include "ink/inkmeta/package_metadata_store.h"
#include "ink/toolchain/cli/arguments.h"
#include "ink/toolchain/cli/option_parser.h"
#include "ink/toolchain/demangle/symbol_demangler.h"
#include "ink/toolchain/inspect/meta_inspector.h"

#include <spdlog/logger.h>
#include <spdlog/sinks/ostream_sink.h>
#include <spdlog/sinks/stdout_sinks.h>

#include <algorithm>
#include <fstream>
#include <iostream>
#include <memory>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

namespace
{
    constexpr char ToolName[] = "ink-demangle";

    std::shared_ptr<spdlog::logger> createRawStreamLogger(const std::string& Name, bool IsStderr)
    {
        std::shared_ptr<spdlog::sinks::sink> Sink = IsStderr ? std::static_pointer_cast<spdlog::sinks::sink>(std::make_shared<spdlog::sinks::stderr_sink_mt>()) : std::static_pointer_cast<spdlog::sinks::sink>(std::make_shared<spdlog::sinks::stdout_sink_mt>());
        auto Logger = std::make_shared<spdlog::logger>(Name, std::move(Sink));
        Logger->set_pattern("%v");
        Logger->set_level(spdlog::level::trace);
        return Logger;
    }

    void writeRecord(spdlog::logger& Log, spdlog::level::level_enum Level, std::string Text)
    {
        if (Text.ends_with('\n'))
        {
            Text.pop_back();
        }
        Log.log(Level, "{}", Text);
    }

    std::string_view stripPlatformUnderscore(std::string_view Name, bool Strip) noexcept
    {
        if (Strip && Name.starts_with('_') && Name.substr(1U).starts_with(ink::core::symbol::Prefix))
        {
            Name.remove_prefix(1U);
        }
        return Name;
    }

    bool isSymbolChar(char Ch) noexcept
    {
        return (Ch >= 'a' && Ch <= 'z') || (Ch >= 'A' && Ch <= 'Z') || (Ch >= '0' && Ch <= '9') || Ch == '_';
    }

    std::string demangleSingle(std::string_view Input, const ink::toolchain::inspect::InkMetaSymbolLookup* Lookup, const ink::toolchain::demangle::DemangleFormatOptions& Opts, bool IncludeTypes, bool StripHash, bool JsonOut)
    {
        using namespace ink::toolchain::demangle;
        const auto Parsed = SymbolDemangler::parse(Input, Lookup, Opts);
        if (!Parsed)
        {
            if (JsonOut)
            {
                return "{\"mangled\": \"" + ink::core::escapeJsonContent(Input) + "\", \"demangled\": null, \"signature\": null}";
            }
            return std::string(Input);
        }
        std::string Display = Parsed->Formatted;
        if (StripHash && Parsed->IsHashed && !Parsed->ResolvedFromMetadata)
        {
            Display = std::string(ink::core::symbol::describe(Parsed->Kind).Label) + "<hashed " + Parsed->KindTag + ">";
        }
        std::optional<std::string> Sig;
        if (Lookup != nullptr && IncludeTypes)
        {
            const std::string_view Stripped = stripPlatformUnderscore(Input, Opts.StripLeadingUnderscore);
            Sig = Lookup->lookupSignature(Stripped);
        }
        if (JsonOut)
        {
            std::ostringstream Js;
            Js << "{\"mangled\": \"" << ink::core::escapeJsonContent(Input) << "\", \"demangled\": \"" << ink::core::escapeJsonContent(Display) << "\", \"kind\": \"" << ink::core::escapeJsonContent(Parsed->KindTag) << "\", \"resolvedFromMetadata\": " << (Parsed->ResolvedFromMetadata ? "true" : "false") << ", \"signature\": ";
            if (Sig.has_value())
            {
                Js << "\"" << ink::core::escapeJsonContent(*Sig) << "\"";
            }
            else
            {
                Js << "null";
            }
            Js << "}";
            return std::move(Js).str();
        }
        if (Sig.has_value())
        {
            Display.append(*Sig);
        }
        return Display;
    }

    std::string demangleLineWithMeta(std::string_view Line, const ink::toolchain::inspect::InkMetaSymbolLookup* Lookup, const ink::toolchain::demangle::DemangleFormatOptions& Opts, bool IncludeTypes, bool StripHash)
    {
        std::string Out;
        Out.reserve(Line.size());
        std::size_t I = 0U;
        while (I < Line.size())
        {
            if (isSymbolChar(Line[I]))
            {
                std::size_t End = I + 1U;
                while (End < Line.size() && isSymbolChar(Line[End]))
                {
                    ++End;
                }
                const std::string_view Tok = Line.substr(I, End - I);
                Out.append(demangleSingle(Tok, Lookup, Opts, IncludeTypes, StripHash, false));
                I = End;
            }
            else
            {
                Out.push_back(Line[I]);
                ++I;
            }
        }
        return Out;
    }
} // namespace

int main(int Argc, char** Argv)
{
    using namespace ink::core;
    using namespace ink::toolchain::demangle;
    using namespace ink::toolchain::inspect;
    namespace cli = ink::toolchain::cli;

    auto StdoutLog = createRawStreamLogger("ink_demangle_stdout", false);
    auto StderrLog = createRawStreamLogger("ink_demangle_stderr", true);

    SourceManager Sources;
    CollectingDiagnosticConsumer Collector;
    DiagnosticEngine Diagnostics(Sources);
    ScopedDiagnosticConsumer Subscription(Diagnostics, Collector);

    cli::CommonOptions Common;
    int ExitCode = ToolExitCode::Success;
    const auto FullArgs = cli::collectUtf8Arguments(Argc, Argv);
    if (!FullArgs || FullArgs->empty())
    {
        Diagnostics.report<DiagnosticKind::DriverInvalidArgument>({}, ToolName, "unable to decode command line");
        ExitCode = ToolExitCode::InvocationFailed;
    }
    else
    {
        DemangleFormatOptions Opts;
        Opts.StripLeadingUnderscore = false;
        bool IncludeTypes = true;
        bool StripHash = false;
        bool JsonOut = false;
        std::vector<std::string> MetaPaths;

        static constexpr cli::Choice<bool> Formats[] = {
            {"text", false},
            {"json", true},
        };

        cli::OptionParser Parser("Usage: ink-demangle [OPTIONS] [SYMBOLS...]");
        cli::registerCommonOptions(Parser, Common);
        Parser.flag("--no-types", [&IncludeTypes]() -> std::expected<void, Diagnostic>
                    {
                        IncludeTypes = false;
                        return {};
                    },
                    "Hide recovered parameter and return type suffixes");
        Parser.flag("--strip-hash", StripHash, "Hide trailing hash suffixes on unresolved compact symbols");
        Parser.flag("--strip-leading-underscore", Opts.StripLeadingUnderscore, "Strip a single leading '_' platform prefix");
        Parser.repeatableString("--with-meta", "<PATH.inkmeta>", MetaPaths, "Load metadata to expand compact names and signatures");
        Parser.choice("--format", "<text|json>", Formats, JsonOut, "Output format");

        const auto CliArgs = std::span<const std::string>(*FullArgs).subspan(1U);
        cli::prescanDiagnosticFormat(CliArgs, Common.ErrorStyle, Common.Color);
        auto Parsed = Parser.parse(CliArgs, cli::OptionParseOptions{.CaptureDoubleDashTail = false});
        bool ArgOk = Parsed.has_value();
        if (!Parsed)
        {
            Diagnostics.report(std::move(Parsed.error()));
        }
        if (auto Valid = Common.validate(); ArgOk && !Valid)
        {
            Diagnostics.report(std::move(Valid.error()));
            ArgOk = false;
        }

        if (!ArgOk)
        {
            ExitCode = ToolExitCode::InvocationFailed;
        }
        else if (Common.ShowHelp)
        {
            writeRecord(*StdoutLog, spdlog::level::info, Parser.helpText());
        }
        else if (Common.ShowVersion)
        {
            writeRecord(*StdoutLog, spdlog::level::info, std::string(ToolName) + " " + DefaultInkVersion.toString());
        }
        else
        {
            std::ofstream TraceFile;
            std::shared_ptr<spdlog::logger> TraceLog;
            if (Common.Verbose && Common.LogFile.has_value())
            {
                TraceFile.open(validatedPath(*Common.LogFile), std::ios::app | std::ios::binary);
                if (!TraceFile)
                {
                    Diagnostics.report(cli::invalidOption("--log-file", "could not open log file"));
                    ExitCode = ToolExitCode::InvocationFailed;
                }
                else
                {
                    auto FileSink = std::make_shared<spdlog::sinks::ostream_sink_mt>(TraceFile);
                    TraceLog = std::make_shared<spdlog::logger>("ink_demangle_trace", FileSink);
                    TraceLog->set_pattern("%v");
                }
            }
            if (ExitCode == ToolExitCode::Success && Common.Verbose)
            {
                auto& VerboseLog = TraceLog != nullptr ? *TraceLog : *StderrLog;
                VerboseLog.info("ink-demangle: symbols={} metadata={}", Parsed->Positionals.size(), MetaPaths.size());
            }
            std::unique_ptr<InkMetaSymbolLookup> Lookup;
            if (ExitCode == ToolExitCode::Success && !MetaPaths.empty())
            {
                auto Built = buildDetailedSymbolLookup(MetaPaths);
                if (!Built)
                {
                    auto Diag = ink::inkmeta::metaErrorToDiagnostic(Built.error());
                    ExitCode = classifyDiagnosticExitCode(Diag);
                    Diagnostics.report(std::move(Diag));
                }
                else
                {
                    Lookup = std::move(*Built);
                }
            }

            if (ExitCode == ToolExitCode::Success)
            {
                const auto& Symbols = Parsed->Positionals;
                if (!Symbols.empty())
                {
                    if (JsonOut)
                    {
                        std::ostringstream Js;
                        Js << "[";
                        for (std::size_t I = 0U; I < Symbols.size(); ++I)
                        {
                            if (I > 0U)
                            {
                                Js << ",";
                            }
                            Js << demangleSingle(Symbols[I], Lookup.get(), Opts, IncludeTypes, StripHash, true);
                        }
                        Js << "]";
                        writeRecord(*StdoutLog, spdlog::level::info, std::move(Js).str());
                    }
                    else
                    {
                        for (const auto& Sym : Symbols)
                        {
                            writeRecord(*StdoutLog, spdlog::level::info, demangleSingle(Sym, Lookup.get(), Opts, IncludeTypes, StripHash, false));
                        }
                    }
                }
                else
                {
                    std::string Line;
                    while (std::getline(std::cin, Line))
                    {
                        if (!Line.empty() && Line.back() == '\r')
                        {
                            Line.pop_back();
                        }
                        if (JsonOut)
                        {
                            // Scan for embedded _INKv2_ symbols when stdin line contains surrounding text; otherwise demangle whole line.
                            const bool IsSingleSym = !Line.empty() && std::all_of(Line.begin(), Line.end(), [](char Ch)
                                                                                  {
                                                                                      return isSymbolChar(Ch);
                                                                                  });
                            if (IsSingleSym)
                            {
                                writeRecord(*StdoutLog, spdlog::level::info, demangleSingle(Line, Lookup.get(), Opts, IncludeTypes, StripHash, true));
                            }
                            else
                            {
                                bool EmittedAny = false;
                                std::size_t I = 0U;
                                while (I < Line.size())
                                {
                                    if (isSymbolChar(Line[I]))
                                    {
                                        std::size_t End = I + 1U;
                                        while (End < Line.size() && isSymbolChar(Line[End]))
                                        {
                                            ++End;
                                        }
                                        const std::string_view Tok = std::string_view(Line).substr(I, End - I);
                                        if (SymbolDemangler::parse(Tok, Lookup.get(), Opts).has_value())
                                        {
                                            writeRecord(*StdoutLog, spdlog::level::info, demangleSingle(Tok, Lookup.get(), Opts, IncludeTypes, StripHash, true));
                                            EmittedAny = true;
                                        }
                                        I = End;
                                    }
                                    else
                                    {
                                        ++I;
                                    }
                                }
                                if (!EmittedAny)
                                {
                                    writeRecord(*StdoutLog, spdlog::level::info, demangleSingle(Line, Lookup.get(), Opts, IncludeTypes, StripHash, true));
                                }
                            }
                        }
                        else
                        {
                            writeRecord(*StdoutLog, spdlog::level::info, demangleLineWithMeta(Line, Lookup.get(), Opts, IncludeTypes, StripHash));
                        }
                    }
                }
            }
        }
    }

    StructuredDiagnosticFormatter Formatter(Sources, Common.ErrorStyle, cli::useColor(Common.ErrorStyle, Common.Color));
    for (const auto& Line : Formatter.formatBatch(Collector.diagnostics(), ToolName, DefaultInkVersion.toString(), false, Common.ShowHelp || Common.ShowVersion))
    {
        StderrLog->error("{}", Line);
    }
    return ExitCode;
}
