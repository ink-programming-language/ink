#include "ink/core/config/config_manager.h"
#include "ink/core/diagnostic/diagnostic_consumer.h"
#include "ink/core/diagnostic/diagnostic_engine.h"
#include "ink/core/diagnostic/structured_diagnostic_formatter.h"
#include "ink/core/diagnostic/tool_exit_code.h"
#include "ink/core/source/source_manager.h"
#include "ink/core/support/macro_utils.h"
#include "ink/core/support/native_path.h"
#include "ink/core/support/symbol_format.h"
#include "ink/toolchain/demangle/symbol_demangler.h"
#include "ink/toolchain/inspect/meta_inspector.h"

#include <spdlog/logger.h>
#include <spdlog/sinks/stdout_sinks.h>

#include <iostream>
#include <memory>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

#if defined(_WIN32)
#include <windows.h>
#include <shellapi.h>
#endif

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

    std::optional<std::vector<std::string>> collectUtf8Arguments([[maybe_unused]] int Argc, [[maybe_unused]] char** Argv)
    {
        std::vector<std::string> Args;
#if defined(_WIN32)
        int WideArgc = 0;
        LPWSTR* WideArgv = CommandLineToArgvW(GetCommandLineW(), &WideArgc);
        INK_RETURN_IF(!WideArgv, std::nullopt);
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

    std::string escapeJson(std::string_view Text)
    {
        std::string Out;
        Out.reserve(Text.size() + 8U);
        for (const char Ch : Text)
        {
            if (Ch == '"')
            {
                Out.append("\\\"");
            }
            else if (Ch == '\\')
            {
                Out.append("\\\\");
            }
            else if (Ch == '\n')
            {
                Out.append("\\n");
            }
            else
            {
                Out.push_back(Ch);
            }
        }
        return Out;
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
                return "{\"mangled\": \"" + escapeJson(Input) + "\", \"demangled\": null, \"signature\": null}";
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
            Js << "{\"mangled\": \"" << escapeJson(Input) << "\", \"demangled\": \"" << escapeJson(Display) << "\", \"kind\": \"" << escapeJson(Parsed->KindTag) << "\", \"resolvedFromMetadata\": " << (Parsed->ResolvedFromMetadata ? "true" : "false") << ", \"signature\": ";
            if (Sig.has_value())
            {
                Js << "\"" << escapeJson(*Sig) << "\"";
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

    std::string helpText()
    {
        return "Usage: ink-demangle [OPTIONS] [SYMBOLS...]\n"
               "Options:\n"
               "  --no-types                  Hide recovered parameter and return type suffixes\n"
               "  --strip-hash                Hide trailing hash suffixes on unresolved compact symbols\n"
               "  --strip-leading-underscore  Strip a single leading '_' platform prefix\n"
               "  --with-meta <PATH.inkmeta>  Load metadata to expand compact names and signatures (repeatable)\n"
               "  --format <text|json>        Output format (default: text)\n"
               "  -h, --help                  Show this help message\n"
               "  -V, --version               Show tool version\n";
    }
} // namespace

int main(int Argc, char** Argv)
{
    using namespace ink::core;
    using namespace ink::toolchain::demangle;
    using namespace ink::toolchain::inspect;

    auto StdoutLog = createRawStreamLogger("ink_demangle_stdout", false);
    auto StderrLog = createRawStreamLogger("ink_demangle_stderr", true);

    SourceManager Sources;
    CollectingDiagnosticConsumer Collector;
    DiagnosticEngine Diagnostics(Sources);
    ScopedDiagnosticConsumer Subscription(Diagnostics, Collector);

    int ExitCode = ToolExitCode::Success;
    const auto FullArgs = collectUtf8Arguments(Argc, Argv);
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
        bool ShowHelp = false;
        bool ShowVersion = false;
        std::vector<std::string> MetaPaths;
        std::vector<std::string> Symbols;
        bool PositionalOnly = false;

        bool ArgOk = true;
        for (std::size_t I = 1U; I < FullArgs->size() && ArgOk; ++I)
        {
            const std::string_view Arg = (*FullArgs)[I];
            if (!PositionalOnly && Arg == "--")
            {
                PositionalOnly = true;
                continue;
            }
            if (!PositionalOnly && Arg.starts_with('-'))
            {
                if (Arg == "-h" || Arg == "--help")
                {
                    ShowHelp = true;
                }
                else if (Arg == "-V" || Arg == "--version")
                {
                    ShowVersion = true;
                }
                else if (Arg == "--no-types")
                {
                    IncludeTypes = false;
                }
                else if (Arg == "--strip-hash")
                {
                    StripHash = true;
                }
                else if (Arg == "--strip-leading-underscore")
                {
                    Opts.StripLeadingUnderscore = true;
                }
                else if (Arg == "--with-meta" || Arg.starts_with("--with-meta="))
                {
                    if (const std::size_t Eq = Arg.find('='); Eq != std::string_view::npos)
                    {
                        MetaPaths.emplace_back(Arg.substr(Eq + 1U));
                    }
                    else if (I + 1U < FullArgs->size())
                    {
                        MetaPaths.push_back((*FullArgs)[++I]);
                    }
                    else
                    {
                        Diagnostics.report<DiagnosticKind::DriverInvalidArgument>({}, "--with-meta", "option requires a value");
                        ArgOk = false;
                    }
                }
                else if (Arg == "--format" || Arg.starts_with("--format="))
                {
                    std::string_view Val;
                    if (const std::size_t Eq = Arg.find('='); Eq != std::string_view::npos)
                    {
                        Val = Arg.substr(Eq + 1U);
                    }
                    else if (I + 1U < FullArgs->size())
                    {
                        Val = (*FullArgs)[++I];
                    }
                    else
                    {
                        Diagnostics.report<DiagnosticKind::DriverInvalidArgument>({}, "--format", "option requires a value");
                        ArgOk = false;
                        break;
                    }
                    if (Val == "json")
                    {
                        JsonOut = true;
                    }
                    else if (Val == "text")
                    {
                        JsonOut = false;
                    }
                    else
                    {
                        Diagnostics.report<DiagnosticKind::DriverInvalidArgument>({}, "--format", "expected 'text' or 'json'");
                        ArgOk = false;
                    }
                }
                else
                {
                    Diagnostics.report<DiagnosticKind::DriverInvalidArgument>({}, std::string(Arg), "unknown option");
                    ArgOk = false;
                }
            }
            else
            {
                Symbols.emplace_back(Arg);
            }
        }

        if (!ArgOk)
        {
            ExitCode = ToolExitCode::InvocationFailed;
        }
        else if (ShowHelp)
        {
            writeRecord(*StdoutLog, spdlog::level::info, helpText());
        }
        else if (ShowVersion)
        {
            writeRecord(*StdoutLog, spdlog::level::info, std::string(ToolName) + " " + std::string(ConfigManager::defaultValue<ConfigKind::InkVersion>()));
        }
        else
        {
            std::unique_ptr<InkMetaSymbolLookup> Lookup;
            if (!MetaPaths.empty())
            {
                auto Built = buildDetailedSymbolLookup(MetaPaths);
                if (!Built)
                {
                    const auto& Err = Built.error();
                    if (Err.Kind == ink::inkmeta::MetaErrorKind::Io)
                    {
                        Diagnostics.report<DiagnosticKind::DriverSourceReadFailed>({}, Err.ArtifactPath, Err.Message);
                        ExitCode = ToolExitCode::InvocationFailed;
                    }
                    else if (Err.Kind == ink::inkmeta::MetaErrorKind::InvalidRecordPayload)
                    {
                        Diagnostics.report<DiagnosticKind::InkMetaInvalidRecordPayload>({}, Err.ArtifactPath, Err.Message);
                        ExitCode = ToolExitCode::CheckFailed;
                    }
                    else if (Err.Kind == ink::inkmeta::MetaErrorKind::IncompatibleDependency)
                    {
                        Diagnostics.report<DiagnosticKind::InkMetaIncompatibleDependency>({}, Err.ArtifactPath, Err.Message);
                        ExitCode = ToolExitCode::CheckFailed;
                    }
                    else
                    {
                        Diagnostics.report<DiagnosticKind::InkMetaContainerCorrupted>({}, Err.ArtifactPath, Err.Message);
                        ExitCode = ToolExitCode::CheckFailed;
                    }
                }
                else
                {
                    Lookup = std::move(*Built);
                }
            }

            if (ExitCode == ToolExitCode::Success)
            {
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
                            writeRecord(*StdoutLog, spdlog::level::info, demangleSingle(Line, Lookup.get(), Opts, IncludeTypes, StripHash, true));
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

    StructuredDiagnosticFormatter Formatter(Sources, DiagnosticOutputStyle::Human, false);
    for (const auto& Entry : Collector.diagnostics())
    {
        writeRecord(*StderrLog, spdlog::level::err, Formatter.formatDiagnostic(Entry));
    }
    return ExitCode;
}
