#include "ink/toolchain/cli/arguments.h"

#include "ink/core/diagnostic/diagnostic_builder.h"
#include "ink/core/support/expected.h"
#include "ink/core/support/macro_utils.h"
#include "ink/core/support/native_path.h"
#include "ink/core/support/subprocess.h"
#include "ink/core/support/unicode.h"

#include <algorithm>
#include <cstdlib>

#if defined(_WIN32)
#include <io.h>
#include <windows.h>
#include <shellapi.h>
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
#if defined(_WIN32)
        constexpr std::size_t PathBufferGrowthLimit = 32768U;
        std::wstring Buffer(MAX_PATH, L'\0');
        for (;;)
        {
            const DWORD Written = GetModuleFileNameW(nullptr, Buffer.data(), static_cast<DWORD>(Buffer.size()));
            if (Written == 0U)
            {
                break;
            }
            if (Written < Buffer.size())
            {
                Buffer.resize(Written);
                return std::filesystem::path(std::move(Buffer));
            }
            if (Buffer.size() >= PathBufferGrowthLimit)
            {
                break;
            }
            Buffer.resize(Buffer.size() * 2U, L'\0');
        }
#elif defined(__APPLE__)
        std::uint32_t Size = 0U;
        _NSGetExecutablePath(nullptr, &Size);
        if (Size > 0U)
        {
            std::string Buffer(Size, '\0');
            INK_RETURN_IF(_NSGetExecutablePath(Buffer.data(), &Size) == 0, std::filesystem::path(Buffer.c_str()));
        }
#else
        std::error_code Ec;
        if (auto Exe = std::filesystem::read_symlink("/proc/self/exe", Ec); !Ec && !Exe.empty())
        {
            return Exe;
        }
#endif
        if (auto Fallback = ink::core::pathFromUtf8(FallbackArgv0); Fallback)
        {
            return std::move(*Fallback);
        }
        return std::nullopt;
    }
#if defined(_WIN32)
    std::wstring quoteWindowsArg(std::wstring_view Arg)
    {
        return core::quoteWindowsArg(Arg);
    }
#endif

    bool useColor(ink::core::DiagnosticOutputStyle Style, ink::core::ColorPolicy Policy) noexcept
    {
        using namespace ink::core;
        INK_RETURN_IF(Style == DiagnosticOutputStyle::Sarif210 || Style == DiagnosticOutputStyle::JsonLines || Policy == ColorPolicy::Never, false);
        INK_RETURN_IF(Policy == ColorPolicy::Always, true);
#if defined(_WIN32)
        // GetEnvironmentVariableW returns 0 when unset and 1 for an empty "" value (NUL terminator only).
        constexpr int StandardErrorDescriptor = 2;
        return _isatty(StandardErrorDescriptor) != 0 && GetEnvironmentVariableW(L"NO_COLOR", nullptr, 0) <= 1U;
#else
        const auto* NoColor = std::getenv("NO_COLOR");
        return isatty(STDERR_FILENO) && (!NoColor || *NoColor == '\0');
#endif
    }

    core::Diagnostic invalidOption(std::string_view Flag, std::string Reason)
    {
        return core::makeDiagnostic<core::DiagnosticKind::DriverInvalidArgument>({}, std::string(Flag), std::move(Reason));
    }

    namespace
    {
        template <typename T, std::size_t N>
        std::expected<bool, core::Diagnostic> parseChoice(T& Out, const Choice<T> (&Table)[N], std::string_view Flag, std::string_view Value)
        {
            const auto It = std::ranges::find(Table, Value, &Choice<T>::Name);
            INK_RETURN_UNEXPECTED_IF(It == std::end(Table), invalidOption(Flag, "unsupported value '" + std::string(Value) + "'"));
            Out = It->Value;
            return true;
        }
    } // namespace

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

    std::expected<std::string_view, core::Diagnostic> takeOptionValue(std::span<const std::string> Args, std::size_t& Index)
    {
        const auto [Flag, Inline] = splitFlag(Args[Index]);
        if (Inline)
        {
            return *Inline;
        }
        INK_RETURN_UNEXPECTED_IF(Index + 1U >= Args.size(), invalidOption(Flag, "option requires a value"));
        return std::string_view(Args[++Index]);
    }

    bool commonOptionTakesValue(std::string_view Flag) noexcept
    {
        return Flag == "--error-format" || Flag == "--color" || Flag == "--log-file";
    }

    std::expected<bool, core::Diagnostic> CommonOptions::parse(std::span<const std::string> Args, std::size_t& Index)
    {
        const auto [Flag, Inline] = splitFlag(Args[Index]);
        if (!commonOptionTakesValue(Flag))
        {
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
                Verbose = true;
            }
            else
            {
                return false;
            }
            INK_RETURN_UNEXPECTED_IF(Inline.has_value(), invalidOption(Flag, "option takes no value"));
            return true;
        }
        INK_TRY_ASSIGN(const auto Value, takeOptionValue(Args, Index));
        if (Flag == "--error-format")
        {
            return parseChoice(ErrorStyle, ErrorFormats, Flag, Value);
        }
        if (Flag == "--color")
        {
            return parseChoice(Color, ColorPolicies, Flag, Value);
        }
        INK_RETURN_UNEXPECTED_IF(Value.empty() || !core::pathFromUtf8(Value), invalidOption(Flag, "expected a non-empty UTF-8 log file path"));
        LogFile = Value;
        return true;
    }

    std::expected<std::size_t, core::Diagnostic> CommonOptions::parsePrefix(std::span<const std::string> Args)
    {
        std::size_t Index = 0;
        while (Index < Args.size())
        {
            INK_TRY_ASSIGN(const auto Consumed, parse(Args, Index));
            if (!Consumed)
            {
                break;
            }
            ++Index;
        }
        return Index;
    }

    std::expected<void, core::Diagnostic> CommonOptions::validate(bool Timings) const
    {
        return validateLogDestination(ErrorStyle, Verbose || Timings, LogFile.has_value());
    }
} // namespace ink::toolchain::cli
