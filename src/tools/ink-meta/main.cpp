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
#include "ink/toolchain/cli/arguments.h"
#include "ink/toolchain/cli/option_parser.h"
#include "ink/toolchain/driver/driver_options.h"
#include "ink/toolchain/inspect/abi_differ.h"
#include "ink/toolchain/inspect/meta_inspector.h"

#include <spdlog/logger.h>
#include <spdlog/sinks/ostream_sink.h>
#include <spdlog/sinks/stdout_sinks.h>

#include <fstream>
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
        cli::prescanDiagnosticFormat(Args, Common.ErrorStyle, Common.Color);

        cli::OptionParser TopParser("Usage: ink-meta <info|verify|dump|diff|verify-link> [OPTIONS] <ARGS...>");
        TopParser.helpSection("Subcommands:")
            .subcommand("info <FILE.inkmeta>", "Show container header, sections, manifest, and artifacts")
            .subcommand("verify <FILE.inkmeta>", "Validate container indices (or all records with --strict)")
            .subcommand("dump <FILE.inkmeta>", "Dump declarations, layouts, vtables, startup, HIR, symbols")
            .subcommand("diff <OLD.inkmeta> <NEW.inkmeta>", "Compare source API and ABI surface between two packages")
            .subcommand("verify-link --meta PKG=PATH...", "Verify cross-package link compatibility and startup order");
        cli::registerCommonOptions(TopParser, Common);

        auto TopRes = TopParser.parse(Args, cli::OptionParseOptions{.StopAtFirstPositional = true, .CaptureDoubleDashTail = false});
        if (!TopRes)
        {
            Diagnostics.report(std::move(TopRes.error()));
            ExitCode = ToolExitCode::InvocationFailed;
        }
        else if (auto Valid = Common.validate(); !Valid)
        {
            Diagnostics.report(std::move(Valid.error()));
            ExitCode = ToolExitCode::InvocationFailed;
        }
        else if (Common.ShowHelp)
        {
            StdoutText = TopParser.helpText();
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
            static constexpr cli::Choice<OutputFormat> Formats[] = {
                {"text", OutputFormat::Text},
                {"json", OutputFormat::Json},
            };

            const std::size_t SubIdx = TopRes->NextIndex;
            const std::string_view Sub = Args[SubIdx];
            const auto SubArgs = Args.subspan(SubIdx + 1U);

            std::ofstream TraceFile;
            std::shared_ptr<spdlog::logger> TraceLog;
            auto FinishSubParse = [&](cli::OptionParser& Parser) -> std::optional<cli::OptionParseResult>
            {
                auto Parsed = Parser.parse(SubArgs, cli::OptionParseOptions{.CaptureDoubleDashTail = false});
                if (!Parsed)
                {
                    Diagnostics.report(std::move(Parsed.error()));
                    ExitCode = ToolExitCode::InvocationFailed;
                    return std::nullopt;
                }
                auto Action = cli::evaluateCommonOptions(Common);
                if (!Action)
                {
                    Diagnostics.report(std::move(Action.error()));
                    ExitCode = ToolExitCode::InvocationFailed;
                    return std::nullopt;
                }
                if (*Action == cli::CommonOptionAction::ShowHelp)
                {
                    StdoutText = Parser.helpText();
                    return std::nullopt;
                }
                if (*Action == cli::CommonOptionAction::ShowVersion)
                {
                    StdoutText = std::string(ToolName) + " " + DefaultInkVersion.toString() + "\n";
                    return std::nullopt;
                }
                if (Common.Verbose && Common.LogFile.has_value() && TraceLog == nullptr)
                {
                    TraceFile.open(validatedPath(*Common.LogFile), std::ios::app | std::ios::binary);
                    if (!TraceFile)
                    {
                        Diagnostics.report(cli::invalidOption("--log-file", "could not open log file"));
                        ExitCode = ToolExitCode::InvocationFailed;
                        return std::nullopt;
                    }
                    auto FileSink = std::make_shared<spdlog::sinks::ostream_sink_mt>(TraceFile);
                    TraceLog = std::make_shared<spdlog::logger>("ink_meta_trace", FileSink);
                    TraceLog->set_pattern("%v");
                }
                if (Common.Verbose)
                {
                    auto& VerboseLog = TraceLog != nullptr ? *TraceLog : *StderrLog;
                    VerboseLog.info("ink-meta: subcommand={}", Sub);
                }
                return std::move(*Parsed);
            };

            if (Sub == "info")
            {
                OutputFormat Format = OutputFormat::Text;
                cli::OptionParser Parser("Usage: ink-meta info [OPTIONS] <FILE.inkmeta>");
                cli::registerCommonOptions(Parser, Common);
                Parser.choice("--format", "<text|json>", Formats, Format, "Output format");
                if (auto Parsed = FinishSubParse(Parser))
                {
                    if (Parsed->Positionals.size() != 1U)
                    {
                        Diagnostics.report<DiagnosticKind::DriverMissingInput>({}, ToolName, "info requires exactly one <FILE.inkmeta>");
                        ExitCode = ToolExitCode::InvocationFailed;
                    }
                    else
                    {
                        auto Reader = InkMetaContainerReader::openFile(Parsed->Positionals[0U]);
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
            }
            else if (Sub == "verify")
            {
                OutputFormat Format = OutputFormat::Text;
                bool Strict = false;
                std::vector<std::pair<std::string, std::string>> WithDeps;
                PackageResourceRootMap ResourceRoots;

                cli::OptionParser Parser("Usage: ink-meta verify [OPTIONS] <FILE.inkmeta>");
                cli::registerCommonOptions(Parser, Common);
                Parser.choice("--format", "<text|json>", Formats, Format, "Output format");
                Parser.flag("--strict", Strict, "Validate all records");
                Parser.keyValue("--with-dep", "<PKG=PATH>", WithDeps, "Dependency metadata");
                Parser.keyValueMap("--resource-root", "<PKG=DIR>", ResourceRoots.PackageNameToDirectory, "Package resource root directory");
                if (auto Parsed = FinishSubParse(Parser))
                {
                    if (Parsed->Positionals.size() != 1U)
                    {
                        Diagnostics.report<DiagnosticKind::DriverMissingInput>({}, ToolName, "verify requires exactly one <FILE.inkmeta>");
                        ExitCode = ToolExitCode::InvocationFailed;
                    }
                    else if (!Strict)
                    {
                        auto Reader = InkMetaContainerReader::openFile(Parsed->Positionals[0U]);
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
                        auto Root = Reg.loadInspectionRoot(Parsed->Positionals[0U]);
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
            }
            else if (Sub == "dump")
            {
                OutputFormat Format = OutputFormat::Text;
                MetaDumpOptions DumpOpts;
                std::vector<std::pair<std::string, std::string>> WithDeps;
                PackageResourceRootMap ResourceRoots;

                cli::OptionParser Parser("Usage: ink-meta dump [OPTIONS] <FILE.inkmeta>");
                cli::registerCommonOptions(Parser, Common);
                Parser.choice("--format", "<text|json>", Formats, Format, "Output format");
                Parser.flag("--layouts", DumpOpts.IncludeLayouts, "Include layout records");
                Parser.flag("--vtables", DumpOpts.IncludeVTables, "Include vtable records");
                Parser.flag("--itables", DumpOpts.IncludeInterfaceTables, "Include interface tables");
                Parser.flag("--startup", DumpOpts.IncludeStartupManifest, "Include startup manifest");
                Parser.flag("--hir", DumpOpts.IncludeHirBodies, "Include HIR bodies");
                Parser.flag("--deps", DumpOpts.IncludeDependencies, "Include dependency records");
                Parser.flag("--demangle", DumpOpts.DemangleSymbols, "Demangle symbol names");
                Parser.flag("--no-demangle", [&DumpOpts]() -> std::expected<void, Diagnostic>
                            {
                                DumpOpts.DemangleSymbols = false;
                                return {};
                            },
                            "Do not demangle symbol names");
                Parser.value("--section", "<SECTION|all>", [&DumpOpts](std::string_view Val) -> std::expected<void, Diagnostic>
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
                Parser.optionalString("--module", "<MODULE>", DumpOpts.FilterModulePath, "Filter dump by module path");
                Parser.optionalString("--symbol", "<PATTERN>", DumpOpts.FilterSymbolPattern, "Filter dump by symbol pattern");
                Parser.keyValue("--with-dep", "<PKG=PATH>", WithDeps, "Dependency metadata");
                Parser.keyValueMap("--resource-root", "<PKG=DIR>", ResourceRoots.PackageNameToDirectory, "Package resource root directory");

                if (auto Parsed = FinishSubParse(Parser))
                {
                    DumpOpts.Format = Format;
                    if (Parsed->Positionals.size() != 1U)
                    {
                        Diagnostics.report<DiagnosticKind::DriverMissingInput>({}, ToolName, "dump requires exactly one <FILE.inkmeta>");
                        ExitCode = ToolExitCode::InvocationFailed;
                    }
                    else
                    {
                        PackageStoreRegistry Reg(ResourceRoots);
                        auto Root = Reg.loadInspectionRoot(Parsed->Positionals[0U]);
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
            }
            else if (Sub == "diff")
            {
                OutputFormat Format = OutputFormat::Text;
                bool AbiOnly = false;
                bool FailOnBreaking = false;
                std::vector<std::pair<std::string, std::string>> OldDeps;
                std::vector<std::pair<std::string, std::string>> NewDeps;
                PackageResourceRootMap ResourceRoots;

                cli::OptionParser Parser("Usage: ink-meta diff [OPTIONS] <OLD.inkmeta> <NEW.inkmeta>");
                cli::registerCommonOptions(Parser, Common);
                Parser.choice("--format", "<text|json>", Formats, Format, "Output format");
                Parser.flag("--abi-only", AbiOnly, "Restrict diff to ABI-impacting changes");
                Parser.flag("--fail-on-breaking", FailOnBreaking, "Exit non-zero on breaking changes");
                Parser.keyValue("--old-dep", "<PKG=PATH>", OldDeps, "Old-side dependency metadata");
                Parser.keyValue("--new-dep", "<PKG=PATH>", NewDeps, "New-side dependency metadata");
                Parser.keyValueMap("--resource-root", "<PKG=DIR>", ResourceRoots.PackageNameToDirectory, "Package resource root directory");

                if (auto Parsed = FinishSubParse(Parser))
                {
                    if (Parsed->Positionals.size() != 2U)
                    {
                        Diagnostics.report<DiagnosticKind::DriverMissingInput>({}, ToolName, "diff requires <OLD.inkmeta> and <NEW.inkmeta>");
                        ExitCode = ToolExitCode::InvocationFailed;
                    }
                    else
                    {
                        PackageStoreRegistry OldReg(ResourceRoots);
                        PackageStoreRegistry NewReg(ResourceRoots);
                        auto OldRoot = OldReg.loadInspectionRoot(Parsed->Positionals[0U]);
                        auto NewRoot = OldRoot ? NewReg.loadInspectionRoot(Parsed->Positionals[1U]) : std::expected<PackageMetadataStore*, MetaError>{std::unexpected(OldRoot.error())};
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
            }
            else if (Sub == "verify-link")
            {
                OutputFormat Format = OutputFormat::Text;
                bool RequirePic = false;
                TargetSpecInput TargetInput;
                std::vector<std::pair<std::string, std::string>> MetaClosure;
                PackageResourceRootMap ResourceRoots;

                cli::OptionParser Parser("Usage: ink-meta verify-link [OPTIONS] --meta PKG=PATH...");
                cli::registerCommonOptions(Parser, Common);
                registerTargetSpecOptions(Parser, TargetInput, true);
                Parser.choice("--format", "<text|json>", Formats, Format, "Output format");
                Parser.flag("--require-pic", RequirePic, "Require PIC relocation compatibility");
                Parser.keyValue("--meta", "<PKG=PATH>", MetaClosure, "Package metadata in link closure");
                Parser.keyValueMap("--resource-root", "<PKG=DIR>", ResourceRoots.PackageNameToDirectory, "Package resource root directory");

                if (auto Parsed = FinishSubParse(Parser))
                {
                    if (!Parsed->Positionals.empty())
                    {
                        Diagnostics.report(cli::invalidOption(Parsed->Positionals.front(), "unexpected positional argument"));
                        ExitCode = ToolExitCode::InvocationFailed;
                    }
                    else if (MetaClosure.empty())
                    {
                        Diagnostics.report<DiagnosticKind::DriverMissingInput>({}, ToolName, "verify-link requires at least one --meta PKG=PATH");
                        ExitCode = ToolExitCode::InvocationFailed;
                    }
                    else
                    {
                        auto TargetSpec = TargetSpecResolver::resolve(TargetInput);
                        if (!TargetSpec)
                        {
                            ExitCode = classifyDiagnosticExitCode(TargetSpec.error());
                            Diagnostics.report(std::move(TargetSpec.error()));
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
                                    std::vector<PackageMetadataStore*> Stores;
                                    Stores.reserve(Reg.stores().size());
                                    for (const auto& Store : Reg.stores())
                                    {
                                        Stores.push_back(Store.get());
                                    }
                                    auto Plan = ProgramLinkVerifier::scheduleProgramStartup(Stores);
                                    if (!Plan)
                                    {
                                        if (const auto* ME = std::get_if<MetaError>(&Plan.error()))
                                        {
                                            ExitCode = reportMetaError(Diagnostics, *ME);
                                        }
                                        else
                                        {
                                            const auto& Diag = std::get<Diagnostic>(Plan.error());
                                            ExitCode = classifyDiagnosticExitCode(Diag);
                                            Diagnostics.report(Diag);
                                        }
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
                Diagnostics.report<DiagnosticKind::DriverInvalidArgument>({}, std::string(Sub), "unknown subcommand");
                ExitCode = ToolExitCode::InvocationFailed;
            }
        }
    }

    if (!StdoutText.empty())
    {
        writeRecord(*StdoutLog, spdlog::level::info, std::move(StdoutText));
    }
    StructuredDiagnosticFormatter Formatter(Sources, Common.ErrorStyle, cli::useColor(Common.ErrorStyle, Common.Color));
    for (const auto& Line : Formatter.formatBatch(Collector.diagnostics(), ToolName, DefaultInkVersion.toString(), false, Common.ShowHelp || Common.ShowVersion))
    {
        StderrLog->error("{}", Line);
    }
    return ExitCode;
}
