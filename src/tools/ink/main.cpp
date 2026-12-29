#include "ink/core/config/config_manager.h"
#include "ink/core/diagnostic/diagnostic_builder.h"
#include "ink/core/diagnostic/diagnostic_consumer.h"
#include "ink/core/diagnostic/diagnostic_engine.h"
#include "ink/core/diagnostic/structured_diagnostic_formatter.h"
#include "ink/core/diagnostic/tool_exit_code.h"
#include "ink/core/source/source_manager.h"
#include "ink/core/support/macro_utils.h"
#include "ink/core/support/native_path.h"
#include "ink/toolchain/driver/driver_options.h"
#include "ink/toolchain/workspace/artifact_cache.h"
#include "ink/toolchain/workspace/build_scheduler.h"
#include "ink/toolchain/workspace/lockfile.h"
#include "ink/toolchain/workspace/manifest.h"
#include "ink/toolchain/workspace/prebuilt_packager.h"
#include "ink/toolchain/workspace/workspace_graph.h"

#include <spdlog/logger.h>
#include <spdlog/sinks/basic_file_sink.h>
#include <spdlog/sinks/stdout_sinks.h>

#include <algorithm>
#include <charconv>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <memory>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <unordered_set>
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
#elif defined(__APPLE__)
#include <mach-o/dyld.h>
#include <sys/wait.h>
#include <unistd.h>
#else
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace
{
    namespace fs = std::filesystem;
    namespace ws = ink::toolchain::workspace;
    namespace drv = ink::toolchain::driver;
    using ink::core::ToolExitCode;

    constexpr char ToolName[] = "ink";

    std::string toForwardSlashes(std::string Text)
    {
        std::replace(Text.begin(), Text.end(), '\\', '/');
        return Text;
    }

    std::string utf8Path(const fs::path& Path)
    {
        return toForwardSlashes(drv::pathToUtf8(Path));
    }

    fs::path fromUtf8Path(std::string_view Text)
    {
        if (auto Parsed = ink::core::pathFromUtf8(Text); Parsed.has_value())
        {
            return std::move(*Parsed);
        }
        return fs::path(std::string(Text));
    }

    std::optional<fs::path> resolveExecutablePath(std::string_view FallbackArgv0)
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
                return fs::path(std::move(Buffer));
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
            if (_NSGetExecutablePath(Buffer.data(), &Size) == 0)
            {
                return fs::path(Buffer.c_str());
            }
        }
#else
        std::error_code Ec;
        if (auto Exe = fs::read_symlink("/proc/self/exe", Ec); !Ec && !Exe.empty())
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

    bool stderrIsTty() noexcept
    {
#if defined(_WIN32)
        return _isatty(_fileno(stderr)) != 0;
#else
        return isatty(STDERR_FILENO) != 0;
#endif
    }

    bool shouldUseAnsiColor(ink::core::ColorPolicy Policy, ink::core::DiagnosticOutputStyle Style) noexcept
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
#if defined(_WIN32)
        wchar_t* Val = nullptr;
        std::size_t Len = 0U;
        if (_wdupenv_s(&Val, &Len, L"NO_COLOR") == 0 && Val != nullptr)
        {
            const bool Set = Val[0] != L'\0';
            std::free(Val);
            if (Set)
            {
                return false;
            }
        }
#else
        if (const char* Val = std::getenv("NO_COLOR"); Val != nullptr && *Val != '\0')
        {
            return false;
        }
#endif
        return stderrIsTty();
    }

    std::optional<std::string> readEnvVar(const char* Name)
    {
#if defined(_WIN32)
        auto WideName = ink::core::wideFromUtf8(Name);
        if (!WideName)
        {
            return std::nullopt;
        }
        wchar_t* Val = nullptr;
        std::size_t Len = 0U;
        if (_wdupenv_s(&Val, &Len, WideName->c_str()) != 0 || Val == nullptr)
        {
            return std::nullopt;
        }
        auto Utf8 = ink::core::wideToUtf8(Val);
        std::free(Val);
        if (!Utf8 || Utf8->empty())
        {
            return std::nullopt;
        }
        return std::move(*Utf8);
#else
        if (const char* Val = std::getenv(Name); Val != nullptr && *Val != '\0')
        {
            return std::string(Val);
        }
        return std::nullopt;
#endif
    }

#if defined(_WIN32)
    std::wstring quoteWindowsArg(std::wstring_view Arg)
    {
        const bool NeedsQuotes = Arg.empty() || Arg.find_first_of(L" \t\n\v\"") != std::wstring_view::npos;
        if (!NeedsQuotes)
        {
            return std::wstring(Arg);
        }
        std::wstring Out;
        Out.push_back(L'"');
        std::size_t Backslashes = 0U;
        for (const wchar_t Ch : Arg)
        {
            if (Ch == L'\\')
            {
                ++Backslashes;
            }
            else if (Ch == L'"')
            {
                Out.append(Backslashes * 2U + 1U, L'\\');
                Out.push_back(L'"');
                Backslashes = 0U;
            }
            else
            {
                Out.append(Backslashes, L'\\');
                Backslashes = 0U;
                Out.push_back(Ch);
            }
        }
        Out.append(Backslashes * 2U, L'\\');
        Out.push_back(L'"');
        return Out;
    }
#endif

    std::expected<int, ink::core::Diagnostic> spawnAndWaitProcess(const fs::path& Executable, std::span<const std::string> Args, std::string_view ErrorToolName)
    {
#if defined(_WIN32)
        std::wstring CmdLine = quoteWindowsArg(Executable.native());
        for (const std::string& Arg : Args)
        {
            auto Wide = ink::core::wideFromUtf8(Arg);
            if (!Wide)
            {
                return std::unexpected(ink::core::makeDiagnostic<ink::core::DiagnosticKind::DriverInvalidArgument>({}, std::string(ErrorToolName), "invalid UTF-8 argument"));
            }
            CmdLine.push_back(L' ');
            CmdLine.append(quoteWindowsArg(*Wide));
        }
        STARTUPINFOW Si{};
        Si.cb = sizeof(Si);
        PROCESS_INFORMATION Pi{};
        if (!CreateProcessW(Executable.c_str(), CmdLine.data(), nullptr, nullptr, TRUE, 0, nullptr, nullptr, &Si, &Pi))
        {
            const DWORD Err = GetLastError();
            return std::unexpected(ink::core::makeDiagnostic<ink::core::DiagnosticKind::WorkspaceSubtoolNotFound>({}, std::string(ErrorToolName), "CreateProcessW failed with Win32 error " + std::to_string(Err)));
        }
        WaitForSingleObject(Pi.hProcess, INFINITE);
        DWORD ExitCode = 1U;
        GetExitCodeProcess(Pi.hProcess, &ExitCode);
        CloseHandle(Pi.hThread);
        CloseHandle(Pi.hProcess);
        return static_cast<int>(ExitCode);
#else
        std::vector<std::string> OwnedArgs;
        OwnedArgs.reserve(Args.size() + 1U);
        OwnedArgs.push_back(utf8Path(Executable));
        for (const auto& A : Args)
        {
            OwnedArgs.push_back(A);
        }
        std::vector<char*> ArgvPtrs;
        ArgvPtrs.reserve(OwnedArgs.size() + 1U);
        for (auto& S : OwnedArgs)
        {
            ArgvPtrs.push_back(S.data());
        }
        ArgvPtrs.push_back(nullptr);
        const pid_t Pid = ::fork();
        if (Pid < 0)
        {
            return std::unexpected(ink::core::makeDiagnostic<ink::core::DiagnosticKind::WorkspaceSubtoolNotFound>({}, std::string(ErrorToolName), "fork failed"));
        }
        if (Pid == 0)
        {
            ::execv(Executable.c_str(), ArgvPtrs.data());
            ::_exit(127);
        }
        int Status = 0;
        if (::waitpid(Pid, &Status, 0) < 0)
        {
            return std::unexpected(ink::core::makeDiagnostic<ink::core::DiagnosticKind::WorkspaceSubtoolNotFound>({}, std::string(ErrorToolName), "waitpid failed"));
        }
        if (WIFEXITED(Status))
        {
            return WEXITSTATUS(Status);
        }
        if (WIFSIGNALED(Status))
        {
            return 128 + WTERMSIG(Status);
        }
        return 1;
#endif
    }

    int classifyDiagnosticExitCode(const ink::core::Diagnostic& Entry) noexcept
    {
        if (Entry.effectiveSeverity() != ink::core::DiagnosticSeverity::Error)
        {
            return ToolExitCode::Success;
        }
        switch (Entry.Kind)
        {
        case ink::core::DiagnosticKind::DriverInvalidArgument:
        case ink::core::DiagnosticKind::DriverMissingInput:
        case ink::core::DiagnosticKind::DriverResponseFileFailed:
        case ink::core::DiagnosticKind::DriverInvalidTargetSpec:
        case ink::core::DiagnosticKind::DriverSysrootNotFound:
        case ink::core::DiagnosticKind::DriverSourceReadFailed:
        case ink::core::DiagnosticKind::DriverArtifactWriteFailed:
        case ink::core::DiagnosticKind::DriverInvalidConfigOverride:
        case ink::core::DiagnosticKind::DriverLinkerNotFound:
        case ink::core::DiagnosticKind::DriverNativeToolchainUnavailable:
        case ink::core::DiagnosticKind::InkMetaCapacityExceeded:
        case ink::core::DiagnosticKind::WorkspaceManifestNotFound:
        case ink::core::DiagnosticKind::WorkspaceManifestParseFailed:
        case ink::core::DiagnosticKind::WorkspaceLockfileMismatch:
        case ink::core::DiagnosticKind::WorkspaceUnknownFeatureOrProfile:
        case ink::core::DiagnosticKind::WorkspaceSourceDiscoveryFailed:
        case ink::core::DiagnosticKind::WorkspaceCacheIoFailed:
        case ink::core::DiagnosticKind::WorkspaceSubtoolNotFound:
        case ink::core::DiagnosticKind::ToolLintFixConflict:
        case ink::core::DiagnosticKind::ToolManagerOperationFailed:
            return ToolExitCode::InvocationFailed;
        default:
            return ToolExitCode::CheckFailed;
        }
    }

    int mergeBatchExitCode(std::span<const ink::core::Diagnostic> Diagnostics, bool Cancelled, bool HadFailure) noexcept
    {
        bool HasInvFailed = false;
        bool HasCheckFailed = HadFailure;
        for (const auto& Entry : Diagnostics)
        {
            const int Code = classifyDiagnosticExitCode(Entry);
            if (Code == ToolExitCode::InvocationFailed)
            {
                HasInvFailed = true;
            }
            else if (Code == ToolExitCode::CheckFailed)
            {
                HasCheckFailed = true;
            }
        }
        if (HasInvFailed)
        {
            return ToolExitCode::InvocationFailed;
        }
        if (HasCheckFailed)
        {
            return ToolExitCode::CheckFailed;
        }
        if (Cancelled)
        {
            return ToolExitCode::Cancelled;
        }
        return ToolExitCode::Success;
    }

    void emitDiagnostics(spdlog::logger& ErrLog, const ink::core::SourceManager& Sources, std::span<const ink::core::Diagnostic> Entries, ink::core::DiagnosticOutputStyle Style, ink::core::ColorPolicy Color, bool Cancelled)
    {
        const ink::core::StructuredDiagnosticFormatter Formatter(Sources, Style, shouldUseAnsiColor(Color, Style));
        if (Style == ink::core::DiagnosticOutputStyle::Sarif210)
        {
            const std::string Doc = Formatter.formatSarifLog(Entries, ToolName, ink::core::DefaultInkVersion.toString(), Cancelled);
            ErrLog.info("{}", Doc);
            return;
        }
        for (const auto& Entry : Entries)
        {
            ErrLog.info("{}", Formatter.formatDiagnostic(Entry));
        }
        if (Cancelled && Style == ink::core::DiagnosticOutputStyle::JsonLines)
        {
            ErrLog.info("{}", ink::core::StructuredDiagnosticFormatter::formatJsonCancellationSummary());
        }
    }

    std::string buildInkHelpText()
    {
        return "Usage: ink [OPTIONS] <COMMAND> [ARGS...]\n"
               "\n"
               "Built-in workspace commands:\n"
               "  new <DIR>        Create a new Ink package in a new directory\n"
               "  init [DIR]       Initialize a new Ink package in an existing directory\n"
               "  build            Compile workspace packages and link executable/library targets\n"
               "  check            Analyze workspace packages without code generation or linking\n"
               "  run              Build and execute a binary package (-- <APP_ARGS...>)\n"
               "  pkg <SUBCMD>     Manage dependencies (add, remove, update, tree, vendor, publish)\n"
               "  clean            Remove build artifacts or reclaim obsolete generations\n"
               "\n"
               "Dispatched toolchain subcommands:\n"
               "  test             Run unit, integration, doc, and UI tests (ink-test)\n"
               "  fmt              Format Ink source files (ink-fmt)\n"
               "  lint             Run extended lints and FixIt rewrites (ink-lint)\n"
               "  doc              Generate API documentation (ink-doc)\n"
               "  meta             Inspect .inkmeta packages and ABI diffs (ink-meta)\n"
               "  ffi              Export/import C FFI headers (ink-ffi)\n"
               "  demangle         Demangle Ink symbol names (ink-demangle)\n"
               "  lsp              Start Ink Language Server (ink-lsp)\n"
               "\n"
               "Common options:\n"
               "  -h, --help                   Show this help message\n"
               "  -V, --version                Show Ink version\n"
               "  -v, --verbose                Enable verbose logging\n"
               "  --error-format <FMT>         human | short | json | sarif\n"
               "  --color <POLICY>             auto | always | never\n"
               "  --log-file <PATH>            Write logs/timings to file\n";
    }

    struct CommonCliOptions
    {
            ink::core::DiagnosticOutputStyle ErrorStyle = ink::core::DiagnosticOutputStyle::Human;
            ink::core::ColorPolicy Color = ink::core::ColorPolicy::Auto;
            bool Verbose = false;
            std::optional<std::string> LogFile;
            bool ShowHelp = false;
            bool ShowVersion = false;
    };

    bool parseCommonOption(std::span<const std::string> Args, std::size_t& Index, CommonCliOptions& Out, std::optional<ink::core::Diagnostic>& OutErr)
    {
        const std::string_view Arg = Args[Index];
        auto TakeValue = [&](std::string_view FlagName, std::string_view InlineVal) -> std::optional<std::string_view>
        {
            if (!InlineVal.empty())
            {
                return InlineVal;
            }
            if (Index + 1U >= Args.size())
            {
                OutErr = ink::core::makeDiagnostic<ink::core::DiagnosticKind::DriverInvalidArgument>({}, std::string(FlagName), "option requires a value");
                return std::nullopt;
            }
            return Args[++Index];
        };

        if (Arg == "-h" || Arg == "--help")
        {
            Out.ShowHelp = true;
            return true;
        }
        if (Arg == "-V" || Arg == "--version")
        {
            Out.ShowVersion = true;
            return true;
        }
        if (Arg == "-v" || Arg == "--verbose")
        {
            Out.Verbose = true;
            return true;
        }
        if (Arg == "--error-format" || Arg.starts_with("--error-format="))
        {
            const std::string_view Inline = Arg.starts_with("--error-format=") ? Arg.substr(15U) : std::string_view{};
            const auto Val = TakeValue("--error-format", Inline);
            if (!Val)
            {
                return true;
            }
            if (*Val == "human")
            {
                Out.ErrorStyle = ink::core::DiagnosticOutputStyle::Human;
            }
            else if (*Val == "short")
            {
                Out.ErrorStyle = ink::core::DiagnosticOutputStyle::Short;
            }
            else if (*Val == "json")
            {
                Out.ErrorStyle = ink::core::DiagnosticOutputStyle::JsonLines;
            }
            else if (*Val == "sarif")
            {
                Out.ErrorStyle = ink::core::DiagnosticOutputStyle::Sarif210;
            }
            else
            {
                OutErr = ink::core::makeDiagnostic<ink::core::DiagnosticKind::DriverInvalidArgument>({}, "--error-format", "unsupported error format '" + std::string(*Val) + "'");
            }
            return true;
        }
        if (Arg == "--color" || Arg.starts_with("--color="))
        {
            const std::string_view Inline = Arg.starts_with("--color=") ? Arg.substr(8U) : std::string_view{};
            const auto Val = TakeValue("--color", Inline);
            if (!Val)
            {
                return true;
            }
            if (*Val == "auto")
            {
                Out.Color = ink::core::ColorPolicy::Auto;
            }
            else if (*Val == "always")
            {
                Out.Color = ink::core::ColorPolicy::Always;
            }
            else if (*Val == "never")
            {
                Out.Color = ink::core::ColorPolicy::Never;
            }
            else
            {
                OutErr = ink::core::makeDiagnostic<ink::core::DiagnosticKind::DriverInvalidArgument>({}, "--color", "unsupported color policy '" + std::string(*Val) + "'");
            }
            return true;
        }
        if (Arg == "--log-file" || Arg.starts_with("--log-file="))
        {
            const std::string_view Inline = Arg.starts_with("--log-file=") ? Arg.substr(11U) : std::string_view{};
            const auto Val = TakeValue("--log-file", Inline);
            if (Val)
            {
                Out.LogFile = std::string(*Val);
            }
            return true;
        }
        return false;
    }

    std::expected<void, ink::core::Diagnostic> parseWorkspaceBuildOption(std::span<const std::string> Args, std::size_t& Index, ws::BuildPlanOptions& Plan, bool& HasReleaseFlag, bool& HasExplicitProfileFlag, std::optional<std::string>* OutBinPkg = nullptr)
    {
        const std::string_view Arg = Args[Index];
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
        auto TakeVal = [&]() -> std::expected<std::string_view, ink::core::Diagnostic>
        {
            if (InlineVal.has_value())
            {
                return *InlineVal;
            }
            if (Index + 1U >= Args.size())
            {
                return std::unexpected(ink::core::makeDiagnostic<ink::core::DiagnosticKind::DriverInvalidArgument>({}, std::string(Flag), "option requires a value"));
            }
            return std::string_view(Args[++Index]);
        };

        if (Flag == "-p" || Flag == "--package")
        {
            INK_TRY_ASSIGN(const auto V, TakeVal());
            Plan.SelectedPackages.emplace_back(V);
            return {};
        }
        if (Flag == "--workspace")
        {
            Plan.AllWorkspaceMembers = true;
            return {};
        }
        if (Flag == "--release")
        {
            if (HasExplicitProfileFlag && Plan.ProfileName != "release")
            {
                return std::unexpected(ink::core::makeDiagnostic<ink::core::DiagnosticKind::DriverInvalidArgument>({}, "--release", "conflicts with --profile " + Plan.ProfileName));
            }
            HasReleaseFlag = true;
            Plan.ProfileName = "release";
            Plan.HasExplicitProfile = true;
            return {};
        }
        if (Flag == "--profile")
        {
            INK_TRY_ASSIGN(const auto V, TakeVal());
            if (HasReleaseFlag && V != "release")
            {
                return std::unexpected(ink::core::makeDiagnostic<ink::core::DiagnosticKind::DriverInvalidArgument>({}, "--profile", "conflicts with --release"));
            }
            if (HasExplicitProfileFlag && Plan.ProfileName != V)
            {
                return std::unexpected(ink::core::makeDiagnostic<ink::core::DiagnosticKind::DriverInvalidArgument>({}, "--profile", "conflicting --profile values"));
            }
            HasExplicitProfileFlag = true;
            Plan.ProfileName = std::string(V);
            Plan.HasExplicitProfile = true;
            return {};
        }
        if (Flag == "--features")
        {
            INK_TRY_ASSIGN(const auto V, TakeVal());
            std::string_view Rest = V;
            while (!Rest.empty())
            {
                const auto Comma = Rest.find(',');
                const auto Part = (Comma == std::string_view::npos) ? Rest : Rest.substr(0U, Comma);
                if (!Part.empty())
                {
                    Plan.ExtraFeatures.emplace_back(Part);
                }
                if (Comma == std::string_view::npos)
                {
                    break;
                }
                Rest.remove_prefix(Comma + 1U);
            }
            return {};
        }
        if (Flag == "--all-features")
        {
            Plan.AllFeatures = true;
            return {};
        }
        if (Flag == "--no-default-features")
        {
            Plan.NoDefaultFeatures = true;
            return {};
        }
        if (Flag == "--target-dir")
        {
            INK_TRY_ASSIGN(const auto V, TakeVal());
            Plan.TargetDir = std::string(V);
            return {};
        }
        if (Flag == "--manifest-path")
        {
            INK_TRY_ASSIGN(const auto V, TakeVal());
            Plan.ExplicitManifestPath = std::string(V);
            return {};
        }
        if (Flag == "-j" || Flag == "--jobs")
        {
            INK_TRY_ASSIGN(const auto V, TakeVal());
            std::uint32_t N = 0U;
            const auto [EndPtr, Ec] = std::from_chars(V.data(), V.data() + V.size(), N);
            if (Ec != std::errc{} || EndPtr != V.data() + V.size())
            {
                return std::unexpected(ink::core::makeDiagnostic<ink::core::DiagnosticKind::DriverInvalidArgument>({}, std::string(Flag), "invalid job count '" + std::string(V) + "'"));
            }
            Plan.ParallelJobs = N;
            return {};
        }
        if (Flag == "--locked")
        {
            Plan.Locked = true;
            return {};
        }
        if (Flag == "--frozen")
        {
            Plan.Frozen = true;
            Plan.Locked = true;
            Plan.Offline = true;
            return {};
        }
        if (Flag == "--offline")
        {
            Plan.Offline = true;
            return {};
        }
        if (Flag == "--keep-going")
        {
            Plan.KeepGoing = true;
            return {};
        }
        if (Flag == "--timings")
        {
            Plan.Timings = true;
            return {};
        }
        if (Flag == "--linker")
        {
            INK_TRY_ASSIGN(const auto V, TakeVal());
            Plan.LinkerChoice = std::string(V);
            return {};
        }
        if (Flag == "--target")
        {
            INK_TRY_ASSIGN(const auto V, TakeVal());
            Plan.TargetSpec.Triple = std::string(V);
            return {};
        }
        if (Flag == "--cpu")
        {
            INK_TRY_ASSIGN(const auto V, TakeVal());
            Plan.TargetSpec.Cpu = std::string(V);
            return {};
        }
        if (Flag == "--target-feature")
        {
            INK_TRY_ASSIGN(const auto V, TakeVal());
            Plan.TargetSpec.MachineFeatures.emplace_back(V);
            return {};
        }
        if (Flag == "--abi-env")
        {
            INK_TRY_ASSIGN(const auto V, TakeVal());
            Plan.TargetSpec.AbiEnvironment = std::string(V);
            return {};
        }
        if (Flag == "--abi-flag")
        {
            INK_TRY_ASSIGN(const auto V, TakeVal());
            Plan.TargetSpec.AbiFlags.emplace_back(V);
            return {};
        }
        if (Flag == "--sysroot")
        {
            INK_TRY_ASSIGN(const auto V, TakeVal());
            Plan.ExplicitSysroot = std::string(V);
            return {};
        }
        if (Flag == "--native-toolchain")
        {
            INK_TRY_ASSIGN(const auto V, TakeVal());
            Plan.NativeToolchainPath = std::string(V);
            return {};
        }
        if (Flag == "-O" || Flag == "--opt-level" || (Arg.size() == 3U && Arg.starts_with("-O")))
        {
            std::string_view ValStr;
            if (Arg.size() == 3U && Arg.starts_with("-O"))
            {
                ValStr = Arg.substr(2U);
            }
            else
            {
                INK_TRY_ASSIGN(ValStr, TakeVal());
            }
            auto Parsed = ink::codegen::parseCodeGenOptLevel(ValStr.starts_with('O') ? std::string(ValStr) : ("O" + std::string(ValStr)));
            if (!Parsed)
            {
                return std::unexpected(ink::core::makeDiagnostic<ink::core::DiagnosticKind::DriverInvalidArgument>({}, std::string(Flag), "invalid optimization level '" + std::string(ValStr) + "'"));
            }
            Plan.ProfileOptions.OptLevel = *Parsed;
            return {};
        }
        if (Flag == "--debug-info")
        {
            INK_TRY_ASSIGN(const auto V, TakeVal());
            auto Parsed = ink::codegen::parseDebugInfoLevel(V);
            if (!Parsed)
            {
                return std::unexpected(ink::core::makeDiagnostic<ink::core::DiagnosticKind::DriverInvalidArgument>({}, "--debug-info", "invalid debug-info level '" + std::string(V) + "'"));
            }
            Plan.ProfileOptions.DebugInfo = *Parsed;
            return {};
        }
        if (Flag == "--reloc-model")
        {
            INK_TRY_ASSIGN(const auto V, TakeVal());
            auto Parsed = ink::codegen::parseRelocModelKind(V);
            if (!Parsed)
            {
                return std::unexpected(ink::core::makeDiagnostic<ink::core::DiagnosticKind::DriverInvalidArgument>({}, "--reloc-model", "invalid reloc-model '" + std::string(V) + "'"));
            }
            Plan.ProfileOptions.RelocModel = *Parsed;
            return {};
        }
        if (Flag == "--code-model")
        {
            INK_TRY_ASSIGN(const auto V, TakeVal());
            auto Parsed = ink::codegen::parseCodeModelKind(V);
            if (!Parsed)
            {
                return std::unexpected(ink::core::makeDiagnostic<ink::core::DiagnosticKind::DriverInvalidArgument>({}, "--code-model", "invalid code-model '" + std::string(V) + "'"));
            }
            Plan.ProfileOptions.CodeModel = *Parsed;
            return {};
        }
        if (Flag == "--build-mode")
        {
            INK_TRY_ASSIGN(const auto V, TakeVal());
            auto Parsed = drv::parseDriverBuildMode(V);
            if (!Parsed)
            {
                return std::unexpected(ink::core::makeDiagnostic<ink::core::DiagnosticKind::DriverInvalidArgument>({}, "--build-mode", "invalid build-mode '" + std::string(V) + "'"));
            }
            Plan.ProfileOptions.BuildModeValue = *Parsed;
            return {};
        }
        if (Flag == "--strip")
        {
            if (InlineVal.has_value())
            {
                if (*InlineVal == "true")
                {
                    Plan.ProfileOptions.StripSymbols = true;
                }
                else if (*InlineVal == "false")
                {
                    Plan.ProfileOptions.StripSymbols = false;
                }
                else
                {
                    return std::unexpected(ink::core::makeDiagnostic<ink::core::DiagnosticKind::DriverInvalidArgument>({}, "--strip", "expected true or false"));
                }
            }
            else
            {
                Plan.ProfileOptions.StripSymbols = true;
            }
            return {};
        }
        if (Flag == "--no-strip")
        {
            Plan.ProfileOptions.StripSymbols = false;
            return {};
        }
        if (Flag == "--config")
        {
            INK_TRY_ASSIGN(const auto Raw, TakeVal());
            const auto Eq = Raw.find('=');
            if (Eq == std::string_view::npos || Eq == 0U)
            {
                return std::unexpected(ink::core::makeDiagnostic<ink::core::DiagnosticKind::DriverInvalidConfigOverride>({}, "--config", "expected KEY=VALUE"));
            }
            const std::string Key(Raw.substr(0U, Eq));
            const std::string_view ValPart = Raw.substr(Eq + 1U);
            ws::ConfigValue Val;
            if (ValPart.starts_with("bool:"))
            {
                Val = (ValPart.substr(5U) == "true");
            }
            else if (ValPart.starts_with("int:"))
            {
                std::int64_t N = 0;
                const auto Sub = ValPart.substr(4U);
                const auto [EndPtr, Ec] = std::from_chars(Sub.data(), Sub.data() + Sub.size(), N);
                if (Ec != std::errc{} || EndPtr != Sub.data() + Sub.size())
                {
                    return std::unexpected(ink::core::makeDiagnostic<ink::core::DiagnosticKind::DriverInvalidConfigOverride>({}, "--config", "invalid int value"));
                }
                Val = N;
            }
            else if (ValPart.starts_with("str:"))
            {
                Val = std::string(ValPart.substr(4U));
            }
            else if (ValPart == "true" || ValPart == "false")
            {
                Val = (ValPart == "true");
            }
            else
            {
                std::int64_t N = 0;
                const auto [EndPtr, Ec] = std::from_chars(ValPart.data(), ValPart.data() + ValPart.size(), N);
                if (Ec == std::errc{} && EndPtr == ValPart.data() + ValPart.size() && !ValPart.empty())
                {
                    Val = N;
                }
                else
                {
                    Val = std::string(ValPart);
                }
            }
            Plan.ConfigOverrides.insert_or_assign(Key, std::move(Val));
            return {};
        }
        if (Flag == "--grant-comptime-abs-io")
        {
            INK_TRY_ASSIGN(const auto V, TakeVal());
            if (V.empty() || V == "*")
            {
                return std::unexpected(ink::core::makeDiagnostic<ink::core::DiagnosticKind::DriverInvalidArgument>({}, "--grant-comptime-abs-io", "wildcard or empty package name is forbidden"));
            }
            Plan.FileAccessGrants[std::string(V)].AllowComptimeAbsIo = true;
            return {};
        }
        if (Flag == "--grant-comptime-outside-io")
        {
            INK_TRY_ASSIGN(const auto V, TakeVal());
            if (V.empty() || V == "*")
            {
                return std::unexpected(ink::core::makeDiagnostic<ink::core::DiagnosticKind::DriverInvalidArgument>({}, "--grant-comptime-outside-io", "wildcard or empty package name is forbidden"));
            }
            Plan.FileAccessGrants[std::string(V)].AllowComptimeOutsideIo = true;
            return {};
        }
        if (Flag == "--limit")
        {
            INK_TRY_ASSIGN(const auto V, TakeVal());
            return Plan.LimitOverrides.parseAndAddOverride(V);
        }
        if (Flag == "-A" || Flag == "--allow" || Flag == "-W" || Flag == "--warn" || Flag == "-D" || Flag == "--deny")
        {
            INK_TRY_ASSIGN(const auto V, TakeVal());
            const auto Level = (Flag == "-A" || Flag == "--allow") ? ink::core::LintOverrideLevel::Allow : ((Flag == "-W" || Flag == "--warn") ? ink::core::LintOverrideLevel::Warn : ink::core::LintOverrideLevel::Deny);
            Plan.LintOverrides.push_back({std::string(V), Level});
            return {};
        }
        if (Flag == "--bin" && OutBinPkg != nullptr)
        {
            INK_TRY_ASSIGN(const auto V, TakeVal());
            *OutBinPkg = std::string(V);
            return {};
        }
        return std::unexpected(ink::core::makeDiagnostic<ink::core::DiagnosticKind::DriverInvalidArgument>({}, std::string(Flag), "unknown option"));
    }

    int runNewOrInit(bool IsInit, std::span<const std::string> Args, spdlog::logger& OutLog, spdlog::logger& ErrLog, CommonCliOptions& Common)
    {
        bool IsBin = false;
        bool IsLib = false;
        bool NoCore = false;
        std::string Vcs = "none";
        std::optional<std::string> ExplicitName;
        std::optional<std::string> TargetDirArg;
        std::optional<ink::core::Diagnostic> Err;

        for (std::size_t I = 0U; I < Args.size(); ++I)
        {
            if (parseCommonOption(Args, I, Common, Err))
            {
                if (Err)
                {
                    break;
                }
                continue;
            }
            const std::string_view Arg = Args[I];
            if (Arg == "--bin")
            {
                IsBin = true;
            }
            else if (Arg == "--lib")
            {
                IsLib = true;
            }
            else if (Arg == "--no-core")
            {
                NoCore = true;
            }
            else if (Arg == "--name" && I + 1U < Args.size())
            {
                ExplicitName = Args[++I];
            }
            else if (Arg.starts_with("--name="))
            {
                ExplicitName = std::string(Arg.substr(7U));
            }
            else if (Arg == "--vcs" && I + 1U < Args.size())
            {
                Vcs = Args[++I];
            }
            else if (Arg.starts_with("--vcs="))
            {
                Vcs = std::string(Arg.substr(6U));
            }
            else if (!Arg.starts_with('-') && !TargetDirArg.has_value())
            {
                TargetDirArg = std::string(Arg);
            }
            else
            {
                Err = ink::core::makeDiagnostic<ink::core::DiagnosticKind::DriverInvalidArgument>({}, std::string(Arg), "unexpected argument to " + std::string(IsInit ? "init" : "new"));
                break;
            }
        }
        if (Common.ShowHelp)
        {
            OutLog.info("Usage: ink {} [OPTIONS] {} [--lib|--bin] [--name <PKG>] [--no-core] [--vcs <git|none>]", IsInit ? "init" : "new", IsInit ? "[DIR]" : "<DIR>");
            return ToolExitCode::Success;
        }
        if (IsBin && IsLib)
        {
            Err = ink::core::makeDiagnostic<ink::core::DiagnosticKind::DriverInvalidArgument>({}, "--bin", "cannot combine --bin and --lib");
        }
        if (!Err && Vcs != "git" && Vcs != "none")
        {
            Err = ink::core::makeDiagnostic<ink::core::DiagnosticKind::DriverInvalidArgument>({}, "--vcs", "expected 'git' or 'none'");
        }
        if (!Err && !IsInit && !TargetDirArg.has_value())
        {
            Err = ink::core::makeDiagnostic<ink::core::DiagnosticKind::DriverMissingInput>({}, "ink new", "missing destination directory");
        }

        ink::core::SourceManager Sources;
        if (Err)
        {
            std::vector<ink::core::Diagnostic> Diags{*Err};
            emitDiagnostics(ErrLog, Sources, Diags, Common.ErrorStyle, Common.Color, false);
            return mergeBatchExitCode(Diags, false, true);
        }

        const fs::path Dir = TargetDirArg.has_value() ? fromUtf8Path(*TargetDirArg) : fs::current_path();
        std::error_code Ec;
        if (!IsInit && fs::exists(Dir, Ec) && !Ec)
        {
            std::vector<ink::core::Diagnostic> Diags{ink::core::makeDiagnostic<ink::core::DiagnosticKind::WorkspaceCacheIoFailed>({}, utf8Path(Dir), "destination directory already exists (use 'ink init' for existing directories)")};
            emitDiagnostics(ErrLog, Sources, Diags, Common.ErrorStyle, Common.Color, false);
            return ToolExitCode::InvocationFailed;
        }
        const std::string PkgName = ExplicitName.value_or(utf8Path(fs::absolute(Dir, Ec).lexically_normal().filename()));
        auto NormName = ws::normalizeWorkspaceKey(PkgName, false);
        if (!NormName || *NormName != PkgName || ws::isReservedStdPackageName(PkgName))
        {
            std::vector<ink::core::Diagnostic> Diags{ink::core::makeDiagnostic<ink::core::DiagnosticKind::WorkspaceManifestParseFailed>({}, utf8Path(Dir / "ink.toml"), "invalid package name '" + PkgName + "'")};
            emitDiagnostics(ErrLog, Sources, Diags, Common.ErrorStyle, Common.Color, false);
            return ToolExitCode::InvocationFailed;
        }

        fs::create_directories(Dir / "src", Ec);
        if (Ec)
        {
            std::vector<ink::core::Diagnostic> Diags{ink::core::makeDiagnostic<ink::core::DiagnosticKind::WorkspaceCacheIoFailed>({}, utf8Path(Dir), "failed to create package directory: " + Ec.message())};
            emitDiagnostics(ErrLog, Sources, Diags, Common.ErrorStyle, Common.Color, false);
            return ToolExitCode::InvocationFailed;
        }

        const fs::path ManifestPath = Dir / "ink.toml";
        if (fs::exists(ManifestPath, Ec) && !Ec)
        {
            std::vector<ink::core::Diagnostic> Diags{ink::core::makeDiagnostic<ink::core::DiagnosticKind::WorkspaceCacheIoFailed>({}, utf8Path(ManifestPath), "ink.toml already exists")};
            emitDiagnostics(ErrLog, Sources, Diags, Common.ErrorStyle, Common.Color, false);
            return ToolExitCode::InvocationFailed;
        }

        {
            std::ofstream Out(ManifestPath, std::ios::binary | std::ios::trunc);
            Out << "[package]\n";
            Out << "name = \"" << PkgName << "\"\n";
            Out << "version = \"0.1.0\"\n";
            Out << "kind = \"" << (IsBin ? "bin" : "lib") << "\"\n";
            if (NoCore)
            {
                Out << "no-core = true\n";
            }
        }
        {
            const fs::path ModPath = Dir / "src" / "mod.ink";
            if (!fs::exists(ModPath, Ec) || Ec)
            {
                std::ofstream Out(ModPath, std::ios::binary | std::ios::trunc);
                if (IsBin)
                {
                    Out << "func main() -> i32 {\n    return 0;\n}\n";
                }
                else
                {
                    Out << "public func answer() -> i32 {\n    return 42;\n}\n";
                }
            }
        }
        if (Vcs == "git")
        {
            std::ofstream Ignore(Dir / ".gitignore", std::ios::binary | std::ios::trunc);
            Ignore << "/target/\n";
        }
        OutLog.info("Created {} package '{}' at {}", IsBin ? "binary" : "library", PkgName, utf8Path(Dir));
        return ToolExitCode::Success;
    }

    int runPkgCommand(std::span<const std::string> Args, const std::optional<fs::path>& ExePath, spdlog::logger& OutLog, spdlog::logger& ErrLog, CommonCliOptions& Common)
    {
        ink::core::SourceManager Sources;
        if (Args.empty() || Args[0] == "-h" || Args[0] == "--help")
        {
            OutLog.info("Usage: ink pkg <add|remove|update|tree|vendor|publish> [OPTIONS]");
            return ToolExitCode::Success;
        }
        const std::string_view Sub = Args[0];
        const std::span<const std::string> SubArgs = Args.subspan(1U);

        if (Sub == "tree")
        {
            ws::BuildPlanOptions Plan;
            Plan.ExecutablePath = ExePath;
            Plan.WriteLockfile = false;
            bool HasRel = false;
            bool HasProf = false;
            bool Duplicates = false;
            std::optional<std::string> InvertPkg;
            std::optional<std::size_t> MaxDepth;
            std::string Format = "text";
            std::optional<ink::core::Diagnostic> Err;

            for (std::size_t I = 0U; I < SubArgs.size(); ++I)
            {
                if (parseCommonOption(SubArgs, I, Common, Err))
                {
                    if (Err)
                    {
                        break;
                    }
                    continue;
                }
                const std::string_view Arg = SubArgs[I];
                if (Arg == "--duplicates")
                {
                    Duplicates = true;
                }
                else if (Arg == "--invert" && I + 1U < SubArgs.size())
                {
                    InvertPkg = SubArgs[++I];
                }
                else if (Arg == "--depth" && I + 1U < SubArgs.size())
                {
                    std::size_t D = 0U;
                    const auto& S = SubArgs[++I];
                    const auto [End, Ec] = std::from_chars(S.data(), S.data() + S.size(), D);
                    if (Ec != std::errc{} || End != S.data() + S.size())
                    {
                        Err = ink::core::makeDiagnostic<ink::core::DiagnosticKind::DriverInvalidArgument>({}, "--depth", "invalid integer");
                        break;
                    }
                    MaxDepth = D;
                }
                else if (Arg == "--format" && I + 1U < SubArgs.size())
                {
                    Format = SubArgs[++I];
                }
                else
                {
                    auto Res = parseWorkspaceBuildOption(SubArgs, I, Plan, HasRel, HasProf);
                    if (!Res)
                    {
                        Err = std::move(Res.error());
                        break;
                    }
                }
            }
            if (Err)
            {
                std::vector<ink::core::Diagnostic> Diags{*Err};
                emitDiagnostics(ErrLog, Sources, Diags, Common.ErrorStyle, Common.Color, false);
                return mergeBatchExitCode(Diags, false, true);
            }
            const std::string Cwd = utf8Path(fs::current_path());
            auto GraphRes = ws::WorkspaceResolver::resolve(Cwd, Plan);
            if (!GraphRes)
            {
                std::vector<ink::core::Diagnostic> Diags{std::move(GraphRes.error())};
                emitDiagnostics(ErrLog, Sources, Diags, Common.ErrorStyle, Common.Color, false);
                return mergeBatchExitCode(Diags, false, true);
            }
            const auto& Graph = *GraphRes;
            if (Format == "json")
            {
                std::ostringstream Os;
                Os << "{\"packages\":[";
                for (std::size_t I = 0U; I < Graph.Nodes.size(); ++I)
                {
                    const auto& N = Graph.Nodes[I];
                    if (I > 0U)
                    {
                        Os << ",";
                    }
                    Os << "{\"name\":\"" << N.Manifest.Name << "\",\"version\":\"" << N.Manifest.Version.toString() << "\",\"deps\":[";
                    for (std::size_t J = 0U; J < N.DirectDepIndices.size(); ++J)
                    {
                        if (J > 0U)
                        {
                            Os << ",";
                        }
                        Os << "\"" << Graph.Nodes[N.DirectDepIndices[J]].Manifest.Name << "\"";
                    }
                    Os << "]}";
                }
                Os << "]}";
                OutLog.info("{}", Os.str());
                return ToolExitCode::Success;
            }

            (void)Duplicates;
            std::ostringstream Os;
            if (InvertPkg.has_value())
            {
                const auto StartOpt = Graph.findNode(*InvertPkg);
                if (!StartOpt.has_value())
                {
                    std::vector<ink::core::Diagnostic> Diags{ink::core::makeDiagnostic<ink::core::DiagnosticKind::WorkspaceDependencyResolutionFailed>({}, *InvertPkg, "package not found in workspace graph")};
                    emitDiagnostics(ErrLog, Sources, Diags, Common.ErrorStyle, Common.Color, false);
                    return ToolExitCode::CheckFailed;
                }
                auto PrintRev = [&](const auto& Self, std::uint32_t Idx, std::size_t Depth) -> void
                {
                    Os << std::string(Depth * 2U, ' ') << Graph.Nodes[Idx].Manifest.Name << " " << Graph.Nodes[Idx].Manifest.Version.toString() << "\n";
                    if (MaxDepth.has_value() && Depth >= *MaxDepth)
                    {
                        return;
                    }
                    for (const auto& Candidate : Graph.Nodes)
                    {
                        if (std::ranges::contains(Candidate.DirectDepIndices, Idx))
                        {
                            Self(Self, Candidate.NodeIndex, Depth + 1U);
                        }
                    }
                };
                PrintRev(PrintRev, *StartOpt, 0U);
            }
            else
            {
                auto PrintFwd = [&](const auto& Self, std::uint32_t Idx, std::size_t Depth) -> void
                {
                    const auto& N = Graph.Nodes[Idx];
                    Os << std::string(Depth * 2U, ' ') << N.Manifest.Name << " " << N.Manifest.Version.toString();
                    if (N.isPrebuilt())
                    {
                        Os << " (prebuilt)";
                    }
                    Os << "\n";
                    if (MaxDepth.has_value() && Depth >= *MaxDepth)
                    {
                        return;
                    }
                    for (const std::uint32_t DepIdx : N.DirectDepIndices)
                    {
                        Self(Self, DepIdx, Depth + 1U);
                    }
                };
                for (const std::uint32_t RootIdx : Graph.SelectedRootIndices)
                {
                    PrintFwd(PrintFwd, RootIdx, 0U);
                }
            }
            std::string Text = Os.str();
            if (!Text.empty() && Text.back() == '\n')
            {
                Text.pop_back();
            }
            OutLog.info("{}", Text);
            return ToolExitCode::Success;
        }

        if (Sub == "add" || Sub == "remove")
        {
            bool IsDev = false;
            bool DryRun = false;
            std::optional<std::string> SpecName;
            std::optional<std::string> LocalPath;
            std::optional<std::string> GitUrl;
            std::optional<std::string> GitRev;
            std::optional<std::string> MetaPath;
            std::optional<std::string> IndexPath;
            std::optional<std::string> VersionReq;
            bool Sysroot = false;
            bool NoDefaultFeats = false;
            std::vector<std::string> Feats;
            std::optional<std::string> ExplicitManifest;
            std::optional<ink::core::Diagnostic> Err;

            for (std::size_t I = 0U; I < SubArgs.size(); ++I)
            {
                if (parseCommonOption(SubArgs, I, Common, Err))
                {
                    if (Err)
                    {
                        break;
                    }
                    continue;
                }
                const std::string_view Arg = SubArgs[I];
                if (Arg == "--dev")
                {
                    IsDev = true;
                }
                else if (Arg == "--dry-run")
                {
                    DryRun = true;
                }
                else if (Arg == "--sysroot")
                {
                    Sysroot = true;
                }
                else if (Arg == "--no-default-features")
                {
                    NoDefaultFeats = true;
                }
                else if (Arg == "--path" && I + 1U < SubArgs.size())
                {
                    LocalPath = SubArgs[++I];
                }
                else if (Arg == "--git" && I + 1U < SubArgs.size())
                {
                    GitUrl = SubArgs[++I];
                }
                else if (Arg == "--rev" && I + 1U < SubArgs.size())
                {
                    GitRev = SubArgs[++I];
                }
                else if (Arg == "--meta" && I + 1U < SubArgs.size())
                {
                    MetaPath = SubArgs[++I];
                }
                else if (Arg == "--index" && I + 1U < SubArgs.size())
                {
                    IndexPath = SubArgs[++I];
                }
                else if (Arg == "--manifest-path" && I + 1U < SubArgs.size())
                {
                    ExplicitManifest = SubArgs[++I];
                }
                else if (Arg == "--features" && I + 1U < SubArgs.size())
                {
                    std::string_view Rest = SubArgs[++I];
                    while (!Rest.empty())
                    {
                        const auto Comma = Rest.find(',');
                        const auto Part = (Comma == std::string_view::npos) ? Rest : Rest.substr(0U, Comma);
                        if (!Part.empty())
                        {
                            Feats.emplace_back(Part);
                        }
                        if (Comma == std::string_view::npos)
                        {
                            break;
                        }
                        Rest.remove_prefix(Comma + 1U);
                    }
                }
                else if (!Arg.starts_with('-') && !SpecName.has_value())
                {
                    const auto At = Arg.find('@');
                    if (At != std::string_view::npos)
                    {
                        SpecName = std::string(Arg.substr(0U, At));
                        VersionReq = std::string(Arg.substr(At + 1U));
                    }
                    else
                    {
                        SpecName = std::string(Arg);
                    }
                }
                else
                {
                    Err = ink::core::makeDiagnostic<ink::core::DiagnosticKind::DriverInvalidArgument>({}, std::string(Arg), "unexpected argument to ink pkg " + std::string(Sub));
                    break;
                }
            }
            if (!Err && !SpecName.has_value())
            {
                Err = ink::core::makeDiagnostic<ink::core::DiagnosticKind::DriverMissingInput>({}, "ink pkg " + std::string(Sub), "missing package specification");
            }
            if (Err)
            {
                std::vector<ink::core::Diagnostic> Diags{*Err};
                emitDiagnostics(ErrLog, Sources, Diags, Common.ErrorStyle, Common.Color, false);
                return mergeBatchExitCode(Diags, false, true);
            }

            const std::string Cwd = utf8Path(fs::current_path());
            std::string ManifestPath;
            if (ExplicitManifest.has_value())
            {
                ManifestPath = *ExplicitManifest;
            }
            else
            {
                auto RootRes = ws::ManifestLoader::discoverWorkspaceRoot(Cwd);
                if (!RootRes)
                {
                    std::vector<ink::core::Diagnostic> Diags{std::move(RootRes.error())};
                    emitDiagnostics(ErrLog, Sources, Diags, Common.ErrorStyle, Common.Color, false);
                    return mergeBatchExitCode(Diags, false, true);
                }
                ManifestPath = utf8Path(fromUtf8Path(*RootRes) / "ink.toml");
            }

            std::ifstream In(fromUtf8Path(ManifestPath), std::ios::binary);
            if (!In.is_open())
            {
                std::vector<ink::core::Diagnostic> Diags{ink::core::makeDiagnostic<ink::core::DiagnosticKind::WorkspaceManifestParseFailed>({}, ManifestPath, "unable to open manifest")};
                emitDiagnostics(ErrLog, Sources, Diags, Common.ErrorStyle, Common.Color, false);
                return ToolExitCode::InvocationFailed;
            }
            std::string Original((std::istreambuf_iterator<char>(In)), std::istreambuf_iterator<char>());
            In.close();

            const std::string SectionHeader = IsDev ? "[dev-dependencies]" : "[dependencies]";
            const std::string KeyPrefix = (SpecName->find('.') != std::string::npos) ? ("\"" + *SpecName + "\"") : *SpecName;
            std::string Updated = Original;

            if (Sub == "add")
            {
                std::ostringstream Entry;
                Entry << KeyPrefix << " = { ";
                bool First = true;
                auto AddField = [&](std::string_view K, std::string_view V)
                {
                    if (!First)
                    {
                        Entry << ", ";
                    }
                    First = false;
                    Entry << K << " = " << V;
                };
                if (LocalPath.has_value())
                {
                    AddField("path", "\"" + *LocalPath + "\"");
                }
                else if (GitUrl.has_value())
                {
                    AddField("git", "\"" + *GitUrl + "\"");
                    if (GitRev.has_value())
                    {
                        AddField("rev", "\"" + *GitRev + "\"");
                    }
                }
                else if (MetaPath.has_value())
                {
                    AddField("meta", "\"" + *MetaPath + "\"");
                }
                else if (IndexPath.has_value())
                {
                    AddField("index", "\"" + *IndexPath + "\"");
                }
                else if (Sysroot)
                {
                    AddField("sysroot", "true");
                }
                if (VersionReq.has_value())
                {
                    AddField("version", "\"" + *VersionReq + "\"");
                }
                if (NoDefaultFeats)
                {
                    AddField("default-features", "false");
                }
                if (!Feats.empty())
                {
                    std::string FList = "[";
                    for (std::size_t J = 0U; J < Feats.size(); ++J)
                    {
                        if (J > 0U)
                        {
                            FList.append(", ");
                        }
                        FList.append("\"" + Feats[J] + "\"");
                    }
                    FList.push_back(']');
                    AddField("features", FList);
                }
                Entry << " }\n";

                const std::size_t SecPos = Updated.find(SectionHeader);
                if (SecPos == std::string::npos)
                {
                    if (!Updated.empty() && Updated.back() != '\n')
                    {
                        Updated.push_back('\n');
                    }
                    Updated.append("\n").append(SectionHeader).append("\n").append(Entry.str());
                }
                else
                {
                    std::size_t InsertPos = Updated.find('\n', SecPos);
                    InsertPos = (InsertPos == std::string::npos) ? Updated.size() : (InsertPos + 1U);
                    Updated.insert(InsertPos, Entry.str());
                }
            }
            else
            {
                // Remove line matching `KeyPrefix = ...` inside the target section.
                std::istringstream Lines(Original);
                std::ostringstream Out;
                std::string Line;
                bool InTargetSection = false;
                bool Removed = false;
                while (std::getline(Lines, Line))
                {
                    std::string Trimmed = Line;
                    if (!Trimmed.empty() && Trimmed.back() == '\r')
                    {
                        Trimmed.pop_back();
                    }
                    if (Trimmed.starts_with('['))
                    {
                        InTargetSection = (Trimmed == SectionHeader);
                    }
                    else if (InTargetSection && (Trimmed.starts_with(KeyPrefix + " ") || Trimmed.starts_with(KeyPrefix + "=")))
                    {
                        Removed = true;
                        continue;
                    }
                    Out << Trimmed << "\n";
                }
                if (!Removed)
                {
                    std::vector<ink::core::Diagnostic> Diags{ink::core::makeDiagnostic<ink::core::DiagnosticKind::WorkspaceDependencyResolutionFailed>({}, *SpecName, "dependency not found in " + SectionHeader)};
                    emitDiagnostics(ErrLog, Sources, Diags, Common.ErrorStyle, Common.Color, false);
                    return ToolExitCode::CheckFailed;
                }
                Updated = Out.str();
            }

            if (DryRun)
            {
                OutLog.info("Dry run: would update {}", ManifestPath);
                return ToolExitCode::Success;
            }
            {
                std::ofstream Out(fromUtf8Path(ManifestPath), std::ios::binary | std::ios::trunc);
                Out.write(Updated.data(), static_cast<std::streamsize>(Updated.size()));
            }
            ws::BuildPlanOptions Plan;
            Plan.ExplicitManifestPath = ManifestPath;
            Plan.ExecutablePath = ExePath;
            auto Resolved = ws::WorkspaceResolver::resolve(Cwd, Plan);
            if (!Resolved)
            {
                // Rollback manifest on validation/resolution failure.
                std::ofstream Out(fromUtf8Path(ManifestPath), std::ios::binary | std::ios::trunc);
                Out.write(Original.data(), static_cast<std::streamsize>(Original.size()));
                std::vector<ink::core::Diagnostic> Diags{std::move(Resolved.error())};
                emitDiagnostics(ErrLog, Sources, Diags, Common.ErrorStyle, Common.Color, false);
                return mergeBatchExitCode(Diags, false, true);
            }
            OutLog.info("{} dependency '{}' in {}", Sub == "add" ? "Added" : "Removed", *SpecName, ManifestPath);
            return ToolExitCode::Success;
        }

        if (Sub == "update")
        {
            ws::BuildPlanOptions Plan;
            Plan.ExecutablePath = ExePath;
            bool HasRel = false;
            bool HasProf = false;
            bool DryRun = false;
            std::optional<ink::core::Diagnostic> Err;
            for (std::size_t I = 0U; I < SubArgs.size(); ++I)
            {
                if (parseCommonOption(SubArgs, I, Common, Err))
                {
                    if (Err)
                    {
                        break;
                    }
                    continue;
                }
                const std::string_view Arg = SubArgs[I];
                if (Arg == "--dry-run")
                {
                    DryRun = true;
                    Plan.WriteLockfile = false;
                }
                else if (Arg == "--aggressive")
                {
                    Plan.ForceUpdateAll = true;
                }
                else if (!Arg.starts_with('-'))
                {
                    Plan.ForceUpdatePackages.emplace_back(Arg);
                }
                else
                {
                    auto Res = parseWorkspaceBuildOption(SubArgs, I, Plan, HasRel, HasProf);
                    if (!Res)
                    {
                        Err = std::move(Res.error());
                        break;
                    }
                }
            }
            if (Plan.ForceUpdatePackages.empty())
            {
                Plan.ForceUpdateAll = true;
            }
            if (Err)
            {
                std::vector<ink::core::Diagnostic> Diags{*Err};
                emitDiagnostics(ErrLog, Sources, Diags, Common.ErrorStyle, Common.Color, false);
                return mergeBatchExitCode(Diags, false, true);
            }
            auto Res = ws::WorkspaceResolver::resolve(utf8Path(fs::current_path()), Plan);
            if (!Res)
            {
                std::vector<ink::core::Diagnostic> Diags{std::move(Res.error())};
                emitDiagnostics(ErrLog, Sources, Diags, Common.ErrorStyle, Common.Color, false);
                return mergeBatchExitCode(Diags, false, true);
            }
            OutLog.info("{} lockfile for {} package(s)", DryRun ? "Would update" : "Updated", Res->Nodes.size());
            return ToolExitCode::Success;
        }

        if (Sub == "vendor")
        {
            ws::BuildPlanOptions Plan;
            Plan.ExecutablePath = ExePath;
            Plan.WriteLockfile = false;
            bool HasRel = false;
            bool HasProf = false;
            bool NoDelete = false;
            std::string VendorDir = "vendor";
            std::optional<ink::core::Diagnostic> Err;
            for (std::size_t I = 0U; I < SubArgs.size(); ++I)
            {
                if (parseCommonOption(SubArgs, I, Common, Err))
                {
                    if (Err)
                    {
                        break;
                    }
                    continue;
                }
                const std::string_view Arg = SubArgs[I];
                if (Arg == "--no-delete")
                {
                    NoDelete = true;
                }
                else if (!Arg.starts_with('-'))
                {
                    VendorDir = std::string(Arg);
                }
                else
                {
                    auto Res = parseWorkspaceBuildOption(SubArgs, I, Plan, HasRel, HasProf);
                    if (!Res)
                    {
                        Err = std::move(Res.error());
                        break;
                    }
                }
            }
            if (Err)
            {
                std::vector<ink::core::Diagnostic> Diags{*Err};
                emitDiagnostics(ErrLog, Sources, Diags, Common.ErrorStyle, Common.Color, false);
                return mergeBatchExitCode(Diags, false, true);
            }
            auto GraphRes = ws::WorkspaceResolver::resolve(utf8Path(fs::current_path()), Plan);
            if (!GraphRes)
            {
                std::vector<ink::core::Diagnostic> Diags{std::move(GraphRes.error())};
                emitDiagnostics(ErrLog, Sources, Diags, Common.ErrorStyle, Common.Color, false);
                return mergeBatchExitCode(Diags, false, true);
            }
            const fs::path OutDir = fromUtf8Path(VendorDir);
            std::error_code Ec;
            if (!NoDelete && fs::exists(OutDir, Ec) && !Ec)
            {
                fs::remove_all(OutDir, Ec);
            }
            fs::create_directories(OutDir, Ec);
            std::size_t Count = 0U;
            for (const auto& Node : GraphRes->Nodes)
            {
                if (Node.IsSelectedRoot || Node.Origin == ws::PackageOriginKind::Sysroot)
                {
                    continue;
                }
                const fs::path Dest = OutDir / fromUtf8Path(Node.Manifest.Name);
                fs::create_directories(Dest, Ec);
                if (!Node.isPrebuilt())
                {
                    fs::copy(fromUtf8Path(Node.Manifest.RootDir), Dest, fs::copy_options::recursive | fs::copy_options::overwrite_existing, Ec);
                }
                else
                {
                    fs::copy_file(fromUtf8Path(*Node.PrebuiltInkMetaPath), Dest / fromUtf8Path(*Node.PrebuiltInkMetaPath).filename(), fs::copy_options::overwrite_existing, Ec);
                }
                ++Count;
            }
            OutLog.info("Vendored {} external package(s) into {}", Count, utf8Path(OutDir));
            return ToolExitCode::Success;
        }

        if (Sub == "publish")
        {
            ws::PrebuiltPublishOptions PubOpts;
            PubOpts.BuildOptions.ExecutablePath = ExePath;
            bool HasRel = false;
            bool HasProf = false;
            std::optional<ink::core::Diagnostic> Err;
            for (std::size_t I = 0U; I < SubArgs.size(); ++I)
            {
                if (parseCommonOption(SubArgs, I, Common, Err))
                {
                    if (Err)
                    {
                        break;
                    }
                    continue;
                }
                const std::string_view Arg = SubArgs[I];
                if (Arg == "--dry-run")
                {
                    PubOpts.DryRun = true;
                }
                else if (Arg == "--allow-dirty")
                {
                    continue;
                }
                else if (Arg == "--registry" && I + 1U < SubArgs.size())
                {
                    PubOpts.RemoteRegistryUrl = SubArgs[++I];
                }
                else if (Arg.starts_with("--registry="))
                {
                    PubOpts.RemoteRegistryUrl = std::string(Arg.substr(11U));
                }
                else if (Arg == "--prebuilt-target" && I + 1U < SubArgs.size())
                {
                    PubOpts.PrebuiltTargetTriple = SubArgs[++I];
                    PubOpts.BuildOptions.TargetSpec.Triple = *PubOpts.PrebuiltTargetTriple;
                }
                else if (Arg.starts_with("--prebuilt-target="))
                {
                    PubOpts.PrebuiltTargetTriple = std::string(Arg.substr(18U));
                    PubOpts.BuildOptions.TargetSpec.Triple = *PubOpts.PrebuiltTargetTriple;
                }
                else if (Arg == "--output-dir" && I + 1U < SubArgs.size())
                {
                    PubOpts.OutputDir = SubArgs[++I];
                }
                else if (Arg.starts_with("--output-dir="))
                {
                    PubOpts.OutputDir = std::string(Arg.substr(13U));
                }
                else
                {
                    auto Res = parseWorkspaceBuildOption(SubArgs, I, PubOpts.BuildOptions, HasRel, HasProf);
                    if (!Res)
                    {
                        Err = std::move(Res.error());
                        break;
                    }
                }
            }
            if (Err)
            {
                std::vector<ink::core::Diagnostic> Diags{*Err};
                emitDiagnostics(ErrLog, Sources, Diags, Common.ErrorStyle, Common.Color, false);
                return mergeBatchExitCode(Diags, false, true);
            }
            if (PubOpts.DryRun)
            {
                PubOpts.BuildOptions.WriteLockfile = false;
            }
            auto GraphRes = ws::WorkspaceResolver::resolve(utf8Path(fs::current_path()), PubOpts.BuildOptions);
            if (!GraphRes)
            {
                std::vector<ink::core::Diagnostic> Diags{std::move(GraphRes.error())};
                emitDiagnostics(ErrLog, Sources, Diags, Common.ErrorStyle, Common.Color, false);
                return mergeBatchExitCode(Diags, false, true);
            }
            if (PubOpts.OutputDir.empty() && !PubOpts.DryRun)
            {
                PubOpts.OutputDir = utf8Path(fromUtf8Path(GraphRes->RootSpec.WorkspaceRootDir) / "target" / "publish");
            }
            ink::core::CollectingDiagnosticConsumer Collector;
            ink::core::DiagnosticEngine DiagEngine(Sources);
            ink::core::ScopedDiagnosticConsumer SubDiag(DiagEngine, Collector);
            auto PubRes = ws::PrebuiltPackager::publish(*GraphRes, PubOpts, DiagEngine);
            auto Diags = Collector.takeDiagnostics();
            if (!PubRes)
            {
                Diags.push_back(std::move(PubRes.error()));
                emitDiagnostics(ErrLog, Sources, Diags, Common.ErrorStyle, Common.Color, false);
                return mergeBatchExitCode(Diags, false, true);
            }
            emitDiagnostics(ErrLog, Sources, Diags, Common.ErrorStyle, Common.Color, false);
            OutLog.info("{} {} package(s)", PubOpts.DryRun ? "Dry-run validated" : "Published", PubRes->Artifacts.size());
            return ToolExitCode::Success;
        }

        std::vector<ink::core::Diagnostic> Diags{ink::core::makeDiagnostic<ink::core::DiagnosticKind::DriverInvalidArgument>({}, std::string(Sub), "unknown 'ink pkg' subcommand")};
        emitDiagnostics(ErrLog, Sources, Diags, Common.ErrorStyle, Common.Color, false);
        return ToolExitCode::InvocationFailed;
    }

    int runCleanCommand(std::span<const std::string> Args, spdlog::logger& OutLog, spdlog::logger& ErrLog, CommonCliOptions& Common)
    {
        ink::core::SourceManager Sources;
        std::optional<std::string> OnlyPkg;
        std::optional<std::string> OnlyTriple;
        std::optional<std::string> TargetDirOverride;
        std::optional<std::string> ManifestOverride;
        bool CleanDoc = false;
        bool GcOnly = false;
        std::optional<ink::core::Diagnostic> Err;

        for (std::size_t I = 0U; I < Args.size(); ++I)
        {
            if (parseCommonOption(Args, I, Common, Err))
            {
                if (Err)
                {
                    break;
                }
                continue;
            }
            const std::string_view Arg = Args[I];
            if ((Arg == "-p" || Arg == "--package") && I + 1U < Args.size())
            {
                OnlyPkg = Args[++I];
            }
            else if (Arg == "--target" && I + 1U < Args.size())
            {
                OnlyTriple = Args[++I];
            }
            else if (Arg == "--target-dir" && I + 1U < Args.size())
            {
                TargetDirOverride = Args[++I];
            }
            else if (Arg == "--manifest-path" && I + 1U < Args.size())
            {
                ManifestOverride = Args[++I];
            }
            else if (Arg == "--doc")
            {
                CleanDoc = true;
            }
            else if (Arg == "--gc-only")
            {
                GcOnly = true;
            }
            else
            {
                Err = ink::core::makeDiagnostic<ink::core::DiagnosticKind::DriverInvalidArgument>({}, std::string(Arg), "unknown option to 'ink clean'");
                break;
            }
        }
        if (Common.ShowHelp)
        {
            OutLog.info("Usage: ink clean [-p <PKG>] [--target <TRIPLE>] [--doc] [--gc-only] [--target-dir <DIR>]");
            return ToolExitCode::Success;
        }
        if (Err)
        {
            std::vector<ink::core::Diagnostic> Diags{*Err};
            emitDiagnostics(ErrLog, Sources, Diags, Common.ErrorStyle, Common.Color, false);
            return mergeBatchExitCode(Diags, false, true);
        }

        std::string TargetDir;
        if (TargetDirOverride.has_value())
        {
            TargetDir = *TargetDirOverride;
        }
        else if (auto EnvDir = readEnvVar("INK_TARGET_DIR"); EnvDir.has_value())
        {
            TargetDir = std::move(*EnvDir);
        }
        else
        {
            std::string RootDir;
            if (ManifestOverride.has_value())
            {
                RootDir = utf8Path(fromUtf8Path(*ManifestOverride).parent_path());
            }
            else
            {
                auto Disc = ws::ManifestLoader::discoverWorkspaceRoot(utf8Path(fs::current_path()));
                if (!Disc)
                {
                    std::vector<ink::core::Diagnostic> Diags{std::move(Disc.error())};
                    emitDiagnostics(ErrLog, Sources, Diags, Common.ErrorStyle, Common.Color, false);
                    return mergeBatchExitCode(Diags, false, true);
                }
                RootDir = std::move(*Disc);
            }
            TargetDir = utf8Path(fromUtf8Path(RootDir) / "target");
        }

        if (CleanDoc)
        {
            std::error_code Ec;
            fs::remove_all(fromUtf8Path(TargetDir) / "doc", Ec);
            return ToolExitCode::Success;
        }

        ws::ArtifactCacheStore Cache(TargetDir);
        if (GcOnly)
        {
            auto Reclaimed = Cache.gcUnreferencedGenerations();
            if (!Reclaimed)
            {
                std::vector<ink::core::Diagnostic> Diags{std::move(Reclaimed.error())};
                emitDiagnostics(ErrLog, Sources, Diags, Common.ErrorStyle, Common.Color, false);
                return mergeBatchExitCode(Diags, false, true);
            }
            OutLog.info("Reclaimed {} unreferenced generation artifact(s)", *Reclaimed);
            return ToolExitCode::Success;
        }

        auto Cleaned = Cache.clean(OnlyPkg, OnlyTriple);
        if (!Cleaned)
        {
            std::vector<ink::core::Diagnostic> Diags{std::move(Cleaned.error())};
            emitDiagnostics(ErrLog, Sources, Diags, Common.ErrorStyle, Common.Color, false);
            return mergeBatchExitCode(Diags, false, true);
        }
        return ToolExitCode::Success;
    }

    int runBuildCheckOrRun(std::string_view Cmd, std::span<const std::string> Args, const std::optional<fs::path>& ExePath, spdlog::logger& OutLog, spdlog::logger& ErrLog, CommonCliOptions& Common)
    {
        ws::BuildPlanOptions Plan;
        Plan.ExecutablePath = ExePath;
        Plan.CheckOnly = (Cmd == "check");
        bool HasRel = false;
        bool HasProf = false;
        std::optional<std::string> RunBinPkg;
        std::vector<std::string> AppArgs;
        std::optional<ink::core::Diagnostic> Err;

        for (std::size_t I = 0U; I < Args.size(); ++I)
        {
            if (Cmd == "run" && Args[I] == "--")
            {
                for (std::size_t J = I + 1U; J < Args.size(); ++J)
                {
                    AppArgs.push_back(Args[J]);
                }
                break;
            }
            if (parseCommonOption(Args, I, Common, Err))
            {
                if (Err)
                {
                    break;
                }
                continue;
            }
            auto Res = parseWorkspaceBuildOption(Args, I, Plan, HasRel, HasProf, Cmd == "run" ? &RunBinPkg : nullptr);
            if (!Res)
            {
                Err = std::move(Res.error());
                break;
            }
        }

        if (Common.ShowHelp)
        {
            OutLog.info("Usage: ink {} [OPTIONS]{}", Cmd, Cmd == "run" ? " [-- <APP_ARGS...>]" : "");
            return ToolExitCode::Success;
        }

        ink::core::SourceManager DeliverySources;
        const bool StructuredDiag = (Common.ErrorStyle == ink::core::DiagnosticOutputStyle::JsonLines || Common.ErrorStyle == ink::core::DiagnosticOutputStyle::Sarif210);
        if (!Err && StructuredDiag && (Common.Verbose || Plan.Timings) && !Common.LogFile.has_value())
        {
            Err = ink::core::makeDiagnostic<ink::core::DiagnosticKind::DriverInvalidArgument>({}, "--error-format", "structured diagnostics with --verbose or --timings require --log-file");
        }
        if (Err)
        {
            std::vector<ink::core::Diagnostic> Diags{*Err};
            emitDiagnostics(ErrLog, DeliverySources, Diags, Common.ErrorStyle, Common.Color, false);
            return mergeBatchExitCode(Diags, false, true);
        }

        if (RunBinPkg.has_value() && Plan.SelectedPackages.empty() && !Plan.AllWorkspaceMembers)
        {
            Plan.SelectedPackages.push_back(*RunBinPkg);
        }

        const std::string Cwd = utf8Path(fs::current_path());
        auto GraphRes = ws::WorkspaceResolver::resolve(Cwd, Plan);
        if (!GraphRes)
        {
            std::vector<ink::core::Diagnostic> Diags{std::move(GraphRes.error())};
            emitDiagnostics(ErrLog, DeliverySources, Diags, Common.ErrorStyle, Common.Color, false);
            return mergeBatchExitCode(Diags, false, true);
        }
        const auto& Graph = *GraphRes;

        std::string TargetDir = Plan.TargetDir;
        if (TargetDir.empty())
        {
            if (auto EnvDir = readEnvVar("INK_TARGET_DIR"); EnvDir.has_value())
            {
                TargetDir = std::move(*EnvDir);
            }
            else
            {
                TargetDir = utf8Path(fromUtf8Path(Graph.RootSpec.WorkspaceRootDir) / "target");
            }
        }

        ws::ArtifactCacheStore Cache(TargetDir);
        ink::core::CollectingDiagnosticConsumer Collector;
        ink::core::DiagnosticEngine DiagEngine(DeliverySources);
        ink::core::ScopedDiagnosticConsumer SubDiag(DiagEngine, Collector);

        ws::ParallelBuildScheduler Scheduler(Graph, Cache, DeliverySources, DiagEngine);
        auto ExecRes = Scheduler.execute(Plan);
        auto Diags = Collector.takeDiagnostics();

        if (!ExecRes)
        {
            Diags.push_back(std::move(ExecRes.error()));
            emitDiagnostics(ErrLog, DeliverySources, Diags, Common.ErrorStyle, Common.Color, false);
            return mergeBatchExitCode(Diags, false, true);
        }

        bool AnyFailed = false;
        for (const auto& Outcome : ExecRes->Outcomes)
        {
            if (!Outcome.Succeeded)
            {
                AnyFailed = true;
            }
        }
        emitDiagnostics(ErrLog, DeliverySources, Diags, Common.ErrorStyle, Common.Color, ExecRes->Cancelled);

        // Emit timings to log file (or stderr in human mode).
        if (Plan.Timings)
        {
            std::shared_ptr<spdlog::logger> LogSink;
            if (Common.LogFile.has_value())
            {
                auto FileSink = std::make_shared<spdlog::sinks::basic_file_sink_mt>(*Common.LogFile, true);
                LogSink = std::make_shared<spdlog::logger>("ink_timings", FileSink);
                LogSink->set_pattern("%v");
            }
            auto& TargetLogger = LogSink != nullptr ? *LogSink : ErrLog;
            for (const auto& Outcome : ExecRes->Outcomes)
            {
                TargetLogger.info("timing {} ({}): {} us{}", Outcome.PackageName, Outcome.IsExecutableRoot ? "bin" : "lib", Outcome.DurationMicros, Outcome.ReusedFromCache ? " [cached]" : "");
            }
        }

        const int BuildExit = mergeBatchExitCode(Diags, ExecRes->Cancelled, AnyFailed);
        if (BuildExit != ToolExitCode::Success || Cmd != "run")
        {
            return BuildExit;
        }

        // Locate executable artifact for `ink run`.
        std::vector<const ws::PackageBuildOutcome*> BinOutcomes;
        for (const auto& Outcome : ExecRes->Outcomes)
        {
            if (Outcome.Succeeded && Outcome.IsExecutableRoot && Outcome.FinalLinkedArtifactPath.has_value())
            {
                if (!RunBinPkg.has_value() || Outcome.PackageName == *RunBinPkg)
                {
                    BinOutcomes.push_back(&Outcome);
                }
            }
        }
        if (BinOutcomes.size() != 1U)
        {
            const std::string Msg = BinOutcomes.empty() ? "no executable binary target selected to run" : "multiple binary targets found; specify --bin <PKG>";
            std::vector<ink::core::Diagnostic> RunDiags{ink::core::makeDiagnostic<ink::core::DiagnosticKind::DriverMissingInput>({}, "ink run", Msg)};
            emitDiagnostics(ErrLog, DeliverySources, RunDiags, Common.ErrorStyle, Common.Color, false);
            return ToolExitCode::InvocationFailed;
        }

        auto ChildExit = spawnAndWaitProcess(fromUtf8Path(*BinOutcomes.front()->FinalLinkedArtifactPath), AppArgs, "ink run");
        if (!ChildExit)
        {
            std::vector<ink::core::Diagnostic> RunDiags{std::move(ChildExit.error())};
            emitDiagnostics(ErrLog, DeliverySources, RunDiags, Common.ErrorStyle, Common.Color, false);
            return ToolExitCode::InvocationFailed;
        }
        return *ChildExit;
    }

    int dispatchSiblingSubtool(std::string_view Subcommand, std::span<const std::string> ForwardArgs, const std::optional<fs::path>& ExePath, spdlog::logger& ErrLog, const CommonCliOptions& Common)
    {
        const std::string ToolExeBase = "ink-" + std::string(Subcommand);
#if defined(_WIN32)
        const std::string ToolExeName = ToolExeBase + ".exe";
#else
        const std::string ToolExeName = ToolExeBase;
#endif
        ink::core::SourceManager Sources;
        if (!ExePath.has_value() || ExePath->empty())
        {
            std::vector<ink::core::Diagnostic> Diags{ink::core::makeDiagnostic<ink::core::DiagnosticKind::WorkspaceSubtoolNotFound>({}, ToolExeBase, "unable to determine ink executable directory")};
            emitDiagnostics(ErrLog, Sources, Diags, Common.ErrorStyle, Common.Color, false);
            return ToolExitCode::InvocationFailed;
        }
        const fs::path Candidate = ExePath->parent_path() / fromUtf8Path(ToolExeName);
        std::error_code Ec;
        if (!fs::is_regular_file(Candidate, Ec) || Ec)
        {
            std::vector<ink::core::Diagnostic> Diags{ink::core::makeDiagnostic<ink::core::DiagnosticKind::WorkspaceSubtoolNotFound>({}, ToolExeBase, "expected sibling executable at '" + utf8Path(Candidate) + "'")};
            emitDiagnostics(ErrLog, Sources, Diags, Common.ErrorStyle, Common.Color, false);
            return ToolExitCode::InvocationFailed;
        }
        auto ExitRes = spawnAndWaitProcess(Candidate, ForwardArgs, ToolExeBase);
        if (!ExitRes)
        {
            std::vector<ink::core::Diagnostic> Diags{std::move(ExitRes.error())};
            emitDiagnostics(ErrLog, Sources, Diags, Common.ErrorStyle, Common.Color, false);
            return ToolExitCode::InvocationFailed;
        }
        return *ExitRes;
    }

    int dispatchFmtSubtool(std::span<const std::string> SubArgs, const std::optional<fs::path>& ExePath, spdlog::logger& ErrLog, const CommonCliOptions& Common)
    {
        bool HasExplicitPath = false;
        bool PassThrough = false;
        std::vector<std::string> SelectedPackages;
        std::vector<std::string> ForwardArgs;
        ForwardArgs.reserve(SubArgs.size());

        auto TakesValue = [](std::string_view Flag) -> bool
        {
            return Flag == "--config" || Flag == "--range" || Flag == "--indent-width" || Flag == "--max-width" || Flag == "--brace-style" || Flag == "--error-format" || Flag == "--color" || Flag == "--log-file";
        };

        for (std::size_t I = 0U; I < SubArgs.size(); ++I)
        {
            const std::string& Arg = SubArgs[I];
            if (Arg == "--stdin" || Arg == "-h" || Arg == "--help" || Arg == "-V" || Arg == "--version")
            {
                PassThrough = true;
                ForwardArgs.push_back(Arg);
                continue;
            }
            if ((Arg == "-p" || Arg == "--package") && I + 1U < SubArgs.size())
            {
                SelectedPackages.push_back(SubArgs[++I]);
                continue;
            }
            if (Arg.starts_with("--package="))
            {
                SelectedPackages.push_back(Arg.substr(10U));
                continue;
            }
            if (Arg == "--workspace" || Arg == "--all")
            {
                continue;
            }
            if (Arg.starts_with('-'))
            {
                ForwardArgs.push_back(Arg);
                if (TakesValue(Arg) && I + 1U < SubArgs.size())
                {
                    ForwardArgs.push_back(SubArgs[++I]);
                }
                continue;
            }
            HasExplicitPath = true;
            ForwardArgs.push_back(Arg);
        }

        if (!PassThrough && !HasExplicitPath)
        {
            const std::string Cwd = utf8Path(fs::current_path());
            if (auto RootDir = ws::ManifestLoader::discoverWorkspaceRoot(Cwd); RootDir.has_value())
            {
                if (auto WsSpec = ws::ManifestLoader::loadWorkspaceManifest(utf8Path(fromUtf8Path(*RootDir) / "ink.toml")); WsSpec.has_value())
                {
                    std::vector<std::string> MemberRoots;
                    if (!WsSpec->MemberRelativeDirs.empty())
                    {
                        for (const auto& MemberRel : WsSpec->MemberRelativeDirs)
                        {
                            MemberRoots.push_back(utf8Path((fromUtf8Path(*RootDir) / fromUtf8Path(MemberRel)).lexically_normal()));
                        }
                    }
                    else if (WsSpec->RootPackage.has_value())
                    {
                        MemberRoots.push_back(*RootDir);
                    }

                    for (const auto& MemberDir : MemberRoots)
                    {
                        auto PkgRes = ws::ManifestLoader::loadPackageManifest(utf8Path(fromUtf8Path(MemberDir) / "ink.toml"), &*WsSpec);
                        if (!PkgRes)
                        {
                            continue;
                        }
                        if (!SelectedPackages.empty() && !std::ranges::contains(SelectedPackages, PkgRes->Name))
                        {
                            continue;
                        }
                        auto Disc = ws::PackageSourceDiscovery::discoverAllForPackage(*PkgRes, true, true, false);
                        if (!Disc)
                        {
                            continue;
                        }
                        for (const auto& Src : Disc->SourceFiles)
                        {
                            ForwardArgs.push_back(Src);
                        }
                        for (const auto& TestFile : Disc->IntegrationSourceFiles)
                        {
                            ForwardArgs.push_back(TestFile);
                        }
                    }
                }
            }
        }

        return dispatchSiblingSubtool("fmt", ForwardArgs, ExePath, ErrLog, Common);
    }
} // namespace

int main(int Argc, char** Argv)
{
    auto StdoutSink = std::make_shared<spdlog::sinks::stdout_sink_mt>();
    auto StderrSink = std::make_shared<spdlog::sinks::stderr_sink_mt>();
    spdlog::logger OutLog("ink_stdout", StdoutSink);
    spdlog::logger ErrLog("ink_stderr", StderrSink);
    OutLog.set_pattern("%v");
    ErrLog.set_pattern("%v");
    OutLog.set_level(spdlog::level::info);
    ErrLog.set_level(spdlog::level::info);

    const auto Collected = collectUtf8Arguments(Argc, Argv);
    if (!Collected || Collected->empty())
    {
        ErrLog.info("error: failed to decode command-line arguments as UTF-8");
        return ToolExitCode::InvocationFailed;
    }
    const auto ExePath = resolveExecutablePath((*Collected)[0]);

    // Expand @<FILE> response files while preserving `--` passthrough boundaries (for `ink run -- ...` and subtools).
    std::vector<std::string_view> RawViews;
    RawViews.reserve(Collected->size() > 1U ? Collected->size() - 1U : 0U);
    for (std::size_t I = 1U; I < Collected->size(); ++I)
    {
        RawViews.emplace_back((*Collected)[I]);
    }
    auto Expanded = drv::ResponseFileExpander::expand(RawViews, [](std::string_view Token) -> bool
                                                      {
                                                          return Token == "--";
                                                      });
    if (!Expanded)
    {
        ink::core::SourceManager Sources;
        std::vector<ink::core::Diagnostic> Diags{std::move(Expanded.error())};
        emitDiagnostics(ErrLog, Sources, Diags, ink::core::DiagnosticOutputStyle::Human, ink::core::ColorPolicy::Auto, false);
        return ToolExitCode::InvocationFailed;
    }

    CommonCliOptions Common;
    std::optional<ink::core::Diagnostic> TopErr;
    std::size_t SubIdx = 0U;
    while (SubIdx < Expanded->size() && (*Expanded)[SubIdx].starts_with('-'))
    {
        if (parseCommonOption(*Expanded, SubIdx, Common, TopErr))
        {
            if (TopErr)
            {
                break;
            }
            ++SubIdx;
            continue;
        }
        TopErr = ink::core::makeDiagnostic<ink::core::DiagnosticKind::DriverInvalidArgument>({}, (*Expanded)[SubIdx], "unknown top-level option");
        break;
    }

    if (TopErr)
    {
        ink::core::SourceManager Sources;
        std::vector<ink::core::Diagnostic> Diags{*TopErr};
        emitDiagnostics(ErrLog, Sources, Diags, Common.ErrorStyle, Common.Color, false);
        return ToolExitCode::InvocationFailed;
    }
    if (Common.ShowVersion && SubIdx >= Expanded->size())
    {
        OutLog.info("ink {}", ink::core::DefaultInkVersion.toString());
        return ToolExitCode::Success;
    }
    if (Common.ShowHelp || SubIdx >= Expanded->size())
    {
        OutLog.info("{}", buildInkHelpText());
        return ToolExitCode::Success;
    }

    const std::string_view Subcmd = (*Expanded)[SubIdx];
    const std::span<const std::string> SubArgs(Expanded->data() + SubIdx + 1U, Expanded->size() - (SubIdx + 1U));

    if (Subcmd == "new")
    {
        return runNewOrInit(false, SubArgs, OutLog, ErrLog, Common);
    }
    if (Subcmd == "init")
    {
        return runNewOrInit(true, SubArgs, OutLog, ErrLog, Common);
    }
    if (Subcmd == "build" || Subcmd == "check" || Subcmd == "run")
    {
        return runBuildCheckOrRun(Subcmd, SubArgs, ExePath, OutLog, ErrLog, Common);
    }
    if (Subcmd == "pkg")
    {
        return runPkgCommand(SubArgs, ExePath, OutLog, ErrLog, Common);
    }
    if (Subcmd == "clean")
    {
        return runCleanCommand(SubArgs, OutLog, ErrLog, Common);
    }

    if (Subcmd == "fmt")
    {
        return dispatchFmtSubtool(SubArgs, ExePath, ErrLog, Common);
    }

    static constexpr std::string_view DispatchedSubtools[] = {
        "test",
        "lint",
        "doc",
        "meta",
        "ffi",
        "demangle",
        "lsp",
        "link",
    };
    if (std::ranges::contains(DispatchedSubtools, Subcmd))
    {
        return dispatchSiblingSubtool(Subcmd, SubArgs, ExePath, ErrLog, Common);
    }

    ink::core::SourceManager Sources;
    std::vector<ink::core::Diagnostic> Diags{ink::core::makeDiagnostic<ink::core::DiagnosticKind::DriverInvalidArgument>({}, std::string(Subcmd), "unknown ink subcommand")};
    emitDiagnostics(ErrLog, Sources, Diags, Common.ErrorStyle, Common.Color, false);
    return ToolExitCode::InvocationFailed;
}
