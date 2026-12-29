#include "ink/core/diagnostic/diagnostic_consumer.h"
#include "ink/core/diagnostic/diagnostic_engine.h"
#include "ink/core/diagnostic/structured_diagnostic_formatter.h"
#include "ink/core/diagnostic/tool_exit_code.h"
#include "ink/core/source/source_manager.h"
#include "ink/core/support/macro_utils.h"
#include "ink/core/support/native_path.h"
#include "ink/core/support/version.h"
#include "ink/inkmeta/container_reader.h"
#include "ink/inkmeta/package_metadata_store.h"
#include "ink/inkmeta/program_link_verifier.h"
#include "ink/sema/emission/init_hook_scheduler.h"
#include "ink/toolchain/cli/arguments.h"
#include "ink/toolchain/cli/option_parser.h"
#include "ink/toolchain/driver/driver_options.h"
#include "ink/toolchain/inspect/abi_differ.h"
#include "ink/toolchain/inspect/meta_inspector.h"

#include <spdlog/logger.h>
#include <spdlog/sinks/stdout_sinks.h>

#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace
{
    constexpr char ToolName[] = "ink-meta";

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

    int reportMetaError(ink::core::DiagnosticEngine& Diagnostics, const ink::inkmeta::MetaError& Error)
    {
        auto Diag = ink::inkmeta::metaErrorToDiagnostic(Error);
        const int Code = ink::core::classifyDiagnosticExitCode(Diag);
        Diagnostics.report(std::move(Diag));
        return Code;
    }

    std::string helpText()
    {
        return "Usage: ink-meta <info|verify|dump|diff|verify-link> [OPTIONS] <ARGS...>\n"
               "Subcommands:\n"
               "  info <FILE.inkmeta>              Show container header, sections, manifest, and artifacts\n"
               "  verify <FILE.inkmeta>            Validate container indices (or all records with --strict)\n"
               "  dump <FILE.inkmeta>              Dump declarations, layouts, vtables, startup, HIR, symbols\n"
               "  diff <OLD.inkmeta> <NEW.inkmeta> Compare source API and ABI surface between two packages\n"
               "  verify-link --meta PKG=PATH...   Verify cross-package link compatibility and startup order\n";
    }
} // namespace

int main(int Argc, char** Argv)
{
    using namespace ink::core;
    using namespace ink::inkmeta;
    using namespace ink::toolchain::driver;
    using namespace ink::toolchain::inspect;
    namespace cli = ink::toolchain::cli;

    auto StdoutLog = createRawStreamLogger("ink_meta_stdout", false);
    auto StderrLog = createRawStreamLogger("ink_meta_stderr", true);

    SourceManager Sources;
    CollectingDiagnosticConsumer Collector;
    DiagnosticEngine Diagnostics(Sources);
    ScopedDiagnosticConsumer Subscription(Diagnostics, Collector);

    cli::CommonOptions Common;
    int ExitCode = ToolExitCode::Success;
    std::string StdoutText;

    const auto FullArgs = cli::collectUtf8Arguments(Argc, Argv);
    if (!FullArgs || FullArgs->empty())
    {
        Diagnostics.report<DiagnosticKind::DriverInvalidArgument>({}, ToolName, "unable to decode command line");
        ExitCode = ToolExitCode::InvocationFailed;
    }
    else
    {
        const auto Args = std::span<const std::string>(*FullArgs).subspan(1U);
        cli::OptionParser TopParser("Usage: ink-meta <info|verify|dump|diff|verify-link> [OPTIONS] <ARGS...>");
        cli::registerCommonOptions(TopParser, Common);
        auto TopRes = TopParser.parse(Args, cli::OptionParseOptions{.StopAtFirstPositional = true, .CaptureDoubleDashTail = false});
        if (!TopRes)
        {
            Diagnostics.report(std::move(TopRes.error()));
            ExitCode = ToolExitCode::InvocationFailed;
        }
        else if (Common.ShowHelp)
        {
            StdoutText = helpText();
        }
        else if (Common.ShowVersion)
        {
            StdoutText = std::string(ToolName) + " " + DefaultInkVersion.toString() + "\n";
        }
        else if (TopRes->NextIndex >= Args.size())
        {
            Diagnostics.report<DiagnosticKind::DriverMissingInput>({}, ToolName, "missing subcommand");
            ExitCode = ToolExitCode::InvocationFailed;
        }
        else
        {
            const std::size_t SubIdx = TopRes->NextIndex;
            const auto& Sub = Args[SubIdx];
            OutputFormat Format = OutputFormat::Text;
            bool Strict = false;
            bool AbiOnly = false;
            bool FailOnBreaking = false;
            bool RequirePic = false;
            MetaDumpOptions DumpOpts;
            TargetSpecInput TargetInput;
            std::vector<std::pair<std::string, std::string>> WithDeps;
            std::vector<std::pair<std::string, std::string>> OldDeps;
            std::vector<std::pair<std::string, std::string>> NewDeps;
            std::vector<std::pair<std::string, std::string>> MetaClosure;
            PackageResourceRootMap ResourceRoots;

            static constexpr cli::Choice<OutputFormat> Formats[] = {
                {"text", OutputFormat::Text},
                {"json", OutputFormat::Json},
            };

            cli::OptionParser SubParser("Usage: ink-meta " + Sub + " [OPTIONS] <ARGS...>");
            cli::registerCommonOptions(SubParser, Common);
            registerTargetSpecOptions(SubParser, TargetInput, true);
            SubParser.flag("--strict", Strict, "Validate all records");
            SubParser.flag("--abi-only", AbiOnly, "Restrict diff to ABI-impacting changes");
            SubParser.flag("--fail-on-breaking", FailOnBreaking, "Exit non-zero on breaking changes");
            SubParser.flag("--require-pic", RequirePic, "Require PIC relocation compatibility");
            SubParser.flag("--layouts", DumpOpts.IncludeLayouts, "Include layout records");
            SubParser.flag("--vtables", DumpOpts.IncludeVTables, "Include vtable records");
            SubParser.flag("--itables", DumpOpts.IncludeInterfaceTables, "Include interface tables");
            SubParser.flag("--startup", DumpOpts.IncludeStartupManifest, "Include startup manifest");
            SubParser.flag("--hir", DumpOpts.IncludeHirBodies, "Include HIR bodies");
            SubParser.flag("--deps", DumpOpts.IncludeDependencies, "Include dependency records");
            SubParser.flag("--demangle", DumpOpts.DemangleSymbols, "Demangle symbol names");
            SubParser.flag("--no-demangle", [&DumpOpts]() -> std::expected<void, Diagnostic>
                           {
                               DumpOpts.DemangleSymbols = false;
                               return {};
                           },
                           "Do not demangle symbol names");
            SubParser.choice("--format", "<text|json>", Formats, Format, "Output format");
            SubParser.value("--section", "<SECTION|all>", [&DumpOpts](std::string_view Val) -> std::expected<void, Diagnostic>
                            {
                                if (Val != "all")
                                {
                                    auto Sec = InkMetaInspector::parseSectionName(Val);
                                    if (!Sec)
                                    {
                                        return std::unexpected(cli::invalidOption("--section", "unknown section '" + std::string(Val) + "'"));
                                    }
                                    DumpOpts.OnlySection = *Sec;
                                }
                                return {};
                            },
                            "Filter dump to a specific section");
            SubParser.optionalString("--module", "<MODULE>", DumpOpts.FilterModulePath, "Filter dump by module path");
            SubParser.optionalString("--symbol", "<PATTERN>", DumpOpts.FilterSymbolPattern, "Filter dump by symbol pattern");
            SubParser.keyValue("--with-dep", "<PKG=PATH>", WithDeps, "Dependency metadata");
            SubParser.keyValue("--old-dep", "<PKG=PATH>", OldDeps, "Old-side dependency metadata");
            SubParser.keyValue("--new-dep", "<PKG=PATH>", NewDeps, "New-side dependency metadata");
            SubParser.keyValue("--meta", "<PKG=PATH>", MetaClosure, "Package metadata in link closure");
            SubParser.keyValueMap("--resource-root", "<PKG=DIR>", ResourceRoots.PackageNameToDirectory, "Package resource root directory");

            auto SubRes = SubParser.parse(Args.subspan(SubIdx + 1U), cli::OptionParseOptions{.CaptureDoubleDashTail = false});
            bool ArgOk = SubRes.has_value();
            if (!SubRes)
            {
                Diagnostics.report(std::move(SubRes.error()));
            }
            if (auto Valid = Common.validate(); ArgOk && !Valid)
            {
                Diagnostics.report(std::move(Valid.error()));
                ArgOk = false;
            }

            if (!ArgOk)
            {
                ExitCode = ToolExitCode::InvocationFailed;
            }
            else if (Common.ShowHelp)
            {
                StdoutText = helpText();
            }
            else if (Common.ShowVersion)
            {
                StdoutText = std::string(ToolName) + " " + DefaultInkVersion.toString() + "\n";
            }
            else
            {
                const auto& Positionals = SubRes->Positionals;
                DumpOpts.Format = Format;
                if (Sub == "info")
                {
                    if (Positionals.size() != 1U)
                    {
                        Diagnostics.report<DiagnosticKind::DriverMissingInput>({}, ToolName, "info requires exactly one <FILE.inkmeta>");
                        ExitCode = ToolExitCode::InvocationFailed;
                    }
                    else
                    {
                        auto Reader = InkMetaContainerReader::openFile(Positionals[0U]);
                        if (!Reader)
                        {
                            ExitCode = reportMetaError(Diagnostics, Reader.error());
                        }
                        else if (auto Text = InkMetaInspector::inspectHeaderAndManifest(**Reader, Format); !Text)
                        {
                            ExitCode = reportMetaError(Diagnostics, Text.error());
                        }
                        else
                        {
                            StdoutText = std::move(*Text);
                        }
                    }
                }
                else if (Sub == "verify")
                {
                    if (Positionals.size() != 1U)
                    {
                        Diagnostics.report<DiagnosticKind::DriverMissingInput>({}, ToolName, "verify requires exactly one <FILE.inkmeta>");
                        ExitCode = ToolExitCode::InvocationFailed;
                    }
                    else if (!Strict)
                    {
                        auto Reader = InkMetaContainerReader::openFile(Positionals[0U]);
                        if (!Reader)
                        {
                            ExitCode = reportMetaError(Diagnostics, Reader.error());
                        }
                        else if (auto Ok = (*Reader)->validateAllSectionIndices(); !Ok)
                        {
                            ExitCode = reportMetaError(Diagnostics, Ok.error());
                        }
                        else
                        {
                            StdoutText = Format == OutputFormat::Json ? "{\"status\":\"ok\"}\n" : "OK\n";
                        }
                    }
                    else
                    {
                        PackageStoreRegistry Reg(ResourceRoots);
                        auto Root = Reg.loadInspectionRoot(Positionals[0U]);
                        if (!Root)
                        {
                            ExitCode = reportMetaError(Diagnostics, Root.error());
                        }
                        else
                        {
                            bool DepOk = true;
                            for (const auto& [Pkg, Path] : WithDeps)
                            {
                                if (auto DepRes = Reg.loadAndRegisterPackage(Pkg, Path, false); !DepRes)
                                {
                                    ExitCode = reportMetaError(Diagnostics, DepRes.error());
                                    DepOk = false;
                                    break;
                                }
                            }
                            if (DepOk)
                            {
                                if (auto Ver = InkMetaInspector::verifyAllRecords(Reg, **Root); !Ver)
                                {
                                    ExitCode = reportMetaError(Diagnostics, Ver.error());
                                }
                                else
                                {
                                    StdoutText = Format == OutputFormat::Json ? "{\"status\":\"ok\",\"strict\":true}\n" : "OK (strict)\n";
                                }
                            }
                        }
                    }
                }
                else if (Sub == "dump")
                {
                    if (Positionals.size() != 1U)
                    {
                        Diagnostics.report<DiagnosticKind::DriverMissingInput>({}, ToolName, "dump requires exactly one <FILE.inkmeta>");
                        ExitCode = ToolExitCode::InvocationFailed;
                    }
                    else
                    {
                        PackageStoreRegistry Reg(ResourceRoots);
                        auto Root = Reg.loadInspectionRoot(Positionals[0U]);
                        if (!Root)
                        {
                            ExitCode = reportMetaError(Diagnostics, Root.error());
                        }
                        else
                        {
                            bool DepOk = true;
                            for (const auto& [Pkg, Path] : WithDeps)
                            {
                                if (auto DepRes = Reg.loadAndRegisterPackage(Pkg, Path, false); !DepRes)
                                {
                                    ExitCode = reportMetaError(Diagnostics, DepRes.error());
                                    DepOk = false;
                                    break;
                                }
                            }
                            if (DepOk)
                            {
                                if (auto Dumped = InkMetaInspector::dumpStore(Reg, **Root, DumpOpts); !Dumped)
                                {
                                    ExitCode = reportMetaError(Diagnostics, Dumped.error());
                                }
                                else
                                {
                                    StdoutText = std::move(*Dumped);
                                }
                            }
                        }
                    }
                }
                else if (Sub == "diff")
                {
                    if (Positionals.size() != 2U)
                    {
                        Diagnostics.report<DiagnosticKind::DriverMissingInput>({}, ToolName, "diff requires <OLD.inkmeta> and <NEW.inkmeta>");
                        ExitCode = ToolExitCode::InvocationFailed;
                    }
                    else
                    {
                        PackageStoreRegistry OldReg(ResourceRoots);
                        PackageStoreRegistry NewReg(ResourceRoots);
                        auto OldRoot = OldReg.loadInspectionRoot(Positionals[0U]);
                        auto NewRoot = OldRoot ? NewReg.loadInspectionRoot(Positionals[1U]) : std::expected<PackageMetadataStore*, MetaError>{std::unexpected(OldRoot.error())};
                        if (!OldRoot)
                        {
                            ExitCode = reportMetaError(Diagnostics, OldRoot.error());
                        }
                        else if (!NewRoot)
                        {
                            ExitCode = reportMetaError(Diagnostics, NewRoot.error());
                        }
                        else
                        {
                            bool DepsOk = true;
                            for (const auto& [Pkg, Path] : OldDeps)
                            {
                                if (auto R = OldReg.loadAndRegisterPackage(Pkg, Path, false); !R)
                                {
                                    ExitCode = reportMetaError(Diagnostics, R.error());
                                    DepsOk = false;
                                    break;
                                }
                            }
                            for (const auto& [Pkg, Path] : NewDeps)
                            {
                                if (!DepsOk)
                                {
                                    break;
                                }
                                if (auto R = NewReg.loadAndRegisterPackage(Pkg, Path, false); !R)
                                {
                                    ExitCode = reportMetaError(Diagnostics, R.error());
                                    DepsOk = false;
                                    break;
                                }
                            }
                            if (DepsOk)
                            {
                                auto DiffRes = AbiSurfaceDiffer::compare(OldReg, **OldRoot, NewReg, **NewRoot);
                                if (!DiffRes)
                                {
                                    ExitCode = reportMetaError(Diagnostics, DiffRes.error());
                                }
                                else
                                {
                                    StdoutText = AbiSurfaceDiffer::formatDiff(*DiffRes, Format, AbiOnly);
                                    if (FailOnBreaking && AbiSurfaceDiffer::hasBreakingChange(*DiffRes, AbiOnly))
                                    {
                                        for (const auto& E : AbiSurfaceDiffer::filterEntries(*DiffRes, AbiOnly))
                                        {
                                            const bool IsBreak = AbiOnly ? (E.AbiImpact == AbiDiffEntry::Impact::Breaking) : (E.SourceImpact == AbiDiffEntry::Impact::Breaking || E.AbiImpact == AbiDiffEntry::Impact::Breaking);
                                            if (IsBreak)
                                            {
                                                Diagnostics.report<DiagnosticKind::ToolMetaBreakingChange>({}, E.EntityName, E.Description);
                                            }
                                        }
                                        ExitCode = ToolExitCode::CheckFailed;
                                    }
                                }
                            }
                        }
                    }
                }
                else if (Sub == "verify-link")
                {
                    if (MetaClosure.empty())
                    {
                        Diagnostics.report<DiagnosticKind::DriverMissingInput>({}, ToolName, "verify-link requires at least one --meta PKG=PATH");
                        ExitCode = ToolExitCode::InvocationFailed;
                    }
                    else
                    {
                        auto TargetSpec = TargetSpecResolver::resolve(TargetInput);
                        if (!TargetSpec)
                        {
                            Diagnostics.report(std::move(TargetSpec.error()));
                            ExitCode = ToolExitCode::InvocationFailed;
                        }
                        else
                        {
                            PackageStoreRegistry Reg(ResourceRoots);
                            bool LoadedOk = true;
                            for (const auto& [Pkg, Path] : MetaClosure)
                            {
                                if (auto R = Reg.loadAndRegisterPackage(Pkg, Path, true); !R)
                                {
                                    ExitCode = reportMetaError(Diagnostics, R.error());
                                    LoadedOk = false;
                                    break;
                                }
                            }
                            if (LoadedOk)
                            {
                                if (auto Wired = Reg.wireAndVerifyAllDependencies(); !Wired)
                                {
                                    ExitCode = reportMetaError(Diagnostics, Wired.error());
                                }
                                else if (auto Ver = ProgramLinkVerifier::verify(Reg, TargetSpec->Target, {}, RequirePic); !Ver)
                                {
                                    if (const auto* ME = std::get_if<MetaError>(&Ver.error()))
                                    {
                                        ExitCode = reportMetaError(Diagnostics, *ME);
                                    }
                                    else if (const auto* Conflict = std::get_if<ProgramLinkConflict>(&Ver.error()))
                                    {
                                        Diagnostics.report<DiagnosticKind::CodeGenProgramLinkConflict>({}, Conflict->Context, Conflict->Description);
                                        ExitCode = ToolExitCode::CheckFailed;
                                    }
                                }
                                else
                                {
                                    std::vector<PackageStartupManifest> Manifests;
                                    bool StartupOk = true;
                                    for (const auto& Store : Reg.stores())
                                    {
                                        auto SM = Store->readStartupManifest();
                                        if (!SM)
                                        {
                                            ExitCode = reportMetaError(Diagnostics, SM.error());
                                            StartupOk = false;
                                            break;
                                        }
                                        Manifests.push_back(std::move(*SM));
                                    }
                                    if (StartupOk)
                                    {
                                        std::vector<ProgramInitHookDesc> AllHooks;
                                        std::vector<ProgramModuleDynamicInitDesc> AllDynamicInits;
                                        std::vector<ProgramModuleDepDesc> AllModuleEdges;
                                        std::vector<ProgramInstanceStartupDesc> AllInstanceStartups;
                                        std::vector<ProgramStaticExitDesc> AllStaticExits;
                                        for (const auto& SM : Manifests)
                                        {
                                            AllHooks.insert(AllHooks.end(), SM.InitHooks.begin(), SM.InitHooks.end());
                                            AllDynamicInits.insert(AllDynamicInits.end(), SM.ModuleDynamicInits.begin(), SM.ModuleDynamicInits.end());
                                            AllModuleEdges.insert(AllModuleEdges.end(), SM.ModuleDependencies.begin(), SM.ModuleDependencies.end());
                                            AllInstanceStartups.insert(AllInstanceStartups.end(), SM.InstanceStartups.begin(), SM.InstanceStartups.end());
                                            AllStaticExits.insert(AllStaticExits.end(), SM.StaticExits.begin(), SM.StaticExits.end());
                                        }
                                        auto Plan = ink::sema::InitHookScheduler::scheduleProgramStartup(AllHooks, AllDynamicInits, AllModuleEdges, AllInstanceStartups, AllStaticExits);
                                        if (!Plan)
                                        {
                                            Diagnostics.report(std::move(Plan.error()));
                                            ExitCode = ToolExitCode::CheckFailed;
                                        }
                                        else
                                        {
                                            StdoutText = Format == OutputFormat::Json ? "{\"status\":\"ok\",\"packages\":" + std::to_string(Reg.stores().size()) + "}\n" : "OK (" + std::to_string(Reg.stores().size()) + " packages verified)\n";
                                        }
                                    }
                                }
                            }
                        }
                    }
                }
                else
                {
                    Diagnostics.report<DiagnosticKind::DriverInvalidArgument>({}, Sub, "unknown subcommand");
                    ExitCode = ToolExitCode::InvocationFailed;
                }
            }
        }
    }

    if (!StdoutText.empty())
    {
        writeRecord(*StdoutLog, spdlog::level::info, std::move(StdoutText));
    }
    StructuredDiagnosticFormatter Formatter(Sources, Common.ErrorStyle, cli::useColor(Common.ErrorStyle, Common.Color));
    if (Common.ErrorStyle == DiagnosticOutputStyle::Sarif210 && (!Collector.diagnostics().empty() || (!Common.ShowHelp && !Common.ShowVersion)))
    {
        writeRecord(*StderrLog, spdlog::level::err, Formatter.formatSarifLog(Collector.diagnostics(), ToolName, DefaultInkVersion.toString(), false));
    }
    else
    {
        for (const auto& Entry : Collector.diagnostics())
        {
            writeRecord(*StderrLog, spdlog::level::err, Formatter.formatDiagnostic(Entry));
        }
    }
    return ExitCode;
}
