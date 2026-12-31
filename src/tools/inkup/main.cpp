#include "ink/core/config/config_manager.h"
#include "ink/core/diagnostic/diagnostic.h"
#include "ink/core/diagnostic/diagnostic_builder.h"
#include "ink/core/diagnostic/structured_diagnostic_formatter.h"
#include "ink/core/diagnostic/tool_exit_code.h"
#include "ink/core/source/source_manager.h"
#include "ink/core/support/hex.h"
#include "ink/core/support/native_path.h"
#include "ink/core/support/version.h"
#include "ink/toolchain/cli/arguments.h"
#include "ink/toolchain/cli/option_parser.h"
#include "ink/toolchain/manager/sysroot_installer.h"
#include "ink/toolchain/manager/toolchain_registry.h"

#include <spdlog/logger.h>
#include <spdlog/sinks/ostream_sink.h>
#include <spdlog/sinks/stdout_sinks.h>

#include <array>
#include <fstream>
#include <memory>
#include <optional>
#include <set>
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

    void emitDiagnostics(spdlog::logger& ErrLog, std::span<const Diagnostic> Diags, DiagnosticOutputStyle Style, ColorPolicy Color, bool SuppressSarif = false)
    {
        ink::core::SourceManager EmptySources;
        const ink::core::StructuredDiagnosticFormatter Fmt(EmptySources, Style, cli::useColor(Style, Color));
        for (const auto& Line : Fmt.formatBatch(Diags, "inkup", ink::core::DefaultInkVersion.toString(), false, SuppressSarif))
        {
            ErrLog.info("{}", Line);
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
    const auto RawArgs = std::span<const std::string>(*Collected).subspan(1U);
    cli::prescanDiagnosticFormat(RawArgs, Common.ErrorStyle, Common.Color);

    auto Fail = [&](const Diagnostic& Diag)
    {
        emitDiagnostics(ErrLog, std::span(&Diag, 1U), Common.ErrorStyle, Common.Color);
        return ink::core::classifyDiagnosticExitCode(Diag);
    };

    auto Succeed = [&]()
    {
        emitDiagnostics(ErrLog, {}, Common.ErrorStyle, Common.Color);
        return ToolExitCode::Success;
    };

    auto AddGlobalOpts = [&](cli::OptionParser& Parser)
    {
        cli::registerCommonOptions(Parser, Common);
        Parser.string("--ink-home", "<DIR>", InkHome, "Override INK_HOME directory");
    };

    std::ofstream TraceFile;
    std::shared_ptr<spdlog::logger> TraceLog;
    auto FinishCommon = [&](const cli::OptionParser& ActiveParser) -> std::optional<int>
    {
        auto Action = cli::evaluateCommonOptions(Common);
        if (!Action)
        {
            return Fail(Action.error());
        }
        if (*Action == cli::CommonOptionAction::ShowHelp)
        {
            OutLog.info("{}", ActiveParser.helpText());
            return ToolExitCode::Success;
        }
        if (*Action == cli::CommonOptionAction::ShowVersion)
        {
            OutLog.info("inkup {}", ink::core::DefaultInkVersion.toString());
            return ToolExitCode::Success;
        }
        if (Common.Verbose && Common.LogFile.has_value() && TraceLog == nullptr)
        {
            TraceFile.open(ink::core::validatedPath(*Common.LogFile), std::ios::app | std::ios::binary);
            if (!TraceFile)
            {
                return Fail(cli::invalidOption("--log-file", "could not open log file"));
            }
            auto FileSink = std::make_shared<spdlog::sinks::ostream_sink_mt>(TraceFile);
            TraceLog = std::make_shared<spdlog::logger>("inkup_trace", FileSink);
            TraceLog->set_pattern("%v");
        }
        return std::nullopt;
    };

    cli::OptionParser TopParser("Usage: inkup <toolchain|default|target|component|override|show|which> [OPTIONS]");
    TopParser.helpSection("Subcommands:")
        .subcommand("toolchain <install|uninstall|list>", "Manage installed toolchains")
        .subcommand("default <VER>", "Set default toolchain")
        .subcommand("override <set|unset|list>", "Manage directory toolchain overrides")
        .subcommand("target <add|remove|list>", "Manage installed target sysroots")
        .subcommand("component <add|remove|list>", "Manage optional toolchain components")
        .subcommand("show", "Show active toolchain and installed targets")
        .subcommand("which <TOOL>", "Show resolved binary path for a tool");
    AddGlobalOpts(TopParser);
    auto TopRes = TopParser.parse(RawArgs, cli::OptionParseOptions{.StopAtFirstPositional = true, .CaptureDoubleDashTail = false});
    if (!TopRes)
    {
        return Fail(TopRes.error());
    }
    if (auto Exit = FinishCommon(TopParser))
    {
        return *Exit;
    }
    if (TopRes->NextIndex >= RawArgs.size())
    {
        OutLog.info("{}", TopParser.helpText());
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
        if (auto Exit = FinishCommon(Parser))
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
            return Fail(Active.error());
        }
        if (TraceLog != nullptr)
        {
            TraceLog->info("inkup show: active={} ({})", Active->ActiveToolchainName, Active->Reason);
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
        return Succeed();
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
        if (auto Exit = FinishCommon(Parser))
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
            return Fail(Bin.error());
        }
        if (TraceLog != nullptr)
        {
            TraceLog->info("inkup which: {} -> {}", Parsed->Positionals[0U], *Bin);
        }
        OutLog.info("{}", *Bin);
        return Succeed();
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
        if (auto Exit = FinishCommon(Parser))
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
            return Fail(Res.error());
        }
        if (TraceLog != nullptr)
        {
            TraceLog->info("inkup default: {}", Parsed->Positionals[0U]);
        }
        OutLog.info("default toolchain set to '{}'", Parsed->Positionals[0U]);
        return Succeed();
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
        if (auto Exit = FinishCommon(SubHead))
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
            if (auto Exit = FinishCommon(Parser))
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
                return Fail(List.error());
            }
            for (const auto& [Dir, Tc] : *List)
            {
                OutLog.info("{} -> {}", Dir, Tc);
            }
            return Succeed();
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
            if (auto Exit = FinishCommon(Parser))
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
                return Fail(Res.error());
            }
            if (TraceLog != nullptr)
            {
                TraceLog->info("inkup override set: {} -> {}", TargetDir, Parsed->Positionals[0U]);
            }
            OutLog.info("override set for '{}' -> '{}'", TargetDir, Parsed->Positionals[0U]);
            return Succeed();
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
            if (auto Exit = FinishCommon(Parser))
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
                return Fail(Res.error());
            }
            if (TraceLog != nullptr)
            {
                TraceLog->info("inkup override unset: {}", TargetDir);
            }
            OutLog.info("override removed for '{}'", TargetDir);
            return Succeed();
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
            if (auto Exit = FinishCommon(Parser))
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
                return Fail(List.error());
            }
            for (const auto& Tc : *List)
            {
                OutLog.info("{}", Tc.Name);
            }
            return Succeed();
        }
        if (Sub == "install")
        {
            std::string FromDir;
            std::string Profile = "default";
            std::optional<std::array<std::uint8_t, 32>> Sha;
            bool NoSelfUpdate = false;

            cli::OptionParser Parser("Usage: inkup toolchain install <VER> --from <DIR> --sha256 <HEX> [OPTIONS]");
            AddGlobalOpts(Parser);
            Parser.string("--from", "<DIR>", FromDir, "Source toolchain directory");
            Parser.string("--profile", "<minimal|default|complete>", Profile, "Install profile");
            Parser.hexBytes<32U>("--sha256", "<HEX>", Sha, "Expected manifest SHA-256 digest (required)");
            Parser.flag("--no-self-update", NoSelfUpdate, "Skip inkup self-update");

            auto Parsed = Parser.parse(SubArgs, cli::OptionParseOptions{.CaptureDoubleDashTail = false});
            if (!Parsed)
            {
                return Fail(Parsed.error());
            }
            if (auto Exit = FinishCommon(Parser))
            {
                return *Exit;
            }
            if (Parsed->Positionals.size() != 1U)
            {
                return Fail(ink::core::makeDiagnostic<DiagnosticKind::DriverMissingInput>({}, "inkup toolchain install", "requires <VER>"));
            }
            if (!Sha.has_value())
            {
                return Fail(cli::invalidOption("--sha256", "valid 64-hex --sha256 manifest digest is required"));
            }
            static_cast<void>(NoSelfUpdate);

            const std::optional<std::span<const std::uint8_t, 32>> ShaSpan = std::span<const std::uint8_t, 32>(*Sha);
            mgr::ToolchainRegistry Registry = MakeRegistry();
            if (auto Res = Registry.installToolchainFromDir(Parsed->Positionals[0U], FromDir, ShaSpan, Profile); !Res)
            {
                return Fail(Res.error());
            }
            if (TraceLog != nullptr)
            {
                TraceLog->info("inkup toolchain install: {} profile={}", Parsed->Positionals[0U], Profile);
            }
            OutLog.info("installed toolchain '{}'", Parsed->Positionals[0U]);
            return Succeed();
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
            if (auto Exit = FinishCommon(Parser))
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
                return Fail(Res.error());
            }
            if (TraceLog != nullptr)
            {
                TraceLog->info("inkup toolchain uninstall: {}", Parsed->Positionals[0U]);
            }
            OutLog.info("uninstalled toolchain '{}'", Parsed->Positionals[0U]);
            return Succeed();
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
            if (auto Exit = FinishCommon(Parser))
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
                return Fail(Tc.error());
            }
            auto Targets = Installer.listInstalledTargets(*Tc);
            if (!Targets)
            {
                return Fail(Targets.error());
            }
            const std::set<std::string> InstalledSet(Targets->begin(), Targets->end());
            if (InstalledOnly)
            {
                for (const std::string& T : *Targets)
                {
                    OutLog.info("{}", T);
                }
            }
            else
            {
                std::set<std::string> AllTargets = {
                    "aarch64-apple-darwin",
                    "aarch64-unknown-linux-gnu",
                    "i686-pc-windows-msvc",
                    "riscv32-unknown-linux-gnu",
                    "riscv64-unknown-linux-gnu",
                    "x86_64-pc-windows-msvc",
                    "x86_64-unknown-linux-gnu",
                    "x86_64-unknown-linux-musl",
                };
                AllTargets.insert(mgr::ToolchainRegistry::hostDefaultTriple());
                AllTargets.insert(InstalledSet.begin(), InstalledSet.end());
                for (const std::string& T : AllTargets)
                {
                    if (InstalledSet.contains(T))
                    {
                        OutLog.info("{} (installed)", T);
                    }
                    else
                    {
                        OutLog.info("{}", T);
                    }
                }
            }
            return Succeed();
        }
        if (Sub == "add")
        {
            std::string FromPath;
            std::optional<std::array<std::uint8_t, 32>> Sha;
            cli::OptionParser Parser("Usage: inkup target add <TRIPLE> [--toolchain <VER>] [--from <PATH>] --sha256 <HEX>");
            AddGlobalOpts(Parser);
            Parser.optionalString("--toolchain", "<VER>", ExplicitTc, "Toolchain version");
            Parser.string("--from", "<PATH>", FromPath, "Source sysroot archive or directory");
            Parser.hexBytes<32U>("--sha256", "<HEX>", Sha, "Expected SHA-256 digest");

            auto Parsed = Parser.parse(SubArgs, cli::OptionParseOptions{.CaptureDoubleDashTail = false});
            if (!Parsed)
            {
                return Fail(Parsed.error());
            }
            if (auto Exit = FinishCommon(Parser))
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
                return Fail(Tc.error());
            }
            if (auto Res = Installer.installTargetSysroot(*Tc, Parsed->Positionals[0U], FromPath, *Sha); !Res)
            {
                return Fail(Res.error());
            }
            if (TraceLog != nullptr)
            {
                TraceLog->info("inkup target add: {} toolchain={}", Parsed->Positionals[0U], *Tc);
            }
            OutLog.info("installed target '{}' for toolchain '{}'", Parsed->Positionals[0U], *Tc);
            return Succeed();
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
            if (auto Exit = FinishCommon(Parser))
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
                return Fail(Tc.error());
            }
            if (auto Res = Installer.removeTargetSysroot(*Tc, Parsed->Positionals[0U]); !Res)
            {
                return Fail(Res.error());
            }
            if (TraceLog != nullptr)
            {
                TraceLog->info("inkup target remove: {} toolchain={}", Parsed->Positionals[0U], *Tc);
            }
            OutLog.info("removed target '{}' from toolchain '{}'", Parsed->Positionals[0U], *Tc);
            return Succeed();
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
            if (auto Exit = FinishCommon(Parser))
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
                return Fail(Tc.error());
            }
            auto List = Registry.listComponents(*Tc);
            if (!List)
            {
                return Fail(List.error());
            }
            for (const std::string& C : *List)
            {
                OutLog.info("{}", C);
            }
            return Succeed();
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
            if (auto Exit = FinishCommon(Parser))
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
                return Fail(Tc.error());
            }
            auto Res = (Sub == "add") ? Registry.addComponent(*Tc, Parsed->Positionals[0U], FromBin.has_value() ? std::optional<std::string_view>(*FromBin) : std::nullopt) : Registry.removeComponent(*Tc, Parsed->Positionals[0U]);
            if (!Res)
            {
                return Fail(Res.error());
            }
            if (TraceLog != nullptr)
            {
                TraceLog->info("inkup component {}: {} toolchain={}", Sub, Parsed->Positionals[0U], *Tc);
            }
            OutLog.info("{} component '{}' for toolchain '{}'", Sub == "add" ? "added" : "removed", Parsed->Positionals[0U], *Tc);
            return Succeed();
        }
        return Fail(cli::invalidOption(Sub, "unknown 'inkup component' subcommand"));
    }

    return Fail(cli::invalidOption(Cmd, "unknown subcommand"));
}
