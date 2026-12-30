#include "ink/toolchain/cli/arguments.h"

#include "ink/core/diagnostic/diagnostic_builder.h"
#include "ink/core/support/env.h"
#include "ink/core/support/expected.h"
#include "ink/core/support/file_io.h"
#include "ink/core/support/macro_utils.h"
#include "ink/core/support/native_path.h"
#include "ink/core/support/subprocess.h"
#include "ink/core/support/unicode.h"

#include <algorithm>
#include <cstdlib>

#if defined(_WIN32)
#include <windows.h>
#include <shellapi.h>
#ifndef ENABLE_VIRTUAL_TERMINAL_PROCESSING
#define ENABLE_VIRTUAL_TERMINAL_PROCESSING 0x0004
#endif
#elif defined(__APPLE__)
#include <mach-o/dyld.h>
#include <unistd.h>
#else
#include <unistd.h>
#endif

namespace ink::toolchain::cli
{
    std::expected<std::vector<std::string>, std::string> collectUtf8Arguments([[maybe_unused]] int Argc, [[maybe_unused]] char** Argv)
    {
        std::vector<std::string> Args;
#if defined(_WIN32)
        int WideArgc = 0;
        LPWSTR* WideArgv = CommandLineToArgvW(GetCommandLineW(), &WideArgc);
        INK_RETURN_UNEXPECTED_IF(!WideArgv, "failed to read the command line");
        Args.reserve(static_cast<std::size_t>(WideArgc));
        for (int I = 0; I < WideArgc; ++I)
        {
            auto Utf8 = ink::core::wideToUtf8(WideArgv[I]);
            if (!Utf8)
            {
                LocalFree(WideArgv);
                return std::unexpected("invalid UTF-16 argument");
            }
            Args.push_back(std::move(*Utf8));
        }
        LocalFree(WideArgv);
#else
        Args.reserve(static_cast<std::size_t>(Argc));
        for (int I = 0; I < Argc; ++I)
        {
            const std::string_view Arg(Argv[I]);
            for (std::size_t Offset = 0; Offset < Arg.size();)
            {
                const auto Decoded = core::decodeUtf8(Arg, Offset);
                INK_RETURN_UNEXPECTED_IF(!Decoded.Valid, "invalid UTF-8 argument");
                Offset += Decoded.Length;
            }
            Args.emplace_back(Arg);
        }
#endif
        return Args;
    }

    std::expected<std::filesystem::path, core::Diagnostic> parsePath(std::string_view Text, std::string_view Option)
    {
        auto Path = core::pathFromUtf8(Text);
        INK_RETURN_UNEXPECTED_IF(!Path, invalidOption(Option, "invalid UTF-8 path"));
        return std::move(*Path);
    }

    std::expected<std::string, core::Diagnostic> formatPath(const std::filesystem::path& Path, std::string_view Option)
    {
        auto Text = core::pathToUtf8(Path);
        INK_RETURN_UNEXPECTED_IF(!Text, invalidOption(Option, "invalid UTF-8 path"));
        return std::move(*Text);
    }

    std::expected<std::string, core::Diagnostic> currentDirectory()
    {
        std::error_code Ec;
        const auto Path = std::filesystem::current_path(Ec);
        if (Ec)
        {
            return std::unexpected(invalidOption("working directory", Ec.message()));
        }
        INK_TRY_ASSIGN(auto Text, formatPath(Path, "working directory"));
#if defined(_WIN32)
        std::replace(Text.begin(), Text.end(), '\\', '/');
#endif
        return Text;
    }

    std::optional<std::filesystem::path> resolveExecutablePath(std::string_view FallbackArgv0)
    {
        return core::resolveExecutablePath(FallbackArgv0);
    }

#if defined(_WIN32)
    namespace
    {
        bool enableWindowsStderrVirtualTerminal() noexcept
        {
            const HANDLE Handle = GetStdHandle(STD_ERROR_HANDLE);
            INK_RETURN_IF(Handle == nullptr || Handle == INVALID_HANDLE_VALUE, false);
            DWORD Mode = 0;
            INK_RETURN_IF(GetConsoleMode(Handle, &Mode) == 0, false);
            INK_RETURN_IF((Mode & ENABLE_VIRTUAL_TERMINAL_PROCESSING) != 0, true);
            INK_RETURN_IF(SetConsoleMode(Handle, Mode | ENABLE_VIRTUAL_TERMINAL_PROCESSING) == 0, false);
            DWORD UpdatedMode = 0;
            return GetConsoleMode(Handle, &UpdatedMode) != 0 && (UpdatedMode & ENABLE_VIRTUAL_TERMINAL_PROCESSING) != 0;
        }
    } // namespace
#endif

    bool useColor(ink::core::DiagnosticOutputStyle Style, ink::core::ColorPolicy Policy) noexcept
    {
        using namespace ink::core;
        INK_RETURN_IF(Style == DiagnosticOutputStyle::Sarif210 || Style == DiagnosticOutputStyle::JsonLines || Policy == ColorPolicy::Never, false);
        if (Policy == ColorPolicy::Always)
        {
#if defined(_WIN32)
            (void)enableWindowsStderrVirtualTerminal();
#endif
            return true;
        }
        const auto NoColor = core::readEnvUtf8("NO_COLOR");
        INK_RETURN_IF(NoColor && !NoColor->empty(), false);
        const auto Term = core::readEnvUtf8("TERM");
        INK_RETURN_IF(Term && *Term == "dumb", false);
#if defined(_WIN32)
        return enableWindowsStderrVirtualTerminal();
#else
        return isatty(STDERR_FILENO) != 0;
#endif
    }

    core::Diagnostic invalidOption(std::string_view Flag, std::string Reason)
    {
        return core::makeDiagnostic<core::DiagnosticKind::DriverInvalidArgument>({}, std::string(Flag), std::move(Reason));
    }

    std::expected<void, core::Diagnostic> validateLogDestination(core::DiagnosticOutputStyle Style, bool LogsRequested, bool HasLogFile)
    {
        const bool Structured = Style == core::DiagnosticOutputStyle::JsonLines || Style == core::DiagnosticOutputStyle::Sarif210;
        INK_RETURN_UNEXPECTED_IF(Structured && LogsRequested && !HasLogFile, invalidOption("--error-format", "structured diagnostics with verbose logging or timings require --log-file"));
        return {};
    }

    std::pair<std::string_view, std::optional<std::string_view>> splitFlag(std::string_view Argument) noexcept
    {
        const auto Eq = Argument.starts_with("--") ? Argument.find('=') : Argument.npos;
        if (Eq == Argument.npos)
        {
            return {Argument, std::nullopt};
        }
        return {Argument.substr(0U, Eq), Argument.substr(Eq + 1U)};
    }

    std::expected<void, core::Diagnostic> CommonOptions::validate(bool Timings) const
    {
        return validateLogDestination(ErrorStyle, Verbose || Timings, LogFile.has_value());
    }
} // namespace ink::toolchain::cli
