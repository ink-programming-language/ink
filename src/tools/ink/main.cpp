#include "ink/core/diagnostic/diagnostic_builder.h"
#include "ink/core/diagnostic/diagnostic_consumer.h"
#include "ink/core/diagnostic/diagnostic_engine.h"
#include "ink/core/diagnostic/structured_diagnostic_formatter.h"
#include "ink/core/diagnostic/tool_exit_code.h"
#include "ink/core/source/source_manager.h"
#include "ink/core/support/file_io.h"
#include "ink/core/support/macro_utils.h"
#include "ink/core/support/native_path.h"
#include "ink/core/support/subprocess.h"
#include "ink/core/support/version.h"
#include "ink/toolchain/cli/arguments.h"
#include "ink/toolchain/cli/option_parser.h"
#include "ink/toolchain/driver/driver_options.h"
#include "ink/toolchain/workspace/artifact_cache.h"
#include "ink/toolchain/workspace/build_scheduler.h"
#include "ink/toolchain/workspace/prebuilt_packager.h"
#include "ink/toolchain/workspace/workspace_commands.h"
#include "ink/toolchain/workspace/workspace_graph.h"

#include <spdlog/logger.h>
#include <spdlog/sinks/ostream_sink.h>
#include <spdlog/sinks/stdout_sinks.h>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace
{
    namespace fs = std::filesystem;
    namespace cli = ink::toolchain::cli;
    namespace ws = ink::toolchain::workspace;
    namespace drv = ink::toolchain::driver;
    using ink::core::Diagnostic;
    using ink::core::DiagnosticKind;
    using ink::core::mergeBatchExitCode;
    using ink::core::ToolExitCode;

    constexpr char ToolName[] = "ink";

    std::string utf8Path(const fs::path& Path)
    {
        return ink::core::normalizeForwardSlashes(drv::pathToUtf8(Path));
    }

    std::expected<int, Diagnostic> spawnAndWaitProcess(const fs::path& Executable, std::span<const std::string> Args, std::string_view ErrorToolName)
    {
        ink::core::SubprocessOptions Opts;
        Opts.Executable = Executable;
        Opts.Args.assign(Args.begin(), Args.end());
        const auto Result = ink::core::runSubprocess(Opts);
        if (Result.SpawnFailed)
        {
            return std::unexpected(ink::core::makeDiagnostic<DiagnosticKind::WorkspaceSubtoolNotFound>({}, std::string(ErrorToolName), Result.ErrorMessage.empty() ? "failed to spawn subprocess" : Result.ErrorMessage));
        }
        return Result.ExitCode;
    }

    void emitDiagnostics(spdlog::logger& ErrLog, const ink::core::SourceManager& Sources, std::span<const Diagnostic> Entries, ink::core::DiagnosticOutputStyle Style, ink::core::ColorPolicy Color, bool Cancelled, bool SuppressSarif = false)
    {
        const ink::core::StructuredDiagnosticFormatter Formatter(Sources, Style, cli::useColor(Style, Color));
        for (const auto& Line : Formatter.formatBatch(Entries, ToolName, ink::core::DefaultInkVersion.toString(), Cancelled, SuppressSarif))
        {
            ErrLog.info("{}", Line);
        }
    }

    struct CommonCliOptions : cli::CommonOptions
    {
            std::string WorkingDirectory;
    };

    int reportSingleError(spdlog::logger& ErrLog, const CommonCliOptions& Common, Diagnostic Diag)
    {
        ink::core::SourceManager Sources;
        std::vector<Diagnostic> Diags{std::move(Diag)};
        emitDiagnostics(ErrLog, Sources, Diags, Common.ErrorStyle, Common.Color, false);
        return mergeBatchExitCode(Diags, false, true);
    }

    std::optional<int> finishCommonSubcommand(const cli::OptionParser& Parser, const CommonCliOptions& Common, spdlog::logger& OutLog, spdlog::logger& ErrLog, bool Timings = false)
    {
        if (auto Valid = Common.validate(Timings); !Valid)
        {
            return reportSingleError(ErrLog, Common, std::move(Valid.error()));
        }
        if (Common.ShowHelp)
        {
            OutLog.info("{}", Parser.helpText());
            return ToolExitCode::Success;
        }
        if (Common.ShowVersion)
        {
            OutLog.info("ink {}", ink::core::DefaultInkVersion.toString());
            return ToolExitCode::Success;
        }
        return std::nullopt;
    }

    int runNewOrInit(bool IsInit, std::span<const std::string> Args, spdlog::logger& OutLog, spdlog::logger& ErrLog, CommonCliOptions& Common)
    {
        ws::NewPackageOptions Opts;
        Opts.IsInit = IsInit;
        Opts.WorkingDirectory = Common.WorkingDirectory;
        bool IsBin = false;
        bool IsLib = false;

        cli::OptionParser Parser(std::string("Usage: ink ") + (IsInit ? "init [OPTIONS] [DIR]" : "new [OPTIONS] <DIR>"));
        cli::registerCommonOptions(Parser, Common);
        Parser.flag("--bin", IsBin, "Create an executable binary package");
        Parser.flag("--lib", IsLib, "Create a library package");
        Parser.flag("--no-core", Opts.NoCore, "Create a no-core package");
        Parser.optionalString("--name", "<PKG>", Opts.ExplicitName, "Explicit package name");
        Parser.string("--vcs", "<git|none>", Opts.Vcs, "Version control initialization mode");

        auto Parsed = Parser.parse(Args, cli::OptionParseOptions{.CaptureDoubleDashTail = false});
        if (!Parsed)
        {
            return reportSingleError(ErrLog, Common, std::move(Parsed.error()));
        }
        if (auto Exit = finishCommonSubcommand(Parser, Common, OutLog, ErrLog))
        {
            return *Exit;
        }
        if (Parsed->Positionals.size() > 1U)
        {
            return reportSingleError(ErrLog, Common, cli::invalidOption(Parsed->Positionals[1U], "unexpected argument to " + std::string(IsInit ? "init" : "new")));
        }
        if (Parsed->Positionals.size() == 1U)
        {
            Opts.TargetDirArg = Parsed->Positionals[0U];
        }
        if (IsBin && IsLib)
        {
            return reportSingleError(ErrLog, Common, cli::invalidOption("--bin", "cannot combine --bin and --lib"));
        }
        if (Opts.Vcs != "git" && Opts.Vcs != "none")
        {
            return reportSingleError(ErrLog, Common, cli::invalidOption("--vcs", "expected 'git' or 'none'"));
        }
        if (!IsInit && !Opts.TargetDirArg.has_value())
        {
            return reportSingleError(ErrLog, Common, ink::core::makeDiagnostic<DiagnosticKind::DriverMissingInput>({}, "ink new", "missing destination directory"));
        }
        Opts.IsBin = IsBin;

        auto Created = ws::createPackageScaffold(Opts);
        if (!Created)
        {
            return reportSingleError(ErrLog, Common, std::move(Created.error()));
        }
        ink::core::SourceManager EmptySources;
        emitDiagnostics(ErrLog, EmptySources, {}, Common.ErrorStyle, Common.Color, false);
        OutLog.info("Created {} package '{}' at {}", Created->IsBin ? "binary" : "library", Created->PackageName, Created->Directory);
        return ToolExitCode::Success;
    }

    int runPkgCommand(std::span<const std::string> Args, const std::optional<fs::path>& ExePath, spdlog::logger& OutLog, spdlog::logger& ErrLog, CommonCliOptions& Common)
    {
        cli::OptionParser PkgHead("Usage: ink pkg <add|remove|update|tree|vendor|publish> [OPTIONS]");
        PkgHead.helpSection("Subcommands:")
            .subcommand("add <PKG[@VER]>", "Add a dependency to ink.toml")
            .subcommand("remove <PKG>", "Remove a dependency from ink.toml")
            .subcommand("update [PKGS...]", "Update lockfile entries")
            .subcommand("tree", "Display resolved dependency graph")
            .subcommand("vendor [DIR]", "Vendor external dependencies locally")
            .subcommand("publish", "Publish package metadata and prebuilt artifacts");
        cli::registerCommonOptions(PkgHead, Common);
        auto HeadParsed = PkgHead.parse(Args, cli::OptionParseOptions{.StopAtFirstPositional = true, .CaptureDoubleDashTail = false});
        if (!HeadParsed)
        {
            return reportSingleError(ErrLog, Common, std::move(HeadParsed.error()));
        }
        if (auto Exit = finishCommonSubcommand(PkgHead, Common, OutLog, ErrLog))
        {
            return *Exit;
        }
        if (HeadParsed->NextIndex >= Args.size())
        {
            OutLog.info("{}", PkgHead.helpText());
            return ToolExitCode::Success;
        }
        const std::string_view Sub = Args[HeadParsed->NextIndex];
        const std::span<const std::string> SubArgs = Args.subspan(HeadParsed->NextIndex + 1U);

        if (Sub == "tree")
        {
            ws::BuildPlanOptions Plan;
            Plan.ExecutablePath = ExePath;
            Plan.WriteLockfile = false;
            ws::WorkspacePlanParseState PlanState;
            ws::DepTreeOptions TreeOpts;
            bool JsonFormat = false;
            static constexpr cli::Choice<bool> Formats[] = {
                {"text", false},
                {"json", true},
            };

            cli::OptionParser Parser("Usage: ink pkg tree [OPTIONS]");
            cli::registerCommonOptions(Parser, Common);
            ws::registerWorkspacePlanOptions(Parser, Plan, PlanState);
            Parser.flag("--duplicates", TreeOpts.Duplicates, "Show duplicate or shared dependencies");
            Parser.optionalString("--invert", "<PKG>", TreeOpts.InvertPackage, "Invert dependency tree starting from package");
            Parser.optionalSize("--depth", "<N>", TreeOpts.MaxDepth, "Maximum display depth");
            Parser.choice("--format", "<text|json>", Formats, JsonFormat, "Output format");

            auto Parsed = Parser.parse(SubArgs, cli::OptionParseOptions{.CaptureDoubleDashTail = false});
            if (!Parsed)
            {
                return reportSingleError(ErrLog, Common, std::move(Parsed.error()));
            }
            if (auto Exit = finishCommonSubcommand(Parser, Common, OutLog, ErrLog))
            {
                return *Exit;
            }
            if (!Parsed->Positionals.empty())
            {
                return reportSingleError(ErrLog, Common, cli::invalidOption(Parsed->Positionals.front(), "unexpected positional argument"));
            }
            TreeOpts.JsonFormat = JsonFormat;

            auto GraphRes = ws::WorkspaceResolver::resolve(Common.WorkingDirectory, Plan);
            if (!GraphRes)
            {
                return reportSingleError(ErrLog, Common, std::move(GraphRes.error()));
            }
            auto Formatted = ws::formatDependencyTree(*GraphRes, TreeOpts);
            if (!Formatted)
            {
                return reportSingleError(ErrLog, Common, std::move(Formatted.error()));
            }
            ink::core::SourceManager EmptySources;
            emitDiagnostics(ErrLog, EmptySources, {}, Common.ErrorStyle, Common.Color, false);
            OutLog.info("{}", *Formatted);
            return ToolExitCode::Success;
        }

        if (Sub == "add" || Sub == "remove")
        {
            ws::ManifestDepEditOptions EditOpts;
            EditOpts.IsRemove = (Sub == "remove");
            EditOpts.WorkingDirectory = Common.WorkingDirectory;
            EditOpts.ExecutablePath = ExePath;

            cli::OptionParser Parser(Sub == "add" ? "Usage: ink pkg add [OPTIONS] <PKG[@VER]>" : "Usage: ink pkg remove [OPTIONS] <PKG>");
            cli::registerCommonOptions(Parser, Common);
            Parser.flag("--dev", EditOpts.IsDev, "Modify [dev-dependencies]");
            Parser.flag("--dry-run", EditOpts.DryRun, "Validate without modifying ink.toml");
            Parser.optionalString("--manifest-path", "<PATH>", EditOpts.ExplicitManifestPath, "Explicit ink.toml path");
            if (Sub == "add")
            {
                Parser.flag("--sysroot", EditOpts.Sysroot, "Mark dependency as sysroot package");
                Parser.flag("--no-default-features", EditOpts.NoDefaultFeatures, "Disable default features");
                Parser.optionalString("--path", "<DIR>", EditOpts.LocalPath, "Local path dependency");
                Parser.optionalString("--git", "<URL>", EditOpts.GitUrl, "Git repository URL");
                Parser.optionalString("--rev", "<REV>", EditOpts.GitRev, "Git revision");
                Parser.optionalString("--meta", "<PATH>", EditOpts.MetaPath, "Prebuilt .inkmeta path");
                Parser.optionalString("--index", "<PATH>", EditOpts.IndexPath, "Prebuilt index path");
                Parser.commaList("--features", "<LIST>", EditOpts.Features, "Comma-separated features");
            }

            auto Parsed = Parser.parse(SubArgs, cli::OptionParseOptions{.CaptureDoubleDashTail = false});
            if (!Parsed)
            {
                return reportSingleError(ErrLog, Common, std::move(Parsed.error()));
            }
            if (auto Exit = finishCommonSubcommand(Parser, Common, OutLog, ErrLog))
            {
                return *Exit;
            }
            if (Parsed->Positionals.empty())
            {
                return reportSingleError(ErrLog, Common, ink::core::makeDiagnostic<DiagnosticKind::DriverMissingInput>({}, "ink pkg " + std::string(Sub), "missing package specification"));
            }
            if (Parsed->Positionals.size() > 1U)
            {
                return reportSingleError(ErrLog, Common, cli::invalidOption(Parsed->Positionals[1U], "unexpected argument to ink pkg " + std::string(Sub)));
            }
            const std::string_view Spec = Parsed->Positionals[0U];
            if (const auto At = Spec.find('@'); At != std::string_view::npos && Sub == "add")
            {
                EditOpts.PackageName = std::string(Spec.substr(0U, At));
                EditOpts.VersionReq = std::string(Spec.substr(At + 1U));
            }
            else
            {
                EditOpts.PackageName = std::string(Spec);
            }

            auto Edited = ws::editManifestDependency(EditOpts);
            if (!Edited)
            {
                return reportSingleError(ErrLog, Common, std::move(Edited.error()));
            }
            ink::core::SourceManager EmptySources;
            emitDiagnostics(ErrLog, EmptySources, {}, Common.ErrorStyle, Common.Color, false);
            if (Edited->DryRun)
            {
                OutLog.info("Dry run: would update {}", Edited->ManifestPath);
            }
            else
            {
                OutLog.info("{} dependency '{}' in {}", Sub == "add" ? "Added" : "Removed", EditOpts.PackageName, Edited->ManifestPath);
            }
            return ToolExitCode::Success;
        }

        if (Sub == "update")
        {
            ws::BuildPlanOptions Plan;
            Plan.ExecutablePath = ExePath;
            ws::WorkspacePlanParseState PlanState;
            bool DryRun = false;

            cli::OptionParser Parser("Usage: ink pkg update [OPTIONS] [PKGS...]");
            cli::registerCommonOptions(Parser, Common);
            ws::registerWorkspacePlanOptions(Parser, Plan, PlanState);
            Parser.flag("--dry-run", [&DryRun, &Plan]() -> std::expected<void, Diagnostic>
                        {
                            DryRun = true;
                            Plan.WriteLockfile = false;
                            return {};
                        },
                        "Compute update without writing ink.lock");
            Parser.flag("--aggressive", Plan.ForceUpdateAll, "Force refresh of all locked dependencies");

            auto Parsed = Parser.parse(SubArgs, cli::OptionParseOptions{.CaptureDoubleDashTail = false});
            if (!Parsed)
            {
                return reportSingleError(ErrLog, Common, std::move(Parsed.error()));
            }
            if (auto Exit = finishCommonSubcommand(Parser, Common, OutLog, ErrLog))
            {
                return *Exit;
            }
            Plan.ForceUpdatePackages = std::move(Parsed->Positionals);
            if (Plan.ForceUpdatePackages.empty())
            {
                Plan.ForceUpdateAll = true;
            }
            auto Res = ws::WorkspaceResolver::resolve(Common.WorkingDirectory, Plan);
            if (!Res)
            {
                return reportSingleError(ErrLog, Common, std::move(Res.error()));
            }
            ink::core::SourceManager EmptySources;
            emitDiagnostics(ErrLog, EmptySources, {}, Common.ErrorStyle, Common.Color, false);
            OutLog.info("{} lockfile for {} package(s)", DryRun ? "Would update" : "Updated", Res->Nodes.size());
            return ToolExitCode::Success;
        }

        if (Sub == "vendor")
        {
            ws::BuildPlanOptions Plan;
            Plan.ExecutablePath = ExePath;
            Plan.WriteLockfile = false;
            ws::WorkspacePlanParseState PlanState;
            ws::VendorOptions VendorOpts;

            cli::OptionParser Parser("Usage: ink pkg vendor [OPTIONS] [DIR]");
            cli::registerCommonOptions(Parser, Common);
            ws::registerWorkspacePlanOptions(Parser, Plan, PlanState);
            Parser.flag("--no-delete", VendorOpts.NoDelete, "Preserve existing entries in vendor directory");

            auto Parsed = Parser.parse(SubArgs, cli::OptionParseOptions{.CaptureDoubleDashTail = false});
            if (!Parsed)
            {
                return reportSingleError(ErrLog, Common, std::move(Parsed.error()));
            }
            if (auto Exit = finishCommonSubcommand(Parser, Common, OutLog, ErrLog))
            {
                return *Exit;
            }
            if (Parsed->Positionals.size() > 1U)
            {
                return reportSingleError(ErrLog, Common, cli::invalidOption(Parsed->Positionals[1U], "unexpected positional argument"));
            }
            if (Parsed->Positionals.size() == 1U)
            {
                VendorOpts.VendorDir = Parsed->Positionals[0U];
            }

            auto GraphRes = ws::WorkspaceResolver::resolve(Common.WorkingDirectory, Plan);
            if (!GraphRes)
            {
                return reportSingleError(ErrLog, Common, std::move(GraphRes.error()));
            }
            auto Vendored = ws::vendorWorkspacePackages(*GraphRes, VendorOpts);
            if (!Vendored)
            {
                return reportSingleError(ErrLog, Common, std::move(Vendored.error()));
            }
            ink::core::SourceManager EmptySources;
            emitDiagnostics(ErrLog, EmptySources, {}, Common.ErrorStyle, Common.Color, false);
            OutLog.info("Vendored {} external package(s) into {}\n{}", Vendored->PackageCount, Vendored->OutputDir, Vendored->OfflineConfigSnippet);
            return ToolExitCode::Success;
        }

        if (Sub == "publish")
        {
            ws::PrebuiltPublishOptions PubOpts;
            PubOpts.BuildOptions.ExecutablePath = ExePath;
            ws::WorkspacePlanParseState PlanState;
            bool AllowDirty = false;
            std::optional<std::string> RegistrySpec;

            cli::OptionParser Parser("Usage: ink pkg publish [OPTIONS]");
            cli::registerCommonOptions(Parser, Common);
            ws::registerWorkspacePlanOptions(Parser, PubOpts.BuildOptions, PlanState);
            Parser.flag("--dry-run", PubOpts.DryRun, "Validate package publication without publishing");
            Parser.flag("--allow-dirty", AllowDirty, "Allow publishing with uncommitted VCS changes");
            Parser.optionalString("--registry", "<NAME|URL>", RegistrySpec, "Target registry name from [workspace.registries] or direct URL");
            Parser.value("--prebuilt-target", "<TRIPLE>", [&PubOpts](std::string_view Triple) -> std::expected<void, Diagnostic>
                         {
                             PubOpts.PrebuiltTargetTriple = std::string(Triple);
                             PubOpts.BuildOptions.TargetSpec.Triple = std::string(Triple);
                             return {};
                         },
                         "Target triple for prebuilt publication");
            Parser.string("--output-dir", "<DIR>", PubOpts.OutputDir, "Local output directory for published artifacts");

            auto Parsed = Parser.parse(SubArgs, cli::OptionParseOptions{.CaptureDoubleDashTail = false});
            if (!Parsed)
            {
                return reportSingleError(ErrLog, Common, std::move(Parsed.error()));
            }
            if (auto Exit = finishCommonSubcommand(Parser, Common, OutLog, ErrLog))
            {
                return *Exit;
            }
            if (!Parsed->Positionals.empty())
            {
                return reportSingleError(ErrLog, Common, cli::invalidOption(Parsed->Positionals.front(), "unexpected positional argument"));
            }
            if (PubOpts.DryRun)
            {
                PubOpts.BuildOptions.WriteLockfile = false;
            }

            auto GraphRes = ws::WorkspaceResolver::resolve(Common.WorkingDirectory, PubOpts.BuildOptions);
            if (!GraphRes)
            {
                return reportSingleError(ErrLog, Common, std::move(GraphRes.error()));
            }
            if (RegistrySpec.has_value() && !RegistrySpec->empty())
            {
                if (RegistrySpec->starts_with("http://") || RegistrySpec->starts_with("https://"))
                {
                    PubOpts.RemoteRegistryUrl = *RegistrySpec;
                }
                else if (const auto It = GraphRes->RootSpec.Registries.find(*RegistrySpec); It != GraphRes->RootSpec.Registries.end())
                {
                    PubOpts.RemoteRegistryUrl = It->second;
                }
                else if (const auto OptIt = PubOpts.BuildOptions.RegistryUrls.find(*RegistrySpec); OptIt != PubOpts.BuildOptions.RegistryUrls.end())
                {
                    PubOpts.RemoteRegistryUrl = OptIt->second;
                }
                else
                {
                    return reportSingleError(ErrLog, Common, ink::core::makeDiagnostic<DiagnosticKind::WorkspaceDependencyResolutionFailed>({}, *RegistrySpec, "unknown registry name '" + *RegistrySpec + "' (not declared in [workspace.registries])"));
                }
            }
            PubOpts.SourceOnly = !PubOpts.PrebuiltTargetTriple.has_value();
            if (!AllowDirty && !PubOpts.DryRun && ink::core::isPathInDirtyGitWorktree(ink::core::validatedPath(GraphRes->RootSpec.WorkspaceRootDir)))
            {
                return reportSingleError(ErrLog, Common, ink::core::makeDiagnostic<DiagnosticKind::WorkspaceCacheIoFailed>({}, GraphRes->RootSpec.WorkspaceRootDir, "refusing to publish from a dirty VCS worktree (pass --allow-dirty to override)"));
            }
            if (PubOpts.OutputDir.empty() && !PubOpts.DryRun)
            {
                const std::optional<std::string> ExplicitTargetDir = PubOpts.BuildOptions.TargetDir.empty() ? std::nullopt : std::optional<std::string>(PubOpts.BuildOptions.TargetDir);
                auto TargetDirRes = ws::resolveWorkspaceTargetDir(ExplicitTargetDir, PubOpts.BuildOptions.ExplicitManifestPath, Common.WorkingDirectory, GraphRes->RootSpec.WorkspaceRootDir);
                if (!TargetDirRes)
                {
                    return reportSingleError(ErrLog, Common, std::move(TargetDirRes.error()));
                }
                PubOpts.OutputDir = utf8Path(ink::core::validatedPath(*TargetDirRes) / "publish");
            }
            ink::core::SourceManager Sources;
            ink::core::CollectingDiagnosticConsumer Collector;
            ink::core::DiagnosticEngine DiagEngine(Sources);
            ink::core::ScopedDiagnosticConsumer SubDiag(DiagEngine, Collector);
            auto PubRes = ws::PrebuiltPackager::publish(*GraphRes, PubOpts, Sources, DiagEngine);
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

        return reportSingleError(ErrLog, Common, cli::invalidOption(Sub, "unknown 'ink pkg' subcommand"));
    }

    int runCleanCommand(std::span<const std::string> Args, spdlog::logger& OutLog, spdlog::logger& ErrLog, CommonCliOptions& Common)
    {
        std::optional<std::string> OnlyPkg;
        std::optional<std::string> OnlyTriple;
        std::optional<std::string> TargetDirOverride;
        std::optional<std::string> ManifestOverride;
        bool CleanDoc = false;
        bool GcOnly = false;

        cli::OptionParser Parser("Usage: ink clean [OPTIONS]");
        cli::registerCommonOptions(Parser, Common);
        Parser.optionalString("-p,--package", "<PKG>", OnlyPkg, "Clean artifacts for a single package");
        Parser.optionalString("--target", "<TRIPLE>", OnlyTriple, "Clean artifacts for a single target triple");
        Parser.optionalString("--target-dir", "<DIR>", TargetDirOverride, "Override build artifact directory");
        Parser.optionalString("--manifest-path", "<PATH>", ManifestOverride, "Explicit path to ink.toml");
        Parser.flag("--doc", CleanDoc, "Clean generated documentation");
        Parser.flag("--gc-only", GcOnly, "Reclaim only unreferenced generation artifacts");

        auto Parsed = Parser.parse(Args, cli::OptionParseOptions{.CaptureDoubleDashTail = false});
        if (!Parsed)
        {
            return reportSingleError(ErrLog, Common, std::move(Parsed.error()));
        }
        if (auto Exit = finishCommonSubcommand(Parser, Common, OutLog, ErrLog))
        {
            return *Exit;
        }
        if (!Parsed->Positionals.empty())
        {
            return reportSingleError(ErrLog, Common, cli::invalidOption(Parsed->Positionals.front(), "unknown option to 'ink clean'"));
        }

        auto TargetDirRes = ws::resolveWorkspaceTargetDir(TargetDirOverride, ManifestOverride, Common.WorkingDirectory);
        if (!TargetDirRes)
        {
            return reportSingleError(ErrLog, Common, std::move(TargetDirRes.error()));
        }
        const std::string& TargetDir = *TargetDirRes;
        const auto NativeTarget = ink::core::pathFromUtf8(TargetDir);
        if (!NativeTarget || NativeTarget->empty())
        {
            return reportSingleError(ErrLog, Common, cli::invalidOption("--target-dir", "invalid target directory"));
        }
        if (CleanDoc)
        {
            std::error_code Ec;
            fs::remove_all(*NativeTarget / "doc", Ec);
            if (Ec)
            {
                return reportSingleError(ErrLog, Common, ink::core::makeDiagnostic<DiagnosticKind::WorkspaceCacheIoFailed>({}, TargetDir, Ec.message()));
            }
            ink::core::SourceManager EmptySources;
            emitDiagnostics(ErrLog, EmptySources, {}, Common.ErrorStyle, Common.Color, false);
            return ToolExitCode::Success;
        }

        ws::ArtifactCacheStore Cache(TargetDir);
        if (GcOnly)
        {
            auto Reclaimed = Cache.gcUnreferencedGenerations();
            if (!Reclaimed)
            {
                return reportSingleError(ErrLog, Common, std::move(Reclaimed.error()));
            }
            ink::core::SourceManager EmptySources;
            emitDiagnostics(ErrLog, EmptySources, {}, Common.ErrorStyle, Common.Color, false);
            OutLog.info("Reclaimed {} unreferenced generation artifact(s)", *Reclaimed);
            return ToolExitCode::Success;
        }

        if (auto Cleaned = Cache.clean(OnlyPkg, OnlyTriple); !Cleaned)
        {
            return reportSingleError(ErrLog, Common, std::move(Cleaned.error()));
        }
        ink::core::SourceManager EmptySources;
        emitDiagnostics(ErrLog, EmptySources, {}, Common.ErrorStyle, Common.Color, false);
        return ToolExitCode::Success;
    }

    int runBuildCheckOrRun(std::string_view Cmd, std::span<const std::string> Args, const std::optional<fs::path>& ExePath, spdlog::logger& OutLog, spdlog::logger& ErrLog, CommonCliOptions& Common)
    {
        ws::BuildPlanOptions Plan;
        Plan.ExecutablePath = ExePath;
        Plan.CheckOnly = (Cmd == "check");
        ws::WorkspacePlanParseState PlanState;
        std::optional<std::string> RunBinPkg;
        bool EmitBuildSummaryJson = false;

        ws::WorkspacePlanRegisterOptions RegOpts;
        RegOpts.OutBinPackage = (Cmd == "run") ? &RunBinPkg : nullptr;

        static constexpr cli::Choice<bool> MessageFormats[] = {
            {"none", false},
            {"json", true},
        };

        cli::OptionParser Parser("Usage: ink " + std::string(Cmd) + " [OPTIONS]" + (Cmd == "run" ? " [-- <APP_ARGS...>]" : ""));
        cli::registerCommonOptions(Parser, Common);
        ws::registerWorkspacePlanOptions(Parser, Plan, PlanState, RegOpts);
        if (Cmd == "build" || Cmd == "check")
        {
            Parser.choice("--message-format", "<none|json>", MessageFormats, EmitBuildSummaryJson, "Machine-readable build artifact output format");
        }

        auto Parsed = Parser.parse(Args, cli::OptionParseOptions{.CaptureDoubleDashTail = (Cmd == "run")});
        if (!Parsed)
        {
            return reportSingleError(ErrLog, Common, std::move(Parsed.error()));
        }
        if (auto Exit = finishCommonSubcommand(Parser, Common, OutLog, ErrLog, Plan.Timings))
        {
            return *Exit;
        }
        if (!Parsed->Positionals.empty())
        {
            return reportSingleError(ErrLog, Common, cli::invalidOption(Parsed->Positionals.front(), "unexpected positional argument"));
        }

        if (RunBinPkg.has_value() && Plan.SelectedPackages.empty() && !Plan.AllWorkspaceMembers)
        {
            Plan.SelectedPackages.push_back(*RunBinPkg);
        }

        auto GraphRes = ws::WorkspaceResolver::resolve(Common.WorkingDirectory, Plan);
        if (!GraphRes)
        {
            return reportSingleError(ErrLog, Common, std::move(GraphRes.error()));
        }
        const auto& Graph = *GraphRes;

        const std::optional<std::string> ExplicitTargetDir = Plan.TargetDir.empty() ? std::nullopt : std::optional<std::string>(Plan.TargetDir);
        auto TargetDirRes = ws::resolveWorkspaceTargetDir(ExplicitTargetDir, Plan.ExplicitManifestPath, Common.WorkingDirectory, Graph.RootSpec.WorkspaceRootDir);
        if (!TargetDirRes)
        {
            return reportSingleError(ErrLog, Common, std::move(TargetDirRes.error()));
        }
        const std::string& TargetDir = *TargetDirRes;
        if (!ink::core::pathFromUtf8(TargetDir))
        {
            return reportSingleError(ErrLog, Common, cli::invalidOption("--target-dir", "invalid target directory"));
        }

        ink::core::SourceManager DeliverySources;
        ws::ArtifactCacheStore Cache(TargetDir);
        ink::core::CollectingDiagnosticConsumer Collector;
        ink::core::DiagnosticEngine DiagEngine(DeliverySources);
        ink::core::ScopedDiagnosticConsumer SubDiag(DiagEngine, Collector);

        std::ofstream LogStream;
        std::shared_ptr<spdlog::logger> LogSink;
        if ((Plan.Timings || Common.Verbose) && Common.LogFile)
        {
            LogStream.open(ink::core::validatedPath(*Common.LogFile), std::ios::app | std::ios::binary);
            if (!LogStream)
            {
                return reportSingleError(ErrLog, Common, cli::invalidOption("--log-file", "could not open log file"));
            }
            auto FileSink = std::make_shared<spdlog::sinks::ostream_sink_mt>(LogStream);
            LogSink = std::make_shared<spdlog::logger>("ink_timings", FileSink);
            LogSink->set_pattern("%v");
        }
        auto& TargetLogger = LogSink != nullptr ? *LogSink : ErrLog;
        if (Common.Verbose)
        {
            TargetLogger.info("ink {}: {} workspace packages", Cmd, Graph.Nodes.size());
        }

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
        if (Plan.Timings)
        {
            for (const auto& Outcome : ExecRes->Outcomes)
            {
                TargetLogger.info("timing {} ({}): {} us{}", Outcome.PackageName, Outcome.IsExecutableRoot ? "bin" : "lib", Outcome.DurationMicros, Outcome.ReusedFromCache ? " [cached]" : "");
            }
        }
        if (LogStream.is_open())
        {
            TargetLogger.flush();
            LogStream.close();
            if (!LogStream)
            {
                Diags.push_back(ink::core::makeDiagnostic<DiagnosticKind::DriverArtifactWriteFailed>({}, *Common.LogFile, "could not write log file"));
                AnyFailed = true;
            }
        }
        emitDiagnostics(ErrLog, DeliverySources, Diags, Common.ErrorStyle, Common.Color, ExecRes->Cancelled);
        const int BuildExit = mergeBatchExitCode(Diags, ExecRes->Cancelled, AnyFailed);
        if (EmitBuildSummaryJson)
        {
            OutLog.info("{}", ws::formatBuildSummaryJson(Cmd, Graph, TargetDir, *ExecRes, BuildExit == ToolExitCode::Success));
        }
        if (BuildExit != ToolExitCode::Success || Cmd != "run")
        {
            return BuildExit;
        }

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
            return reportSingleError(ErrLog, Common, ink::core::makeDiagnostic<DiagnosticKind::DriverMissingInput>({}, "ink run", Msg));
        }

        auto ChildExit = spawnAndWaitProcess(ink::core::validatedPath(*BinOutcomes.front()->FinalLinkedArtifactPath), Parsed->PassthroughArgs, "ink run");
        if (!ChildExit)
        {
            return reportSingleError(ErrLog, Common, std::move(ChildExit.error()));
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
        if (!ExePath.has_value() || ExePath->empty())
        {
            return reportSingleError(ErrLog, Common, ink::core::makeDiagnostic<DiagnosticKind::WorkspaceSubtoolNotFound>({}, ToolExeBase, "unable to determine ink executable directory"));
        }
        const fs::path Candidate = ExePath->parent_path() / ink::core::validatedPath(ToolExeName);
        std::error_code Ec;
        if (!fs::is_regular_file(Candidate, Ec) || Ec)
        {
            return reportSingleError(ErrLog, Common, ink::core::makeDiagnostic<DiagnosticKind::WorkspaceSubtoolNotFound>({}, ToolExeBase, "expected sibling executable at '" + utf8Path(Candidate) + "'"));
        }
        auto ExitRes = spawnAndWaitProcess(Candidate, ForwardArgs, ToolExeBase);
        if (!ExitRes)
        {
            return reportSingleError(ErrLog, Common, std::move(ExitRes.error()));
        }
        return *ExitRes;
    }

    int dispatchFmtSubtool(std::span<const std::string> SubArgs, const std::optional<fs::path>& ExePath, spdlog::logger& ErrLog, const CommonCliOptions& Common)
    {
        bool PassThrough = false;
        std::vector<std::string> SelectedPackages;
        std::vector<std::string> ForwardArgs;
        ForwardArgs.reserve(SubArgs.size());

        bool IgnoredWorkspace = false;
        cli::OptionParser FmtDispatch("Usage: ink fmt [OPTIONS] [FILES_OR_DIRS...]");
        FmtDispatch.repeatableString("-p,--package", "<PKG>", SelectedPackages, "Format selected workspace package");
        FmtDispatch.flag("--workspace,--all", IgnoredWorkspace, "Format all workspace members");
        cli::registerFmtForwardOptions(FmtDispatch, ForwardArgs, PassThrough);

        auto Parsed = FmtDispatch.parse(SubArgs, cli::OptionParseOptions{.CaptureDoubleDashTail = true, .AllowUnknownOptions = true});
        if (!Parsed)
        {
            // Forward original arguments verbatim so ink-fmt reports the exact diagnostic with its active options.
            return dispatchSiblingSubtool("fmt", SubArgs, ExePath, ErrLog, Common);
        }
        ForwardArgs.insert(ForwardArgs.end(), Parsed->UnknownArgs.begin(), Parsed->UnknownArgs.end());
        const bool HasExplicitPath = !Parsed->Positionals.empty() || !Parsed->PassthroughArgs.empty();
        ForwardArgs.insert(ForwardArgs.end(), Parsed->Positionals.begin(), Parsed->Positionals.end());
        if (Parsed->SawDoubleDash)
        {
            ForwardArgs.emplace_back("--");
            ForwardArgs.insert(ForwardArgs.end(), Parsed->PassthroughArgs.begin(), Parsed->PassthroughArgs.end());
        }

        if (!PassThrough && !HasExplicitPath)
        {
            auto Files = ws::collectWorkspaceFormatFiles(Common.WorkingDirectory, SelectedPackages);
            if (!Files)
            {
                return reportSingleError(ErrLog, Common, std::move(Files.error()));
            }
            ForwardArgs.insert(ForwardArgs.end(), Files->begin(), Files->end());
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

    const auto Collected = cli::collectUtf8Arguments(Argc, Argv);
    if (!Collected || Collected->empty())
    {
        ErrLog.info("error: failed to decode command-line arguments as UTF-8");
        return ToolExitCode::InvocationFailed;
    }
    const auto ExePath = cli::resolveExecutablePath((*Collected)[0]);
    const auto RawArgs = std::span<const std::string>(*Collected).subspan(1U);

    CommonCliOptions Common;
    static constexpr std::string_view SkipFlags[] = {"--link-arg"};
    cli::prescanDiagnosticFormat(RawArgs, Common.ErrorStyle, Common.Color, SkipFlags);

    const auto IsPassthrough = [](std::string_view Arg) -> bool
    {
        return Arg == "--link-arg";
    };
    auto Expanded = drv::ResponseFileExpander::expand(RawArgs, IsPassthrough);
    if (!Expanded)
    {
        return reportSingleError(ErrLog, Common, std::move(Expanded.error()));
    }

    cli::OptionParser TopParser("Usage: ink [OPTIONS] <COMMAND> [ARGS...]");
    TopParser.helpSection("Built-in workspace commands:")
        .subcommand("new <DIR>", "Create a new Ink package in a new directory")
        .subcommand("init [DIR]", "Initialize a new Ink package in an existing directory")
        .subcommand("build", "Compile workspace packages and link executable/library targets")
        .subcommand("check", "Analyze workspace packages without code generation or linking")
        .subcommand("run", "Build and execute a binary package (-- <APP_ARGS...>)")
        .subcommand("pkg <SUBCMD>", "Manage dependencies (add, remove, update, tree, vendor, publish)")
        .subcommand("clean", "Remove build artifacts or reclaim obsolete generations")
        .helpSection("Dispatched toolchain subcommands:")
        .subcommand("test", "Run unit, integration, doc, and UI tests (ink-test)")
        .subcommand("fmt", "Format Ink source files (ink-fmt)")
        .subcommand("lint", "Run extended lints and FixIt rewrites (ink-lint)")
        .subcommand("doc", "Generate API documentation (ink-doc)")
        .subcommand("meta", "Inspect .inkmeta packages and ABI diffs (ink-meta)")
        .subcommand("ffi", "Export/import C FFI headers (ink-ffi)")
        .subcommand("demangle", "Demangle Ink symbol names (ink-demangle)")
        .subcommand("lsp", "Start Ink Language Server (ink-lsp)")
        .subcommand("link", "Link compiled Ink packages (ink-link)");
    cli::registerCommonOptions(TopParser, Common);
    auto TopRes = TopParser.parse(*Expanded, cli::OptionParseOptions{.StopAtFirstPositional = true, .CaptureDoubleDashTail = false});
    if (!TopRes)
    {
        return reportSingleError(ErrLog, Common, std::move(TopRes.error()));
    }
    const std::size_t SubIdx = TopRes->NextIndex;
    if (SubIdx >= Expanded->size() || Common.ShowHelp || Common.ShowVersion)
    {
        if (auto Valid = Common.validate(); !Valid)
        {
            return reportSingleError(ErrLog, Common, std::move(Valid.error()));
        }
    }
    if (Common.ShowVersion && SubIdx >= Expanded->size())
    {
        OutLog.info("ink {}", ink::core::DefaultInkVersion.toString());
        return ToolExitCode::Success;
    }
    if (Common.ShowHelp || SubIdx >= Expanded->size())
    {
        OutLog.info("{}", TopParser.helpText());
        return ToolExitCode::Success;
    }

    auto WorkingDirectory = cli::currentDirectory();
    if (!WorkingDirectory)
    {
        return reportSingleError(ErrLog, Common, std::move(WorkingDirectory.error()));
    }
    Common.WorkingDirectory = std::move(*WorkingDirectory);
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

    // Preserve the original order of inherited options and subcommand overrides. The inner parser sees the exact token boundaries.
    std::vector<std::string> ChildArgs;
    if (Subcmd == "ffi" || Subcmd == "link")
    {
        ChildArgs.emplace_back(cli::ExpandedArgumentsMarker);
    }
    ChildArgs.insert(ChildArgs.end(), Expanded->begin(), Expanded->begin() + static_cast<std::ptrdiff_t>(SubIdx));
    ChildArgs.insert(ChildArgs.end(), SubArgs.begin(), SubArgs.end());
    if (Subcmd == "fmt")
    {
        return dispatchFmtSubtool(ChildArgs, ExePath, ErrLog, Common);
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
        return dispatchSiblingSubtool(Subcmd, ChildArgs, ExePath, ErrLog, Common);
    }

    return reportSingleError(ErrLog, Common, cli::invalidOption(Subcmd, "unknown ink subcommand"));
}
