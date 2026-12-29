#include "ink/core/config/config_manager.h"
#include "ink/core/diagnostic/diagnostic_consumer.h"
#include "ink/core/diagnostic/diagnostic_engine.h"
#include "ink/core/diagnostic/structured_diagnostic_formatter.h"
#include "ink/core/diagnostic/tool_exit_code.h"
#include "ink/core/source/source_manager.h"
#include "ink/core/support/macro_utils.h"
#include "ink/core/support/native_path.h"
#include "ink/toolchain/driver/program_linker.h"

#include <spdlog/logger.h>
#include <spdlog/sinks/stdout_sinks.h>

#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#if defined(_WIN32)
#include <windows.h>
#include <shellapi.h>
#endif

namespace
{
    constexpr char ToolName[] = "ink-link";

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
} // namespace

int main(int Argc, char** Argv)
{
    using namespace ink::core;
    using namespace ink::toolchain::driver;

    auto StdoutLog = createRawStreamLogger("ink_link_stdout", false);
    auto StderrLog = createRawStreamLogger("ink_link_stderr", true);

    SourceManager Sources;
    CollectingDiagnosticConsumer Collector;
    DiagnosticEngine Diagnostics(Sources);
    ScopedDiagnosticConsumer Subscription(Diagnostics, Collector);

    int ExitCode = ToolExitCode::Success;
    std::string StdoutText;
    auto Style = DiagnosticOutputStyle::Human;
    auto Color = ColorPolicy::Auto;

    const auto FullArgs = collectUtf8Arguments(Argc, Argv);
    if (!FullArgs || FullArgs->empty())
    {
        Diagnostics.report<DiagnosticKind::DriverInvalidArgument>({}, ToolName, "unable to decode command line");
        ExitCode = ToolExitCode::InvocationFailed;
    }
    else
    {
        auto ExeParsed = pathFromUtf8(FullArgs->front());
        const std::optional<std::filesystem::path> ExePath = ExeParsed ? std::optional<std::filesystem::path>(*ExeParsed) : std::nullopt;
        std::vector<std::string_view> CliArgs;
        CliArgs.reserve(FullArgs->size() - 1U);
        for (std::size_t I = 1U; I < FullArgs->size(); ++I)
        {
            CliArgs.emplace_back((*FullArgs)[I]);
        }

        auto Parsed = ProgramLinker::parseArguments(CliArgs, ExePath, &Style, &Color);
        if (!Parsed)
        {
            Diagnostics.report(std::move(Parsed.error()));
            ExitCode = ToolExitCode::InvocationFailed;
        }
        else if (Parsed->ShowHelp)
        {
            StdoutText = ProgramLinker::buildHelpText();
        }
        else if (Parsed->ShowVersion)
        {
            StdoutText = std::string(ToolName) + " " + std::string(ConfigManager::defaultValue<ConfigKind::InkVersion>()) + "\n";
        }
        else
        {
            ProgramLinker Linker(Diagnostics);
            auto Linked = Linker.linkProgram(*Parsed);
            if (!Linked)
            {
                const auto Kind = Linked.error().Kind;
                Diagnostics.report(std::move(Linked.error()));
                if (Kind == DiagnosticKind::CodeGenProgramLinkConflict || Kind == DiagnosticKind::DriverEntryPointUnavailable || Kind == DiagnosticKind::InkMetaIncompatibleDependency || Kind == DiagnosticKind::InkMetaContainerCorrupted || Kind == DiagnosticKind::InkMetaInvalidRecordPayload)
                {
                    ExitCode = ToolExitCode::CheckFailed;
                }
                else
                {
                    ExitCode = ToolExitCode::InvocationFailed;
                }
            }
            else if (Linked->Status == LinkStatus::Cancelled)
            {
                ExitCode = ToolExitCode::Cancelled;
            }
        }
    }

    if (!StdoutText.empty())
    {
        writeRecord(*StdoutLog, spdlog::level::info, std::move(StdoutText));
    }
    StructuredDiagnosticFormatter Formatter(Sources, Style, Color == ColorPolicy::Always);
    if (Style == DiagnosticOutputStyle::Sarif210)
    {
        constexpr auto Version = ConfigManager::defaultValue<ConfigKind::InkVersion>();
        writeRecord(*StderrLog, spdlog::level::err, Formatter.formatSarifLog(Collector.diagnostics(), ToolName, Version, ExitCode == ToolExitCode::Cancelled));
    }
    else
    {
        for (const auto& Entry : Collector.diagnostics())
        {
            writeRecord(*StderrLog, spdlog::level::err, Formatter.formatDiagnostic(Entry));
        }
    }
    StdoutLog->flush();
    StderrLog->flush();
    return ExitCode;
}
