#include "ink/core/config/request_config.h"
#include "ink/core/diagnostic/diagnostic.h"
#include "ink/core/diagnostic/structured_diagnostic_formatter.h"
#include "ink/core/diagnostic/tool_exit_code.h"
#include "ink/core/source/source_manager.h"
#include "ink/core/support/hex.h"
#include "ink/core/support/native_path.h"
#include "ink/core/support/version.h"
#include "ink/toolchain/manager/sysroot_installer.h"
#include "ink/toolchain/manager/toolchain_registry.h"

#include <spdlog/logger.h>
#include <spdlog/sinks/stdout_sinks.h>

#include <algorithm>
#include <array>
#include <filesystem>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <shellapi.h>
#endif

namespace
{
    namespace fs = std::filesystem;
    namespace mgr = ink::toolchain::manager;

    using ink::core::ColorPolicy;
    using ink::core::Diagnostic;
    using ink::core::DiagnosticOutputStyle;
    using ink::core::ToolExitCode;

    std::string utf8Path(const fs::path& Path)
    {
        const auto U8 = Path.u8string();
        std::string S(reinterpret_cast<const char*>(U8.data()), U8.size());
        std::replace(S.begin(), S.end(), '\\', '/');
        return S;
    }

    std::vector<std::string> collectArgs(int Argc, char** Argv)
    {
        std::vector<std::string> Out;
#if defined(_WIN32)
        static_cast<void>(Argc);
        static_cast<void>(Argv);
        int WideArgc = 0;
        if (LPWSTR* WideArgv = CommandLineToArgvW(GetCommandLineW(), &WideArgc); WideArgv != nullptr)
        {
            for (int I = 0; I < WideArgc; ++I)
            {
                const int Need = WideCharToMultiByte(CP_UTF8, 0, WideArgv[I], -1, nullptr, 0, nullptr, nullptr);
                if (Need > 0)
                {
                    std::string S(static_cast<std::size_t>(Need - 1), '\0');
                    WideCharToMultiByte(CP_UTF8, 0, WideArgv[I], -1, S.data(), Need, nullptr, nullptr);
                    Out.push_back(std::move(S));
                }
            }
            LocalFree(WideArgv);
            return Out;
        }
#endif
        for (int I = 0; I < Argc; ++I)
        {
            Out.emplace_back(Argv[I] != nullptr ? Argv[I] : "");
        }
        return Out;
    }

    std::string buildHelpText()
    {
        return "Usage: inkup <toolchain|default|target|component|override|show|which> [OPTIONS]\n"
               "Subcommands:\n"
               "  toolchain install <VER> [--from <DIR>] [--sha256 <HEX>] [--profile <minimal|default|complete>] [--no-self-update]\n"
               "  toolchain uninstall <VER>\n"
               "  toolchain list\n"
               "  default <VER>\n"
               "  override set <VER> [--path <DIR>]\n"
               "  override unset [--path <DIR>]\n"
               "  override list\n"
               "  target add <TRIPLE> [--toolchain <VER>] [--from <PATH>] [--sha256 <HEX>]\n"
               "  target remove <TRIPLE> [--toolchain <VER>]\n"
               "  target list [--toolchain <VER>] [--installed]\n"
               "  component add <NAME> [--toolchain <VER>] [--from <BIN>]\n"
               "  component remove <NAME> [--toolchain <VER>]\n"
               "  component list [--toolchain <VER>]\n"
               "  show\n"
               "  which <TOOL>\n"
               "Options:\n"
               "  --ink-home <DIR>               Override INK_HOME directory\n"
               "  --error-format <human|short|json|sarif> Diagnostic format\n"
               "  --color <auto|always|never>    Color policy\n"
               "  -h, --help                     Show help\n"
               "  -V, --version                  Show version";
    }

    void emitDiag(spdlog::logger& ErrLog, const Diagnostic& Diag, DiagnosticOutputStyle Style, ColorPolicy Color)
    {
        ink::core::SourceManager EmptySources;
        ink::core::StructuredDiagnosticFormatter Fmt(EmptySources, Style, Color == ColorPolicy::Always);
        const std::vector<Diagnostic> List{Diag};
        if (Style == DiagnosticOutputStyle::Sarif210)
        {
            ErrLog.info("{}", Fmt.formatSarifLog(List, "inkup", ink::core::DefaultInkVersion.toString(), false));
        }
        else
        {
            ErrLog.info("{}", Fmt.formatDiagnostic(Diag));
        }
    }

    std::optional<std::array<std::uint8_t, 32>> parseSha256Hex(std::string_view Hex)
    {
        if (Hex.size() != 64U)
        {
            return std::nullopt;
        }
        std::array<std::uint8_t, 32> Out{};
        auto HexVal = [](char C) -> int
        {
            if (C >= '0' && C <= '9')
            {
                return C - '0';
            }
            if (C >= 'a' && C <= 'f')
            {
                return 10 + (C - 'a');
            }
            if (C >= 'A' && C <= 'F')
            {
                return 10 + (C - 'A');
            }
            return -1;
        };
        for (std::size_t I = 0U; I < 32U; ++I)
        {
            const int Hi = HexVal(Hex[I * 2U]);
            const int Lo = HexVal(Hex[I * 2U + 1U]);
            if (Hi < 0 || Lo < 0)
            {
                return std::nullopt;
            }
            Out[I] = static_cast<std::uint8_t>((Hi << 4) | Lo);
        }
        return Out;
    }
} // namespace

int main(int Argc, char** Argv)
{
    auto StdoutSink = std::make_shared<spdlog::sinks::stdout_sink_mt>();
    auto StderrSink = std::make_shared<spdlog::sinks::stderr_sink_mt>();
    spdlog::logger OutLog("inkup_stdout", StdoutSink);
    spdlog::logger ErrLog("inkup_stderr", StderrSink);
    OutLog.set_pattern("%v");
    ErrLog.set_pattern("%v");

    const std::vector<std::string> RawArgs = collectArgs(Argc, Argv);
    std::string InkHome = mgr::ToolchainRegistry::defaultInkHomeDir();
    DiagnosticOutputStyle ErrorStyle = DiagnosticOutputStyle::Human;
    ColorPolicy Color = ColorPolicy::Auto;

    std::vector<std::string> Args;
    for (std::size_t I = 1U; I < RawArgs.size(); ++I)
    {
        const std::string_view A = RawArgs[I];
        if (A == "-h" || A == "--help")
        {
            OutLog.info("{}", buildHelpText());
            return ToolExitCode::Success;
        }
        if (A == "-V" || A == "--version")
        {
            OutLog.info("inkup {}", ink::core::DefaultInkVersion.toString());
            return ToolExitCode::Success;
        }
        if (A == "--ink-home" && I + 1U < RawArgs.size())
        {
            InkHome = RawArgs[++I];
        }
        else if (A == "--error-format" && I + 1U < RawArgs.size())
        {
            const std::string_view V = RawArgs[++I];
            ErrorStyle = (V == "short") ? DiagnosticOutputStyle::Short : ((V == "json") ? DiagnosticOutputStyle::JsonLines : ((V == "sarif") ? DiagnosticOutputStyle::Sarif210 : DiagnosticOutputStyle::Human));
        }
        else if (A == "--color" && I + 1U < RawArgs.size())
        {
            const std::string_view V = RawArgs[++I];
            Color = (V == "always") ? ColorPolicy::Always : ((V == "never") ? ColorPolicy::Never : ColorPolicy::Auto);
        }
        else
        {
            Args.push_back(RawArgs[I]);
        }
    }

    if (Args.empty())
    {
        OutLog.info("{}", buildHelpText());
        return ToolExitCode::InvocationFailed;
    }

    mgr::ToolchainRegistry Registry(InkHome);
    mgr::SysrootInstaller Installer(Registry);
    std::error_code CwdEc;
    const std::string Cwd = utf8Path(fs::current_path(CwdEc));
    const std::string_view Cmd = Args[0];

    if (Cmd == "show")
    {
        auto Active = Registry.resolveActiveToolchain(Cwd);
        if (!Active)
        {
            emitDiag(ErrLog, Active.error(), ErrorStyle, Color);
            return ToolExitCode::CheckFailed;
        }
        OutLog.info("Default host: {}", mgr::ToolchainRegistry::hostDefaultTriple());
        OutLog.info("INK_HOME: {}", Registry.inkHomeDir());
        OutLog.info("Active toolchain: {} ({})", Active->ActiveToolchainName, Active->Reason);
        OutLog.info("Bin directory: {}", Active->BinDir);
        if (auto Targets = Installer.listInstalledTargets(Active->ActiveToolchainName); Targets.has_value())
        {
            OutLog.info("Installed targets:");
            for (const std::string& T : *Targets)
            {
                OutLog.info("  {}", T);
            }
        }
        return ToolExitCode::Success;
    }

    if (Cmd == "which")
    {
        if (Args.size() < 2U)
        {
            ErrLog.info("inkup which: missing <TOOL>");
            return ToolExitCode::InvocationFailed;
        }
        auto Bin = Registry.resolveToolBinary(Cwd, Args[1]);
        if (!Bin)
        {
            emitDiag(ErrLog, Bin.error(), ErrorStyle, Color);
            return ToolExitCode::CheckFailed;
        }
        OutLog.info("{}", *Bin);
        return ToolExitCode::Success;
    }

    if (Cmd == "default")
    {
        if (Args.size() < 2U)
        {
            ErrLog.info("inkup default: missing <VER>");
            return ToolExitCode::InvocationFailed;
        }
        if (auto Res = Registry.setDefault(Args[1]); !Res)
        {
            emitDiag(ErrLog, Res.error(), ErrorStyle, Color);
            return ToolExitCode::CheckFailed;
        }
        OutLog.info("default toolchain set to '{}'", Args[1]);
        return ToolExitCode::Success;
    }

    if (Cmd == "override")
    {
        if (Args.size() < 2U)
        {
            ErrLog.info("inkup override: expected set, unset, or list");
            return ToolExitCode::InvocationFailed;
        }
        const std::string_view Sub = Args[1];
        if (Sub == "list")
        {
            auto List = Registry.listDirectoryOverrides();
            if (!List)
            {
                emitDiag(ErrLog, List.error(), ErrorStyle, Color);
                return ToolExitCode::CheckFailed;
            }
            for (const auto& [Dir, Tc] : *List)
            {
                OutLog.info("{} -> {}", Dir, Tc);
            }
            return ToolExitCode::Success;
        }
        if (Sub == "set")
        {
            if (Args.size() < 3U)
            {
                ErrLog.info("inkup override set: missing <VER>");
                return ToolExitCode::InvocationFailed;
            }
            std::string TargetDir = Cwd;
            for (std::size_t I = 3U; I < Args.size(); ++I)
            {
                if (Args[I] == "--path" && I + 1U < Args.size())
                {
                    TargetDir = Args[++I];
                }
            }
            if (auto Res = Registry.setDirectoryOverride(TargetDir, Args[2]); !Res)
            {
                emitDiag(ErrLog, Res.error(), ErrorStyle, Color);
                return ToolExitCode::CheckFailed;
            }
            OutLog.info("override set for '{}' -> '{}'", TargetDir, Args[2]);
            return ToolExitCode::Success;
        }
        if (Sub == "unset")
        {
            std::string TargetDir = Cwd;
            for (std::size_t I = 2U; I < Args.size(); ++I)
            {
                if (Args[I] == "--path" && I + 1U < Args.size())
                {
                    TargetDir = Args[++I];
                }
            }
            if (auto Res = Registry.removeDirectoryOverride(TargetDir); !Res)
            {
                emitDiag(ErrLog, Res.error(), ErrorStyle, Color);
                return ToolExitCode::CheckFailed;
            }
            OutLog.info("override removed for '{}'", TargetDir);
            return ToolExitCode::Success;
        }
        ErrLog.info("inkup override: unknown subcommand '{}'", Sub);
        return ToolExitCode::InvocationFailed;
    }

    if (Cmd == "toolchain")
    {
        if (Args.size() < 2U)
        {
            ErrLog.info("inkup toolchain: expected install, uninstall, or list");
            return ToolExitCode::InvocationFailed;
        }
        const std::string_view Sub = Args[1];
        if (Sub == "list")
        {
            auto List = Registry.listInstalled();
            if (!List)
            {
                emitDiag(ErrLog, List.error(), ErrorStyle, Color);
                return ToolExitCode::CheckFailed;
            }
            for (const auto& Tc : *List)
            {
                OutLog.info("{}", Tc.Name);
            }
            return ToolExitCode::Success;
        }
        if (Sub == "install")
        {
            if (Args.size() < 3U)
            {
                ErrLog.info("inkup toolchain install: missing <VER>");
                return ToolExitCode::InvocationFailed;
            }
            std::string FromDir;
            std::string Profile = "default";
            std::optional<std::array<std::uint8_t, 32>> Sha;
            for (std::size_t I = 3U; I < Args.size(); ++I)
            {
                if (Args[I] == "--from" && I + 1U < Args.size())
                {
                    FromDir = Args[++I];
                }
                else if (Args[I] == "--profile" && I + 1U < Args.size())
                {
                    Profile = Args[++I];
                }
                else if (Args[I] == "--sha256" && I + 1U < Args.size())
                {
                    Sha = parseSha256Hex(Args[++I]);
                    if (!Sha)
                    {
                        ErrLog.info("inkup: invalid --sha256 hex digest");
                        return ToolExitCode::InvocationFailed;
                    }
                }
                else if (Args[I] == "--no-self-update")
                {
                    // Accepted no-op flag.
                }
            }
            std::optional<std::span<const std::uint8_t, 32>> ShaSpan;
            if (Sha.has_value())
            {
                ShaSpan = *Sha;
            }
            if (auto Res = Registry.installToolchainFromDir(Args[2], FromDir, ShaSpan, Profile); !Res)
            {
                emitDiag(ErrLog, Res.error(), ErrorStyle, Color);
                return ToolExitCode::CheckFailed;
            }
            OutLog.info("installed toolchain '{}'", Args[2]);
            return ToolExitCode::Success;
        }
        if (Sub == "uninstall")
        {
            if (Args.size() < 3U)
            {
                ErrLog.info("inkup toolchain uninstall: missing <VER>");
                return ToolExitCode::InvocationFailed;
            }
            if (auto Res = Registry.uninstallToolchain(Args[2]); !Res)
            {
                emitDiag(ErrLog, Res.error(), ErrorStyle, Color);
                return ToolExitCode::CheckFailed;
            }
            OutLog.info("uninstalled toolchain '{}'", Args[2]);
            return ToolExitCode::Success;
        }
        ErrLog.info("inkup toolchain: unknown subcommand '{}'", Sub);
        return ToolExitCode::InvocationFailed;
    }

    auto ResolveToolchainArg = [&](const std::optional<std::string>& Explicit) -> std::expected<std::string, Diagnostic>
    {
        if (Explicit.has_value() && !Explicit->empty())
        {
            return *Explicit;
        }
        auto Active = Registry.resolveActiveToolchain(Cwd);
        if (!Active)
        {
            return std::unexpected(std::move(Active.error()));
        }
        return Active->ActiveToolchainName;
    };

    if (Cmd == "target")
    {
        if (Args.size() < 2U)
        {
            ErrLog.info("inkup target: expected add, remove, or list");
            return ToolExitCode::InvocationFailed;
        }
        const std::string_view Sub = Args[1];
        std::optional<std::string> ExplicitTc;
        if (Sub == "list")
        {
            for (std::size_t I = 2U; I < Args.size(); ++I)
            {
                if (Args[I] == "--toolchain" && I + 1U < Args.size())
                {
                    ExplicitTc = Args[++I];
                }
            }
            auto Tc = ResolveToolchainArg(ExplicitTc);
            if (!Tc)
            {
                emitDiag(ErrLog, Tc.error(), ErrorStyle, Color);
                return ToolExitCode::CheckFailed;
            }
            auto Targets = Installer.listInstalledTargets(*Tc);
            if (!Targets)
            {
                emitDiag(ErrLog, Targets.error(), ErrorStyle, Color);
                return ToolExitCode::CheckFailed;
            }
            for (const std::string& T : *Targets)
            {
                OutLog.info("{}", T);
            }
            return ToolExitCode::Success;
        }
        if (Sub == "add")
        {
            if (Args.size() < 3U)
            {
                ErrLog.info("inkup target add: missing <TRIPLE>");
                return ToolExitCode::InvocationFailed;
            }
            std::string FromPath;
            std::optional<std::array<std::uint8_t, 32>> Sha;
            for (std::size_t I = 3U; I < Args.size(); ++I)
            {
                if (Args[I] == "--toolchain" && I + 1U < Args.size())
                {
                    ExplicitTc = Args[++I];
                }
                else if (Args[I] == "--from" && I + 1U < Args.size())
                {
                    FromPath = Args[++I];
                }
                else if (Args[I] == "--sha256" && I + 1U < Args.size())
                {
                    Sha = parseSha256Hex(Args[++I]);
                }
            }
            if (!Sha.has_value())
            {
                ErrLog.info("inkup target add: valid 64-hex --sha256 is required");
                return ToolExitCode::InvocationFailed;
            }
            auto Tc = ResolveToolchainArg(ExplicitTc);
            if (!Tc)
            {
                emitDiag(ErrLog, Tc.error(), ErrorStyle, Color);
                return ToolExitCode::CheckFailed;
            }
            if (auto Res = Installer.installTargetSysroot(*Tc, Args[2], FromPath, *Sha); !Res)
            {
                emitDiag(ErrLog, Res.error(), ErrorStyle, Color);
                return ToolExitCode::CheckFailed;
            }
            OutLog.info("installed target '{}' for toolchain '{}'", Args[2], *Tc);
            return ToolExitCode::Success;
        }
        if (Sub == "remove")
        {
            if (Args.size() < 3U)
            {
                ErrLog.info("inkup target remove: missing <TRIPLE>");
                return ToolExitCode::InvocationFailed;
            }
            for (std::size_t I = 3U; I < Args.size(); ++I)
            {
                if (Args[I] == "--toolchain" && I + 1U < Args.size())
                {
                    ExplicitTc = Args[++I];
                }
            }
            auto Tc = ResolveToolchainArg(ExplicitTc);
            if (!Tc)
            {
                emitDiag(ErrLog, Tc.error(), ErrorStyle, Color);
                return ToolExitCode::CheckFailed;
            }
            if (auto Res = Installer.removeTargetSysroot(*Tc, Args[2]); !Res)
            {
                emitDiag(ErrLog, Res.error(), ErrorStyle, Color);
                return ToolExitCode::CheckFailed;
            }
            OutLog.info("removed target '{}' from toolchain '{}'", Args[2], *Tc);
            return ToolExitCode::Success;
        }
        ErrLog.info("inkup target: unknown subcommand '{}'", Sub);
        return ToolExitCode::InvocationFailed;
    }

    if (Cmd == "component")
    {
        if (Args.size() < 2U)
        {
            ErrLog.info("inkup component: expected add, remove, or list");
            return ToolExitCode::InvocationFailed;
        }
        const std::string_view Sub = Args[1];
        std::optional<std::string> ExplicitTc;
        if (Sub == "list")
        {
            for (std::size_t I = 2U; I < Args.size(); ++I)
            {
                if (Args[I] == "--toolchain" && I + 1U < Args.size())
                {
                    ExplicitTc = Args[++I];
                }
            }
            auto Tc = ResolveToolchainArg(ExplicitTc);
            if (!Tc)
            {
                emitDiag(ErrLog, Tc.error(), ErrorStyle, Color);
                return ToolExitCode::CheckFailed;
            }
            auto List = Registry.listComponents(*Tc);
            if (!List)
            {
                emitDiag(ErrLog, List.error(), ErrorStyle, Color);
                return ToolExitCode::CheckFailed;
            }
            for (const std::string& C : *List)
            {
                OutLog.info("{}", C);
            }
            return ToolExitCode::Success;
        }
        if (Sub == "add" || Sub == "remove")
        {
            if (Args.size() < 3U)
            {
                ErrLog.info("inkup component {}: missing <NAME>", Sub);
                return ToolExitCode::InvocationFailed;
            }
            std::optional<std::string> FromBin;
            for (std::size_t I = 3U; I < Args.size(); ++I)
            {
                if (Args[I] == "--toolchain" && I + 1U < Args.size())
                {
                    ExplicitTc = Args[++I];
                }
                else if (Args[I] == "--from" && I + 1U < Args.size())
                {
                    FromBin = Args[++I];
                }
            }
            auto Tc = ResolveToolchainArg(ExplicitTc);
            if (!Tc)
            {
                emitDiag(ErrLog, Tc.error(), ErrorStyle, Color);
                return ToolExitCode::CheckFailed;
            }
            auto Res = (Sub == "add") ? Registry.addComponent(*Tc, Args[2], FromBin.has_value() ? std::optional<std::string_view>(*FromBin) : std::nullopt) : Registry.removeComponent(*Tc, Args[2]);
            if (!Res)
            {
                emitDiag(ErrLog, Res.error(), ErrorStyle, Color);
                return ToolExitCode::CheckFailed;
            }
            OutLog.info("{} component '{}' for toolchain '{}'", Sub == "add" ? "added" : "removed", Args[2], *Tc);
            return ToolExitCode::Success;
        }
        ErrLog.info("inkup component: unknown subcommand '{}'", Sub);
        return ToolExitCode::InvocationFailed;
    }

    ErrLog.info("inkup: unknown subcommand '{}'", Cmd);
    return ToolExitCode::InvocationFailed;
}
