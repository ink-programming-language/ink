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
#include "ink/toolchain/driver/compiler_driver.h"

#include <spdlog/logger.h>
#include <spdlog/sinks/ostream_sink.h>
#include <fstream>
#include <spdlog/sinks/stdout_sinks.h>

#include <cstdlib>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace
{
    void writeRecord(spdlog::logger& Log, spdlog::level::level_enum Level, std::string Text)
    {
        // The stream sink adds one native line ending.
        if (Text.ends_with('\n'))
        {
            Text.pop_back();
        }
        Log.log(Level, "{}", Text);
    }

    std::shared_ptr<spdlog::logger> createRawStreamLogger(const std::string& Name, bool IsStderr)
    {
        std::shared_ptr<spdlog::sinks::sink> Sink;
        if (IsStderr)
        {
            Sink = std::make_shared<spdlog::sinks::stderr_sink_mt>();
        }
        else
        {
            Sink = std::make_shared<spdlog::sinks::stdout_sink_mt>();
        }
        auto Logger = std::make_shared<spdlog::logger>(Name, std::move(Sink));
        Logger->set_pattern("%v");
        Logger->set_level(spdlog::level::trace);
        return Logger;
    }
} // namespace

int main(int Argc, char** Argv)
{
    using ink::toolchain::driver::CompilerName;
    auto StdoutLog = createRawStreamLogger(std::string(CompilerName) + "_stdout", false);
    auto StderrLog = createRawStreamLogger(std::string(CompilerName) + "_stderr", true);

    ink::core::SourceManager Sources;
    ink::core::CollectingDiagnosticConsumer Collector;
    ink::core::DiagnosticEngine Diagnostics(Sources);
    ink::core::ScopedDiagnosticConsumer Subscription(Diagnostics, Collector);
    ink::toolchain::driver::CompilerDriver Driver(Sources, Diagnostics);
    auto Style = ink::core::DiagnosticOutputStyle::Human;
    auto Color = ink::core::ColorPolicy::Auto;
    bool SuppressSarif = false;
    ink::toolchain::driver::DriverExecutionResult Result;
    const auto FullArgs = ink::toolchain::cli::collectUtf8Arguments(Argc, Argv);
    if (!FullArgs || FullArgs->empty())
    {
        Diagnostics.report<ink::core::DiagnosticKind::DriverInvalidArgument>({}, CompilerName, "unable to decode command line");
        Result.ExitCode = ink::core::ToolExitCode::InvocationFailed;
    }
    else
    {
        std::optional<std::filesystem::path> ExePath = ink::toolchain::cli::resolveExecutablePath(FullArgs->front());
        const std::vector<std::string_view> RawArgViews(FullArgs->begin() + 1, FullArgs->end());
        auto Request = Driver.parseArguments(RawArgViews, ExePath, &Style, &Color);
        if (Request)
        {
            SuppressSarif = Request->ShowHelp || Request->ShowVersion;
            std::ofstream LogStream;
            std::shared_ptr<spdlog::logger> TraceLog = StderrLog;
            const bool ToFile = Request->LogFile && !SuppressSarif && (Request->TimePasses || Request->Verbose);
            if (ToFile)
            {
                LogStream.open(*Request->LogFile, std::ios::app | std::ios::binary);
                if (LogStream)
                {
                    auto Sink = std::make_shared<spdlog::sinks::ostream_sink_mt>(LogStream);
                    TraceLog = std::make_shared<spdlog::logger>("inkc_timings", Sink);
                    TraceLog->set_pattern("%v");
                }
            }
            if (ToFile && !LogStream)
            {
                Diagnostics.report<ink::core::DiagnosticKind::DriverArtifactWriteFailed>({}, ink::core::pathToUtf8(*Request->LogFile).value_or(""), "could not open log file");
                Result.ExitCode = ink::core::ToolExitCode::InvocationFailed;
            }
            else
            {
                if (Request->Verbose && !SuppressSarif)
                {
                    TraceLog->info("inkc: compiling {} input file(s)", Request->InputFiles.size());
                }
                Result = Driver.compile(*Request);
                if (Request->TimePasses)
                {
                    for (const auto& [Name, Micros] : Result.PassTimingsMicros)
                    {
                        TraceLog->info("pass {}: {} us", Name, Micros);
                    }
                }
                if (LogStream.is_open())
                {
                    TraceLog->flush();
                    LogStream.close();
                    if (!LogStream)
                    {
                        Diagnostics.report<ink::core::DiagnosticKind::DriverArtifactWriteFailed>({}, ink::core::pathToUtf8(*Request->LogFile).value_or(""), "could not write log file");
                        Result.ExitCode = ink::core::ToolExitCode::InvocationFailed;
                    }
                }
            }
        }
        else
        {
            Diagnostics.report(std::move(Request.error()));
            Result.ExitCode = ink::core::ToolExitCode::InvocationFailed;
        }
    }
    if (!Result.StdoutText.empty())
    {
        writeRecord(*StdoutLog, spdlog::level::info, std::move(Result.StdoutText));
    }

    ink::core::StructuredDiagnosticFormatter Formatter(Sources, Style, ink::toolchain::cli::useColor(Style, Color));
    if (Style == ink::core::DiagnosticOutputStyle::Sarif210 && !SuppressSarif)
    {
        writeRecord(*StderrLog, spdlog::level::err, Formatter.formatSarifLog(Collector.diagnostics(), CompilerName, ink::core::DefaultInkVersion.toString(), Result.Cancelled));
    }
    else
    {
        for (const auto& Entry : Collector.diagnostics())
        {
            writeRecord(*StderrLog, spdlog::level::err, Formatter.formatDiagnostic(Entry));
        }
        if (Result.Cancelled && Style == ink::core::DiagnosticOutputStyle::JsonLines)
        {
            writeRecord(*StderrLog, spdlog::level::err, Formatter.formatJsonCancellationSummary());
        }
    }
    return Result.ExitCode;
}
