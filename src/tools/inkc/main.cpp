#include "ink/core/config/config_manager.h"
#include "ink/core/diagnostic/diagnostic_consumer.h"
#include "ink/core/diagnostic/diagnostic_engine.h"
#include "ink/core/diagnostic/structured_diagnostic_formatter.h"
#include "ink/core/source/source_manager.h"
#include "ink/core/support/native_path.h"
#include "ink/toolchain/driver/compiler_driver.h"

#include <spdlog/logger.h>
#include <spdlog/sinks/stdout_sinks.h>

#include <cstdlib>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#if defined(_WIN32)
#include <io.h>
#include <windows.h>
#include <shellapi.h>
#else
#include <unistd.h>
#endif

namespace
{
    std::optional<std::vector<std::string>> collectUtf8Arguments([[maybe_unused]] int Argc, [[maybe_unused]] char** Argv)
    {
        std::vector<std::string> Args;
#if defined(_WIN32)
        int WideArgc = 0;
        LPWSTR* WideArgv = CommandLineToArgvW(GetCommandLineW(), &WideArgc);
        if (!WideArgv)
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

    bool useColor(ink::core::DiagnosticOutputStyle Style, ink::core::ColorPolicy Policy)
    {
        using namespace ink::core;
        if (Style == DiagnosticOutputStyle::Sarif210 || Style == DiagnosticOutputStyle::JsonLines || Policy == ColorPolicy::Never)
        {
            return false;
        }
        if (Policy == ColorPolicy::Always)
        {
            return true;
        }
#if defined(_WIN32)
        return _isatty(2) != 0 && GetEnvironmentVariableW(L"NO_COLOR", nullptr, 0) == 0;
#else
        const auto* NoColor = std::getenv("NO_COLOR");
        return isatty(STDERR_FILENO) && (!NoColor || *NoColor == '\0');
#endif
    }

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
    auto StdoutLog = createRawStreamLogger("inkc_stdout", false);
    auto StderrLog = createRawStreamLogger("inkc_stderr", true);

    ink::core::SourceManager Sources;
    ink::core::CollectingDiagnosticConsumer Collector;
    ink::core::DiagnosticEngine Diagnostics(Sources);
    ink::core::ScopedDiagnosticConsumer Subscription(Diagnostics, Collector);
    ink::toolchain::driver::CompilerDriver Driver(Sources, Diagnostics);
    auto Style = ink::core::DiagnosticOutputStyle::Human;
    auto Color = ink::core::ColorPolicy::Auto;
    ink::toolchain::driver::DriverExecutionResult Result;
    const auto FullArgs = collectUtf8Arguments(Argc, Argv);
    if (!FullArgs || FullArgs->empty())
    {
        Diagnostics.report<ink::core::DiagnosticKind::DriverInvalidArgument>({}, "inkc", "unable to decode command line");
        Result.ExitCode = 2;
    }
    else
    {
        std::optional<std::filesystem::path> ExePath;
        if (auto Path = ink::core::pathFromUtf8(FullArgs->front()); Path)
        {
            ExePath = std::move(*Path);
        }
        const std::vector<std::string_view> RawArgViews(FullArgs->begin() + 1, FullArgs->end());
        auto Request = Driver.parseArguments(RawArgViews, ExePath, &Style, &Color);
        if (Request)
        {
            Result = Driver.compile(*Request);
        }
        else
        {
            Diagnostics.report(std::move(Request.error()));
            Result.ExitCode = 2;
        }
    }
    if (!Result.StdoutText.empty())
    {
        writeRecord(*StdoutLog, spdlog::level::info, std::move(Result.StdoutText));
    }

    ink::core::StructuredDiagnosticFormatter Formatter(Sources, Style, useColor(Style, Color));
    if (Style == ink::core::DiagnosticOutputStyle::Sarif210)
    {
        constexpr auto Version = ink::core::ConfigManager::defaultValue<ink::core::ConfigKind::InkVersion>();
        writeRecord(*StderrLog, spdlog::level::err, Formatter.formatSarifLog(Collector.diagnostics(), "inkc", Version, Result.Cancelled));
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
