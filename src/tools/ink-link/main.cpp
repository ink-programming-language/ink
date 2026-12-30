#include "ink/toolchain/cli/arguments.h"
#include "ink/core/config/config_manager.h"
#include "ink/core/diagnostic/diagnostic_consumer.h"
#include "ink/core/diagnostic/diagnostic_engine.h"
#include "ink/core/diagnostic/structured_diagnostic_formatter.h"
#include "ink/core/diagnostic/tool_exit_code.h"
#include "ink/core/source/source_manager.h"
#include "ink/core/support/macro_utils.h"
#include "ink/core/support/native_path.h"
#include "ink/core/support/version.h"
#include "ink/toolchain/driver/program_linker.h"

#include <spdlog/logger.h>
#include <spdlog/sinks/ostream_sink.h>
#include <spdlog/sinks/stdout_sinks.h>

#include <filesystem>
#include <fstream>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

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
    bool SuppressSarif = false;

    const auto FullArgs = ink::toolchain::cli::collectUtf8Arguments(Argc, Argv);
    if (!FullArgs || FullArgs->empty())
    {
        Diagnostics.report<DiagnosticKind::DriverInvalidArgument>({}, ToolName, "unable to decode command line");
        ExitCode = ToolExitCode::InvocationFailed;
    }
    else
    {
        const auto ExePath = ink::toolchain::cli::resolveExecutablePath(FullArgs->front());
        const std::vector<std::string_view> CliArgs(FullArgs->begin() + 1, FullArgs->end());
        auto Parsed = ProgramLinker::parseArguments(CliArgs, ExePath, &Style, &Color);
        if (!Parsed)
        {
            Diagnostics.report(std::move(Parsed.error()));
            ExitCode = ToolExitCode::InvocationFailed;
        }
        else if (Parsed->ShowHelp)
        {
            SuppressSarif = true;
            StdoutText = ProgramLinker::buildHelpText();
        }
        else if (Parsed->ShowVersion)
        {
            SuppressSarif = true;
            StdoutText = std::string(ToolName) + " " + DefaultInkVersion.toString() + "\n";
        }
        else
        {
            std::ofstream TraceFile;
            std::shared_ptr<spdlog::logger> TraceLog;
            if (Parsed->Verbose && Parsed->LogFile.has_value())
            {
                TraceFile.open(validatedPath(*Parsed->LogFile), std::ios::app | std::ios::binary);
                if (!TraceFile)
                {
                    Diagnostics.report(ink::toolchain::cli::invalidOption("--log-file", "could not open log file"));
                    ExitCode = ToolExitCode::InvocationFailed;
                }
                else
                {
                    auto FileSink = std::make_shared<spdlog::sinks::ostream_sink_mt>(TraceFile);
                    TraceLog = std::make_shared<spdlog::logger>("ink_link_trace", FileSink);
                    TraceLog->set_pattern("%v");
                }
            }
            if (ExitCode == ToolExitCode::Success)
            {
                if (Parsed->Verbose)
                {
                    auto& VerboseLog = TraceLog != nullptr ? *TraceLog : *StderrLog;
                    VerboseLog.info("ink-link: linking {} package(s) -> {}", Parsed->ParticipatingPackages.size(), Parsed->OutputPath);
                }
                ProgramLinker Linker(Diagnostics);
                auto Linked = Linker.linkProgram(*Parsed);
                if (!Linked)
                {
                    ExitCode = classifyDiagnosticExitCode(Linked.error());
                    Diagnostics.report(std::move(Linked.error()));
                }
                else if (Linked->Status == LinkStatus::Cancelled)
                {
                    ExitCode = ToolExitCode::Cancelled;
                }
            }
        }
    }

    if (!StdoutText.empty())
    {
        writeRecord(*StdoutLog, spdlog::level::info, std::move(StdoutText));
    }
    StructuredDiagnosticFormatter Formatter(Sources, Style, ink::toolchain::cli::useColor(Style, Color));
    for (auto& Line : Formatter.formatBatch(Collector.diagnostics(), ToolName, DefaultInkVersion.toString(), ExitCode == ToolExitCode::Cancelled, SuppressSarif))
    {
        StderrLog->error("{}", Line);
    }
    StdoutLog->flush();
    StderrLog->flush();
    return ExitCode;
}
