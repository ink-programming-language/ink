#include "ink/core/config/config_manager.h"
#include "ink/core/diagnostic/diagnostic.h"
#include "ink/core/diagnostic/diagnostic_builder.h"
#include "ink/core/diagnostic/structured_diagnostic_formatter.h"
#include "ink/core/diagnostic/tool_exit_code.h"
#include "ink/core/source/source_manager.h"
#include "ink/core/support/hex.h"
#include "ink/core/support/version.h"
#include "ink/toolchain/cli/arguments.h"
#include "ink/toolchain/cli/option_parser.h"
#include "ink/toolchain/manager/sysroot_installer.h"
#include "ink/toolchain/manager/toolchain_registry.h"

#include <spdlog/logger.h>
#include <spdlog/sinks/stdout_sinks.h>

#include <array>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace
{
    namespace cli = ink::toolchain::cli;
    namespace mgr = ink::toolchain::manager;

    using ink::core::ColorPolicy;
    using ink::core::Diagnostic;
    using ink::core::DiagnosticKind;
    using ink::core::DiagnosticOutputStyle;
    using ink::core::ToolExitCode;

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
        ink::core::StructuredDiagnosticFormatter Fmt(EmptySources, Style, cli::useColor(Style, Color));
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
} // namespace

int main(int Argc, char** Argv)
{
    auto StdoutSink = std::make_shared<spdlog::sinks::stdout_sink_mt>();
    auto StderrSink = std::make_shared<spdlog::sinks::stderr_sink_mt>();
    spdlog::logger OutLog("inkup_stdout", StdoutSink);
    spdlog::logger ErrLog("inkup_stderr", StderrSink);
    OutLog.set_pattern("%v");
    ErrLog.set_pattern("%v");

    const auto Collected = cli::collectUtf8Arguments(Argc, Argv);
    if (!Collected || Collected->empty())
    {
        ErrLog.error("unable to decode command line");
        return ToolExitCode::InvocationFailed;
    }

    std::string InkHome = mgr::ToolchainRegistry::defaultInkHomeDir();
    cli::CommonOptions Common;

    auto Fail = [&](const Diagnostic& Diag, int Code = ToolExitCode::InvocationFailed)
    {
        emitDiag(ErrLog, Diag, Common.ErrorStyle, Common.Color);
        return Code;
    };

    auto AddGlobalOpts = [&](cli::OptionParser& Parser)
    {
        cli::registerCommonOptions(Parser, Common);
        Parser.string("--ink-home", "<DIR>", InkHome, "Override INK_HOME directory");
    };

    auto FinishCommon = [&]() -> std::optional<int>
    {
        if (auto Valid = Common.validate(); !Valid)
        {
            return Fail(Valid.error());
        }
        if (Common.ShowHelp)
        {
            OutLog.info("{}", buildHelpText());
            return ToolExitCode::Success;
        }
        if (Common.ShowVersion)
        {
            OutLog.info("inkup {}", ink::core::DefaultInkVersion.toString());
            return ToolExitCode::Success;
        }
        return std::nullopt;
    };

    const auto RawArgs = std::span<const std::string>(*Collected).subspan(1U);
    cli::OptionParser TopParser("Usage: inkup <COMMAND> [OPTIONS]");
    AddGlobalOpts(TopParser);
    auto TopRes = TopParser.parse(RawArgs, cli::OptionParseOptions{.StopAtFirstPositional = true, .CaptureDoubleDashTail = false});
    if (!TopRes)
    {
        return Fail(TopRes.error());
    }
    if (auto Exit = FinishCommon())
    {
        return *Exit;
    }
    if (TopRes->NextIndex >= RawArgs.size())
    {
        OutLog.info("{}", buildHelpText());
        return ToolExitCode::InvocationFailed;
    }

    const std::string_view Cmd = RawArgs[TopRes->NextIndex];
    const auto CmdArgs = RawArgs.subspan(TopRes->NextIndex + 1U);

    auto WorkingDirectory = cli::currentDirectory();
    if (!WorkingDirectory)
    {
        return Fail(WorkingDirectory.error());
    }
    const auto& Cwd = *WorkingDirectory;

    auto MakeRegistry = [&]()
    {
        return mgr::ToolchainRegistry(InkHome);
    };

    if (Cmd == "show")
    {
        cli::OptionParser Parser("Usage: inkup show [OPTIONS]");
        AddGlobalOpts(Parser);
        auto Parsed = Parser.parse(CmdArgs, cli::OptionParseOptions{.CaptureDoubleDashTail = false});
        if (!Parsed)
        {
            return Fail(Parsed.error());
        }
        if (auto Exit = FinishCommon())
        {
            return *Exit;
        }
        if (!Parsed->Positionals.empty())
        {
            return Fail(cli::invalidOption(Parsed->Positionals.front(), "unexpected argument to 'inkup show'"));
        }
        mgr::ToolchainRegistry Registry = MakeRegistry();
        mgr::SysrootInstaller Installer(Registry);
        auto Active = Registry.resolveActiveToolchain(Cwd);
        if (!Active)
        {
            return Fail(Active.error(), ToolExitCode::CheckFailed);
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
        cli::OptionParser Parser("Usage: inkup which <TOOL> [OPTIONS]");
        AddGlobalOpts(Parser);
        auto Parsed = Parser.parse(CmdArgs, cli::OptionParseOptions{.CaptureDoubleDashTail = false});
        if (!Parsed)
        {
            return Fail(Parsed.error());
        }
        if (auto Exit = FinishCommon())
        {
            return *Exit;
        }
        if (Parsed->Positionals.size() != 1U)
        {
            return Fail(ink::core::makeDiagnostic<DiagnosticKind::DriverMissingInput>({}, "inkup which", "requires exactly one <TOOL>"));
        }
        mgr::ToolchainRegistry Registry = MakeRegistry();
        auto Bin = Registry.resolveToolBinary(Cwd, Parsed->Positionals[0U]);
        if (!Bin)
        {
            return Fail(Bin.error(), ToolExitCode::CheckFailed);
        }
        OutLog.info("{}", *Bin);
        return ToolExitCode::Success;
    }

    if (Cmd == "default")
    {
        cli::OptionParser Parser("Usage: inkup default <VER> [OPTIONS]");
        AddGlobalOpts(Parser);
        auto Parsed = Parser.parse(CmdArgs, cli::OptionParseOptions{.CaptureDoubleDashTail = false});
        if (!Parsed)
        {
            return Fail(Parsed.error());
        }
        if (auto Exit = FinishCommon())
        {
            return *Exit;
        }
        if (Parsed->Positionals.size() != 1U)
        {
            return Fail(ink::core::makeDiagnostic<DiagnosticKind::DriverMissingInput>({}, "inkup default", "requires exactly one <VER>"));
        }
        mgr::ToolchainRegistry Registry = MakeRegistry();
        if (auto Res = Registry.setDefault(Parsed->Positionals[0U]); !Res)
        {
            return Fail(Res.error(), ToolExitCode::CheckFailed);
        }
        OutLog.info("default toolchain set to '{}'", Parsed->Positionals[0U]);
        return ToolExitCode::Success;
    }

    auto ParseSubcommand = [&](std::string_view ParentCmd, std::span<const std::string> SubSpan) -> std::expected<std::pair<std::string_view, std::span<const std::string>>, int>
    {
        cli::OptionParser SubHead("Usage: inkup " + std::string(ParentCmd) + " <SUBCOMMAND>");
        AddGlobalOpts(SubHead);
        auto HeadRes = SubHead.parse(SubSpan, cli::OptionParseOptions{.StopAtFirstPositional = true, .CaptureDoubleDashTail = false});
        if (!HeadRes)
        {
            return std::unexpected(Fail(HeadRes.error()));
        }
        if (auto Exit = FinishCommon())
        {
            return std::unexpected(*Exit);
        }
        if (HeadRes->NextIndex >= SubSpan.size())
        {
            return std::unexpected(Fail(ink::core::makeDiagnostic<DiagnosticKind::DriverMissingInput>({}, "inkup " + std::string(ParentCmd), "missing subcommand")));
        }
        return std::make_pair(std::string_view(SubSpan[HeadRes->NextIndex]), SubSpan.subspan(HeadRes->NextIndex + 1U));
    };

    if (Cmd == "override")
    {
        auto SubPair = ParseSubcommand("override", CmdArgs);
        if (!SubPair)
        {
            return SubPair.error();
        }
        const auto [Sub, SubArgs] = *SubPair;
        if (Sub == "list")
        {
            cli::OptionParser Parser("Usage: inkup override list [OPTIONS]");
            AddGlobalOpts(Parser);
            auto Parsed = Parser.parse(SubArgs, cli::OptionParseOptions{.CaptureDoubleDashTail = false});
            if (!Parsed)
            {
                return Fail(Parsed.error());
            }
            if (auto Exit = FinishCommon())
            {
                return *Exit;
            }
            if (!Parsed->Positionals.empty())
            {
                return Fail(cli::invalidOption(Parsed->Positionals.front(), "unexpected argument to 'inkup override list'"));
            }
            mgr::ToolchainRegistry Registry = MakeRegistry();
            auto List = Registry.listDirectoryOverrides();
            if (!List)
            {
                return Fail(List.error(), ToolExitCode::CheckFailed);
            }
            for (const auto& [Dir, Tc] : *List)
            {
                OutLog.info("{} -> {}", Dir, Tc);
            }
            return ToolExitCode::Success;
        }
        if (Sub == "set")
        {
            std::string TargetDir = Cwd;
            cli::OptionParser Parser("Usage: inkup override set <VER> [--path <DIR>]");
            AddGlobalOpts(Parser);
            Parser.string("--path", "<DIR>", TargetDir, "Directory for override");
            auto Parsed = Parser.parse(SubArgs, cli::OptionParseOptions{.CaptureDoubleDashTail = false});
            if (!Parsed)
            {
                return Fail(Parsed.error());
            }
            if (auto Exit = FinishCommon())
            {
                return *Exit;
            }
            if (Parsed->Positionals.size() != 1U)
            {
                return Fail(ink::core::makeDiagnostic<DiagnosticKind::DriverMissingInput>({}, "inkup override set", "requires <VER>"));
            }
            mgr::ToolchainRegistry Registry = MakeRegistry();
            if (auto Res = Registry.setDirectoryOverride(TargetDir, Parsed->Positionals[0U]); !Res)
            {
                return Fail(Res.error(), ToolExitCode::CheckFailed);
            }
            OutLog.info("override set for '{}' -> '{}'", TargetDir, Parsed->Positionals[0U]);
            return ToolExitCode::Success;
        }
        if (Sub == "unset")
        {
            std::string TargetDir = Cwd;
            cli::OptionParser Parser("Usage: inkup override unset [--path <DIR>]");
            AddGlobalOpts(Parser);
            Parser.string("--path", "<DIR>", TargetDir, "Directory for override");
            auto Parsed = Parser.parse(SubArgs, cli::OptionParseOptions{.CaptureDoubleDashTail = false});
            if (!Parsed)
            {
                return Fail(Parsed.error());
            }
            if (auto Exit = FinishCommon())
            {
                return *Exit;
            }
            if (!Parsed->Positionals.empty())
            {
                return Fail(cli::invalidOption(Parsed->Positionals.front(), "unexpected argument to 'inkup override unset'"));
            }
            mgr::ToolchainRegistry Registry = MakeRegistry();
            if (auto Res = Registry.removeDirectoryOverride(TargetDir); !Res)
            {
                return Fail(Res.error(), ToolExitCode::CheckFailed);
            }
            OutLog.info("override removed for '{}'", TargetDir);
            return ToolExitCode::Success;
        }
        return Fail(cli::invalidOption(Sub, "unknown 'inkup override' subcommand"));
    }

    if (Cmd == "toolchain")
    {
        auto SubPair = ParseSubcommand("toolchain", CmdArgs);
        if (!SubPair)
        {
            return SubPair.error();
        }
        const auto [Sub, SubArgs] = *SubPair;
        if (Sub == "list")
        {
            cli::OptionParser Parser("Usage: inkup toolchain list [OPTIONS]");
            AddGlobalOpts(Parser);
            auto Parsed = Parser.parse(SubArgs, cli::OptionParseOptions{.CaptureDoubleDashTail = false});
            if (!Parsed)
            {
                return Fail(Parsed.error());
            }
            if (auto Exit = FinishCommon())
            {
                return *Exit;
            }
            if (!Parsed->Positionals.empty())
            {
                return Fail(cli::invalidOption(Parsed->Positionals.front(), "unexpected argument to 'inkup toolchain list'"));
            }
            mgr::ToolchainRegistry Registry = MakeRegistry();
            auto List = Registry.listInstalled();
            if (!List)
            {
                return Fail(List.error(), ToolExitCode::CheckFailed);
            }
            for (const auto& Tc : *List)
            {
                OutLog.info("{}", Tc.Name);
            }
            return ToolExitCode::Success;
        }
        if (Sub == "install")
        {
            std::string FromDir;
            std::string Profile = "default";
            std::optional<std::array<std::uint8_t, 32>> Sha;
            bool NoSelfUpdate = false;

            cli::OptionParser Parser("Usage: inkup toolchain install <VER> [OPTIONS]");
            AddGlobalOpts(Parser);
            Parser.string("--from", "<DIR>", FromDir, "Source toolchain directory");
            Parser.string("--profile", "<minimal|default|complete>", Profile, "Install profile");
            Parser.value("--sha256", "<HEX>", [&Sha](std::string_view Raw) -> std::expected<void, Diagnostic>
                         {
                             auto ParsedSha = ink::core::parseFixedHex<32U>(Raw);
                             if (!ParsedSha)
                             {
                                 return std::unexpected(cli::invalidOption("--sha256", "expected 64-character hex SHA-256 digest"));
                             }
                             Sha = *ParsedSha;
                             return {};
                         },
                         "Expected SHA-256 digest");
            Parser.flag("--no-self-update", NoSelfUpdate, "Skip inkup self-update");

            auto Parsed = Parser.parse(SubArgs, cli::OptionParseOptions{.CaptureDoubleDashTail = false});
            if (!Parsed)
            {
                return Fail(Parsed.error());
            }
            if (auto Exit = FinishCommon())
            {
                return *Exit;
            }
            if (Parsed->Positionals.size() != 1U)
            {
                return Fail(ink::core::makeDiagnostic<DiagnosticKind::DriverMissingInput>({}, "inkup toolchain install", "requires <VER>"));
            }
            static_cast<void>(NoSelfUpdate);

            std::optional<std::span<const std::uint8_t, 32>> ShaSpan;
            if (Sha.has_value())
            {
                ShaSpan = *Sha;
            }
            mgr::ToolchainRegistry Registry = MakeRegistry();
            if (auto Res = Registry.installToolchainFromDir(Parsed->Positionals[0U], FromDir, ShaSpan, Profile); !Res)
            {
                return Fail(Res.error(), ToolExitCode::CheckFailed);
            }
            OutLog.info("installed toolchain '{}'", Parsed->Positionals[0U]);
            return ToolExitCode::Success;
        }
        if (Sub == "uninstall")
        {
            cli::OptionParser Parser("Usage: inkup toolchain uninstall <VER> [OPTIONS]");
            AddGlobalOpts(Parser);
            auto Parsed = Parser.parse(SubArgs, cli::OptionParseOptions{.CaptureDoubleDashTail = false});
            if (!Parsed)
            {
                return Fail(Parsed.error());
            }
            if (auto Exit = FinishCommon())
            {
                return *Exit;
            }
            if (Parsed->Positionals.size() != 1U)
            {
                return Fail(ink::core::makeDiagnostic<DiagnosticKind::DriverMissingInput>({}, "inkup toolchain uninstall", "requires <VER>"));
            }
            mgr::ToolchainRegistry Registry = MakeRegistry();
            if (auto Res = Registry.uninstallToolchain(Parsed->Positionals[0U]); !Res)
            {
                return Fail(Res.error(), ToolExitCode::CheckFailed);
            }
            OutLog.info("uninstalled toolchain '{}'", Parsed->Positionals[0U]);
            return ToolExitCode::Success;
        }
        return Fail(cli::invalidOption(Sub, "unknown 'inkup toolchain' subcommand"));
    }

    auto ResolveToolchainArg = [&](mgr::ToolchainRegistry& Registry, const std::optional<std::string>& Explicit) -> std::expected<std::string, Diagnostic>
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
        auto SubPair = ParseSubcommand("target", CmdArgs);
        if (!SubPair)
        {
            return SubPair.error();
        }
        const auto [Sub, SubArgs] = *SubPair;
        std::optional<std::string> ExplicitTc;
        if (Sub == "list")
        {
            bool InstalledOnly = false;
            cli::OptionParser Parser("Usage: inkup target list [--toolchain <VER>] [--installed]");
            AddGlobalOpts(Parser);
            Parser.optionalString("--toolchain", "<VER>", ExplicitTc, "Toolchain version");
            Parser.flag("--installed", InstalledOnly, "List installed target sysroots");

            auto Parsed = Parser.parse(SubArgs, cli::OptionParseOptions{.CaptureDoubleDashTail = false});
            if (!Parsed)
            {
                return Fail(Parsed.error());
            }
            if (auto Exit = FinishCommon())
            {
                return *Exit;
            }
            if (!Parsed->Positionals.empty())
            {
                return Fail(cli::invalidOption(Parsed->Positionals.front(), "unexpected argument to 'inkup target list'"));
            }

            mgr::ToolchainRegistry Registry = MakeRegistry();
            mgr::SysrootInstaller Installer(Registry);
            auto Tc = ResolveToolchainArg(Registry, ExplicitTc);
            if (!Tc)
            {
                return Fail(Tc.error(), ToolExitCode::CheckFailed);
            }
            auto Targets = Installer.listInstalledTargets(*Tc);
            if (!Targets)
            {
                return Fail(Targets.error(), ToolExitCode::CheckFailed);
            }
            for (const std::string& T : *Targets)
            {
                if (InstalledOnly)
                {
                    OutLog.info("{} (installed)", T);
                }
                else
                {
                    OutLog.info("{}", T);
                }
            }
            return ToolExitCode::Success;
        }
        if (Sub == "add")
        {
            std::string FromPath;
            std::optional<std::array<std::uint8_t, 32>> Sha;
            cli::OptionParser Parser("Usage: inkup target add <TRIPLE> [--toolchain <VER>] [--from <PATH>] --sha256 <HEX>");
            AddGlobalOpts(Parser);
            Parser.optionalString("--toolchain", "<VER>", ExplicitTc, "Toolchain version");
            Parser.string("--from", "<PATH>", FromPath, "Source sysroot archive or directory");
            Parser.value("--sha256", "<HEX>", [&Sha](std::string_view Raw) -> std::expected<void, Diagnostic>
                         {
                             auto ParsedSha = ink::core::parseFixedHex<32U>(Raw);
                             if (!ParsedSha)
                             {
                                 return std::unexpected(cli::invalidOption("--sha256", "expected 64-character hex SHA-256 digest"));
                             }
                             Sha = *ParsedSha;
                             return {};
                         },
                         "Expected SHA-256 digest");

            auto Parsed = Parser.parse(SubArgs, cli::OptionParseOptions{.CaptureDoubleDashTail = false});
            if (!Parsed)
            {
                return Fail(Parsed.error());
            }
            if (auto Exit = FinishCommon())
            {
                return *Exit;
            }
            if (Parsed->Positionals.size() != 1U)
            {
                return Fail(ink::core::makeDiagnostic<DiagnosticKind::DriverMissingInput>({}, "inkup target add", "requires <TRIPLE>"));
            }
            if (!Sha.has_value())
            {
                return Fail(cli::invalidOption("--sha256", "valid 64-hex --sha256 is required"));
            }

            mgr::ToolchainRegistry Registry = MakeRegistry();
            mgr::SysrootInstaller Installer(Registry);
            auto Tc = ResolveToolchainArg(Registry, ExplicitTc);
            if (!Tc)
            {
                return Fail(Tc.error(), ToolExitCode::CheckFailed);
            }
            if (auto Res = Installer.installTargetSysroot(*Tc, Parsed->Positionals[0U], FromPath, *Sha); !Res)
            {
                return Fail(Res.error(), ToolExitCode::CheckFailed);
            }
            OutLog.info("installed target '{}' for toolchain '{}'", Parsed->Positionals[0U], *Tc);
            return ToolExitCode::Success;
        }
        if (Sub == "remove")
        {
            cli::OptionParser Parser("Usage: inkup target remove <TRIPLE> [--toolchain <VER>]");
            AddGlobalOpts(Parser);
            Parser.optionalString("--toolchain", "<VER>", ExplicitTc, "Toolchain version");
            auto Parsed = Parser.parse(SubArgs, cli::OptionParseOptions{.CaptureDoubleDashTail = false});
            if (!Parsed)
            {
                return Fail(Parsed.error());
            }
            if (auto Exit = FinishCommon())
            {
                return *Exit;
            }
            if (Parsed->Positionals.size() != 1U)
            {
                return Fail(ink::core::makeDiagnostic<DiagnosticKind::DriverMissingInput>({}, "inkup target remove", "requires <TRIPLE>"));
            }

            mgr::ToolchainRegistry Registry = MakeRegistry();
            mgr::SysrootInstaller Installer(Registry);
            auto Tc = ResolveToolchainArg(Registry, ExplicitTc);
            if (!Tc)
            {
                return Fail(Tc.error(), ToolExitCode::CheckFailed);
            }
            if (auto Res = Installer.removeTargetSysroot(*Tc, Parsed->Positionals[0U]); !Res)
            {
                return Fail(Res.error(), ToolExitCode::CheckFailed);
            }
            OutLog.info("removed target '{}' from toolchain '{}'", Parsed->Positionals[0U], *Tc);
            return ToolExitCode::Success;
        }
        return Fail(cli::invalidOption(Sub, "unknown 'inkup target' subcommand"));
    }

    if (Cmd == "component")
    {
        auto SubPair = ParseSubcommand("component", CmdArgs);
        if (!SubPair)
        {
            return SubPair.error();
        }
        const auto [Sub, SubArgs] = *SubPair;
        std::optional<std::string> ExplicitTc;
        if (Sub == "list")
        {
            cli::OptionParser Parser("Usage: inkup component list [--toolchain <VER>]");
            AddGlobalOpts(Parser);
            Parser.optionalString("--toolchain", "<VER>", ExplicitTc, "Toolchain version");
            auto Parsed = Parser.parse(SubArgs, cli::OptionParseOptions{.CaptureDoubleDashTail = false});
            if (!Parsed)
            {
                return Fail(Parsed.error());
            }
            if (auto Exit = FinishCommon())
            {
                return *Exit;
            }
            if (!Parsed->Positionals.empty())
            {
                return Fail(cli::invalidOption(Parsed->Positionals.front(), "unexpected argument to 'inkup component list'"));
            }

            mgr::ToolchainRegistry Registry = MakeRegistry();
            auto Tc = ResolveToolchainArg(Registry, ExplicitTc);
            if (!Tc)
            {
                return Fail(Tc.error(), ToolExitCode::CheckFailed);
            }
            auto List = Registry.listComponents(*Tc);
            if (!List)
            {
                return Fail(List.error(), ToolExitCode::CheckFailed);
            }
            for (const std::string& C : *List)
            {
                OutLog.info("{}", C);
            }
            return ToolExitCode::Success;
        }
        if (Sub == "add" || Sub == "remove")
        {
            std::optional<std::string> FromBin;
            cli::OptionParser Parser("Usage: inkup component " + std::string(Sub) + " <NAME> [OPTIONS]");
            AddGlobalOpts(Parser);
            Parser.optionalString("--toolchain", "<VER>", ExplicitTc, "Toolchain version");
            if (Sub == "add")
            {
                Parser.optionalString("--from", "<BIN>", FromBin, "Source component binary");
            }
            auto Parsed = Parser.parse(SubArgs, cli::OptionParseOptions{.CaptureDoubleDashTail = false});
            if (!Parsed)
            {
                return Fail(Parsed.error());
            }
            if (auto Exit = FinishCommon())
            {
                return *Exit;
            }
            if (Parsed->Positionals.size() != 1U)
            {
                return Fail(ink::core::makeDiagnostic<DiagnosticKind::DriverMissingInput>({}, "inkup component " + std::string(Sub), "requires <NAME>"));
            }

            mgr::ToolchainRegistry Registry = MakeRegistry();
            auto Tc = ResolveToolchainArg(Registry, ExplicitTc);
            if (!Tc)
            {
                return Fail(Tc.error(), ToolExitCode::CheckFailed);
            }
            auto Res = (Sub == "add") ? Registry.addComponent(*Tc, Parsed->Positionals[0U], FromBin.has_value() ? std::optional<std::string_view>(*FromBin) : std::nullopt) : Registry.removeComponent(*Tc, Parsed->Positionals[0U]);
            if (!Res)
            {
                return Fail(Res.error(), ToolExitCode::CheckFailed);
            }
            OutLog.info("{} component '{}' for toolchain '{}'", Sub == "add" ? "added" : "removed", Parsed->Positionals[0U], *Tc);
            return ToolExitCode::Success;
        }
        return Fail(cli::invalidOption(Sub, "unknown 'inkup component' subcommand"));
    }

    return Fail(cli::invalidOption(Cmd, "unknown subcommand"));
}
