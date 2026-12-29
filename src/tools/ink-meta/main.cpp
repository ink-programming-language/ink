#include "ink/core/config/config_manager.h"
#include "ink/core/diagnostic/diagnostic_consumer.h"
#include "ink/core/diagnostic/diagnostic_engine.h"
#include "ink/core/diagnostic/structured_diagnostic_formatter.h"
#include "ink/core/diagnostic/tool_exit_code.h"
#include "ink/core/source/source_manager.h"
#include "ink/core/support/macro_utils.h"
#include "ink/core/support/native_path.h"
#include "ink/inkmeta/container_reader.h"
#include "ink/inkmeta/package_metadata_store.h"
#include "ink/inkmeta/program_link_verifier.h"
#include "ink/sema/emission/init_hook_scheduler.h"
#include "ink/toolchain/driver/driver_options.h"
#include "ink/toolchain/inspect/abi_differ.h"
#include "ink/toolchain/inspect/meta_inspector.h"

#include <spdlog/logger.h>
#include <spdlog/sinks/stdout_sinks.h>

#include <memory>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#if defined(_WIN32)
#include <windows.h>
#include <shellapi.h>
#endif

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

    std::optional<std::pair<std::string, std::string>> splitKeyValue(std::string_view Arg)
    {
        const std::size_t Eq = Arg.find('=');
        if (Eq == std::string_view::npos || Eq == 0U || Eq + 1U >= Arg.size())
        {
            return std::nullopt;
        }
        return std::make_pair(std::string(Arg.substr(0U, Eq)), std::string(Arg.substr(Eq + 1U)));
    }

    int reportMetaError(ink::core::DiagnosticEngine& Diagnostics, const ink::inkmeta::MetaError& Error)
    {
        switch (Error.Kind)
        {
        case ink::inkmeta::MetaErrorKind::Io:
            Diagnostics.report<ink::core::DiagnosticKind::DriverSourceReadFailed>({}, Error.ArtifactPath, Error.Message);
            return ink::core::ToolExitCode::InvocationFailed;
        case ink::inkmeta::MetaErrorKind::ContainerCorrupted:
            Diagnostics.report<ink::core::DiagnosticKind::InkMetaContainerCorrupted>({}, Error.ArtifactPath, Error.Message);
            break;
        case ink::inkmeta::MetaErrorKind::InvalidRecordPayload:
            Diagnostics.report<ink::core::DiagnosticKind::InkMetaInvalidRecordPayload>({}, Error.ArtifactPath, Error.Message);
            break;
        case ink::inkmeta::MetaErrorKind::IncompatibleDependency:
            Diagnostics.report<ink::core::DiagnosticKind::InkMetaIncompatibleDependency>({}, Error.ArtifactPath, Error.Message);
            break;
        case ink::inkmeta::MetaErrorKind::CapacityExceeded:
            Diagnostics.report<ink::core::DiagnosticKind::InkMetaCapacityExceeded>({}, Error.ArtifactPath, Error.Message);
            break;
        }
        return ink::core::ToolExitCode::CheckFailed;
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

    auto StdoutLog = createRawStreamLogger("ink_meta_stdout", false);
    auto StderrLog = createRawStreamLogger("ink_meta_stderr", true);

    SourceManager Sources;
    CollectingDiagnosticConsumer Collector;
    DiagnosticEngine Diagnostics(Sources);
    ScopedDiagnosticConsumer Subscription(Diagnostics, Collector);

    int ExitCode = ToolExitCode::Success;
    std::string StdoutText;
    auto Style = DiagnosticOutputStyle::Human;
    auto Color = ColorPolicy::Auto;

    const auto FullArgs = collectUtf8Arguments(Argc, Argv);
    if (!FullArgs || FullArgs->empty())
    {
        Diagnostics.report<DiagnosticKind::DriverInvalidArgument>({}, ToolName, "unable to decode command line");
        ExitCode = ToolExitCode::InvocationFailed;
    }
    else if (FullArgs->size() < 2U)
    {
        Diagnostics.report<DiagnosticKind::DriverMissingInput>({}, ToolName, "missing subcommand");
        ExitCode = ToolExitCode::InvocationFailed;
    }
    else
    {
        const std::string& Sub = (*FullArgs)[1U];
        if (Sub == "-h" || Sub == "--help")
        {
            StdoutText = helpText();
        }
        else if (Sub == "-V" || Sub == "--version")
        {
            StdoutText = std::string(ToolName) + " " + std::string(ConfigManager::defaultValue<ConfigKind::InkVersion>()) + "\n";
        }
        else
        {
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
            std::vector<std::string> Positionals;

            bool ArgOk = true;
            for (std::size_t I = 2U; I < FullArgs->size() && ArgOk; ++I)
            {
                const std::string_view Arg = (*FullArgs)[I];
                const auto NextVal = [&](std::string_view OptName) -> std::optional<std::string_view>
                {
                    if (const std::size_t Eq = Arg.find('='); Eq != std::string_view::npos)
                    {
                        return Arg.substr(Eq + 1U);
                    }
                    if (I + 1U >= FullArgs->size())
                    {
                        Diagnostics.report<DiagnosticKind::DriverInvalidArgument>({}, std::string(OptName), "option requires a value");
                        ArgOk = false;
                        return std::nullopt;
                    }
                    return (*FullArgs)[++I];
                };

                if (Arg == "-h" || Arg == "--help")
                {
                    StdoutText = helpText();
                    Positionals.clear();
                    ArgOk = false;
                    ExitCode = ToolExitCode::Success;
                    break;
                }
                else if (Arg == "--strict")
                {
                    Strict = true;
                }
                else if (Arg == "--abi-only")
                {
                    AbiOnly = true;
                }
                else if (Arg == "--fail-on-breaking")
                {
                    FailOnBreaking = true;
                }
                else if (Arg == "--require-pic")
                {
                    RequirePic = true;
                }
                else if (Arg == "--layouts")
                {
                    DumpOpts.IncludeLayouts = true;
                }
                else if (Arg == "--vtables")
                {
                    DumpOpts.IncludeVTables = true;
                }
                else if (Arg == "--itables")
                {
                    DumpOpts.IncludeInterfaceTables = true;
                }
                else if (Arg == "--startup")
                {
                    DumpOpts.IncludeStartupManifest = true;
                }
                else if (Arg == "--hir")
                {
                    DumpOpts.IncludeHirBodies = true;
                }
                else if (Arg == "--deps")
                {
                    DumpOpts.IncludeDependencies = true;
                }
                else if (Arg == "--demangle")
                {
                    DumpOpts.DemangleSymbols = true;
                }
                else if (Arg == "--no-demangle")
                {
                    DumpOpts.DemangleSymbols = false;
                }
                else if (Arg == "--format" || Arg.starts_with("--format="))
                {
                    if (auto Val = NextVal("--format"))
                    {
                        if (*Val == "json")
                        {
                            Format = OutputFormat::Json;
                        }
                        else if (*Val == "text")
                        {
                            Format = OutputFormat::Text;
                        }
                        else
                        {
                            Diagnostics.report<DiagnosticKind::DriverInvalidArgument>({}, "--format", "expected 'text' or 'json'");
                            ArgOk = false;
                        }
                    }
                }
                else if (Arg == "--section" || Arg.starts_with("--section="))
                {
                    if (auto Val = NextVal("--section"))
                    {
                        if (*Val != "all")
                        {
                            auto Sec = InkMetaInspector::parseSectionName(*Val);
                            if (!Sec)
                            {
                                Diagnostics.report<DiagnosticKind::DriverInvalidArgument>({}, "--section", "unknown section '" + std::string(*Val) + "'");
                                ArgOk = false;
                            }
                            else
                            {
                                DumpOpts.OnlySection = *Sec;
                            }
                        }
                    }
                }
                else if (Arg == "--module" || Arg.starts_with("--module="))
                {
                    if (auto Val = NextVal("--module"))
                    {
                        DumpOpts.FilterModulePath = std::string(*Val);
                    }
                }
                else if (Arg == "--symbol" || Arg.starts_with("--symbol="))
                {
                    if (auto Val = NextVal("--symbol"))
                    {
                        DumpOpts.FilterSymbolPattern = std::string(*Val);
                    }
                }
                else if (Arg == "--with-dep" || Arg.starts_with("--with-dep="))
                {
                    if (auto Val = NextVal("--with-dep"))
                    {
                        if (auto Kv = splitKeyValue(*Val))
                        {
                            WithDeps.push_back(std::move(*Kv));
                        }
                        else
                        {
                            Diagnostics.report<DiagnosticKind::DriverInvalidArgument>({}, "--with-dep", "expected PKG=PATH");
                            ArgOk = false;
                        }
                    }
                }
                else if (Arg == "--old-dep" || Arg.starts_with("--old-dep="))
                {
                    if (auto Val = NextVal("--old-dep"))
                    {
                        if (auto Kv = splitKeyValue(*Val))
                        {
                            OldDeps.push_back(std::move(*Kv));
                        }
                        else
                        {
                            Diagnostics.report<DiagnosticKind::DriverInvalidArgument>({}, "--old-dep", "expected PKG=PATH");
                            ArgOk = false;
                        }
                    }
                }
                else if (Arg == "--new-dep" || Arg.starts_with("--new-dep="))
                {
                    if (auto Val = NextVal("--new-dep"))
                    {
                        if (auto Kv = splitKeyValue(*Val))
                        {
                            NewDeps.push_back(std::move(*Kv));
                        }
                        else
                        {
                            Diagnostics.report<DiagnosticKind::DriverInvalidArgument>({}, "--new-dep", "expected PKG=PATH");
                            ArgOk = false;
                        }
                    }
                }
                else if (Arg == "--meta" || Arg.starts_with("--meta="))
                {
                    if (auto Val = NextVal("--meta"))
                    {
                        if (auto Kv = splitKeyValue(*Val))
                        {
                            MetaClosure.push_back(std::move(*Kv));
                        }
                        else
                        {
                            Diagnostics.report<DiagnosticKind::DriverInvalidArgument>({}, "--meta", "expected PKG=PATH");
                            ArgOk = false;
                        }
                    }
                }
                else if (Arg == "--resource-root" || Arg.starts_with("--resource-root="))
                {
                    if (auto Val = NextVal("--resource-root"))
                    {
                        if (auto Kv = splitKeyValue(*Val))
                        {
                            ResourceRoots.PackageNameToDirectory[Kv->first] = Kv->second;
                        }
                        else
                        {
                            Diagnostics.report<DiagnosticKind::DriverInvalidArgument>({}, "--resource-root", "expected PKG=DIR");
                            ArgOk = false;
                        }
                    }
                }
                else if (Arg == "--target" || Arg.starts_with("--target="))
                {
                    if (auto Val = NextVal("--target"))
                    {
                        TargetInput.Triple = std::string(*Val);
                    }
                }
                else if (Arg == "--target-cpu" || Arg.starts_with("--target-cpu="))
                {
                    if (auto Val = NextVal("--target-cpu"))
                    {
                        TargetInput.Cpu = std::string(*Val);
                    }
                }
                else if (Arg == "--target-feature" || Arg.starts_with("--target-feature="))
                {
                    if (auto Val = NextVal("--target-feature"))
                    {
                        TargetInput.MachineFeatures.emplace_back(*Val);
                    }
                }
                else if (Arg == "--abi-env" || Arg.starts_with("--abi-env="))
                {
                    if (auto Val = NextVal("--abi-env"))
                    {
                        TargetInput.AbiEnvironment = std::string(*Val);
                    }
                }
                else if (Arg == "--abi-flag" || Arg.starts_with("--abi-flag="))
                {
                    if (auto Val = NextVal("--abi-flag"))
                    {
                        TargetInput.AbiFlags.emplace_back(*Val);
                    }
                }
                else if (Arg == "--error-format" || Arg.starts_with("--error-format="))
                {
                    if (auto Val = NextVal("--error-format"))
                    {
                        if (*Val == "json")
                        {
                            Style = DiagnosticOutputStyle::JsonLines;
                        }
                        else if (*Val == "sarif")
                        {
                            Style = DiagnosticOutputStyle::Sarif210;
                        }
                        else if (*Val == "short")
                        {
                            Style = DiagnosticOutputStyle::Short;
                        }
                        else if (*Val == "human")
                        {
                            Style = DiagnosticOutputStyle::Human;
                        }
                        else
                        {
                            Diagnostics.report<DiagnosticKind::DriverInvalidArgument>({}, "--error-format", "unsupported error format");
                            ArgOk = false;
                        }
                    }
                }
                else if (Arg == "--color" || Arg.starts_with("--color="))
                {
                    if (auto Val = NextVal("--color"))
                    {
                        if (*Val == "never")
                        {
                            Color = ColorPolicy::Never;
                        }
                        else if (*Val == "always")
                        {
                            Color = ColorPolicy::Always;
                        }
                        else if (*Val == "auto")
                        {
                            Color = ColorPolicy::Auto;
                        }
                        else
                        {
                            Diagnostics.report<DiagnosticKind::DriverInvalidArgument>({}, "--color", "unsupported color policy");
                            ArgOk = false;
                        }
                    }
                }
                else if (Arg.starts_with('-'))
                {
                    Diagnostics.report<DiagnosticKind::DriverInvalidArgument>({}, std::string(Arg), "unknown option");
                    ArgOk = false;
                }
                else
                {
                    Positionals.emplace_back(Arg);
                }
            }

            if (!ArgOk && StdoutText.empty())
            {
                ExitCode = ToolExitCode::InvocationFailed;
            }
            else if (ArgOk)
            {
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
                                    // Also verify program startup schedule for #[init] priority group cycles.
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
    StructuredDiagnosticFormatter Formatter(Sources, Style, Color == ColorPolicy::Always);
    if (Style == DiagnosticOutputStyle::Sarif210)
    {
        constexpr auto Version = ConfigManager::defaultValue<ConfigKind::InkVersion>();
        writeRecord(*StderrLog, spdlog::level::err, Formatter.formatSarifLog(Collector.diagnostics(), ToolName, Version, false));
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
