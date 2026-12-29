#include "ink/core/diagnostic/diagnostic_consumer.h"
#include "ink/core/diagnostic/diagnostic_engine.h"
#include "ink/core/diagnostic/structured_diagnostic_formatter.h"
#include "ink/core/diagnostic/tool_exit_code.h"
#include "ink/core/name/module_names.h"
#include "ink/core/source/source_manager.h"
#include "ink/core/support/file_io.h"
#include "ink/core/support/graph_scc.h"
#include "ink/core/support/hex.h"
#include "ink/core/support/macro_utils.h"
#include "ink/core/support/native_path.h"
#include "ink/core/support/sha256.h"
#include "ink/core/support/version.h"
#include "ink/inkmeta/package_metadata_store.h"
#include "ink/toolchain/cli/arguments.h"
#include "ink/toolchain/cli/option_parser.h"
#include "ink/toolchain/driver/compiler_driver.h"
#include "ink/toolchain/formats/json_mini.h"

#include <spdlog/logger.h>
#include <spdlog/sinks/stdout_sinks.h>

#include <filesystem>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace
{
    namespace fs = std::filesystem;
    namespace cli = ink::toolchain::cli;
    namespace formats = ink::toolchain::formats;
    constexpr char ToolName[] = "ink-std-build";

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

    std::optional<std::string> sha256FileHex(const fs::path& File)
    {
        auto Data = ink::core::readFileBytes(File);
        if (!Data)
        {
            return std::nullopt;
        }
        return ink::core::toLowerHex(ink::core::sha256(*Data));
    }

    struct StdPkgSpec
    {
            std::string Name;
            std::string Version = std::string(ink::core::DefaultPackageSemVer);
            std::string BootstrapMode = "normal";
            std::string RootMode = "directory";
            std::string PackageRoot;
            std::vector<std::string> Sources;
            std::vector<std::string> DirectDeps;
    };
} // namespace

int main(int Argc, char** Argv)
{
    using namespace ink::core;
    using namespace ink::toolchain::driver;
    using ink::toolchain::driver::pathToUtf8;

    auto StdoutLog = createRawStreamLogger("ink_std_build_stdout", false);
    auto StderrLog = createRawStreamLogger("ink_std_build_stderr", true);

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
        const auto CliArgs = std::span<const std::string>(*FullArgs).subspan(1U);
        cli::prescanDiagnosticFormat(CliArgs, Common.ErrorStyle, Common.Color);
        std::optional<fs::path> ManifestPath;
        std::optional<fs::path> SysrootOut;
        std::optional<fs::path> RuntimeLibIn;
        TargetSpecInput TargetIn;
        ink::codegen::CodeGenOptLevel OptLevel = ink::codegen::CodeGenOptLevel::O0;
        ink::codegen::DebugInfoLevel DebugInfo = ink::codegen::DebugInfoLevel::None;
        ink::codegen::RelocModelKind RelocModel = ink::codegen::RelocModelKind::Default;
        bool OnlyBase = false;

        cli::OptionParser Parser("Usage: ink-std-build --manifest <std_build_manifest.json> --sysroot-out <DIR> [OPTIONS]");
        cli::registerCommonOptions(Parser, Common);
        registerTargetSpecOptions(Parser, TargetIn, false);
        CodegenOptionBindings CodegenBindings;
        CodegenBindings.SetOptLevel = [&OptLevel](ink::codegen::CodeGenOptLevel Level)
        {
            OptLevel = Level;
        };
        CodegenBindings.SetDebugInfo = [&DebugInfo](ink::codegen::DebugInfoLevel Level)
        {
            DebugInfo = Level;
        };
        CodegenBindings.SetRelocModel = [&RelocModel](ink::codegen::RelocModelKind Model)
        {
            RelocModel = Model;
        };
        registerCodegenOptions(Parser, std::move(CodegenBindings));
        Parser.flag("--only-base", OnlyBase, "Build only std.builtin and std.core");
        Parser.optionalPath("--manifest", "<PATH>", ManifestPath, "Path to std_build_manifest.json");
        Parser.optionalPath("--sysroot-out", "<DIR>", SysrootOut, "Output sysroot root directory");
        Parser.optionalPath("--runtime-lib", "<PATH>", RuntimeLibIn, "Prebuilt target ink_runtime static library");

        auto ParsedArgs = Parser.parse(CliArgs, cli::OptionParseOptions{.CaptureDoubleDashTail = false});
        bool ArgOk = ParsedArgs.has_value();
        if (!ParsedArgs)
        {
            Diagnostics.report(std::move(ParsedArgs.error()));
        }
        else if (!ParsedArgs->Positionals.empty())
        {
            Diagnostics.report(cli::invalidOption(ParsedArgs->Positionals.front(), "unexpected positional argument"));
            ArgOk = false;
        }
        if (auto Valid = Common.validate(); ArgOk && !Valid)
        {
            Diagnostics.report(std::move(Valid.error()));
            ArgOk = false;
        }

        if (ArgOk && Common.ShowHelp)
        {
            StdoutText = Parser.helpText();
        }
        else if (ArgOk && Common.ShowVersion)
        {
            StdoutText = std::string(ToolName) + " " + DefaultInkVersion.toString() + "\n";
        }
        else if (!ArgOk)
        {
            ExitCode = ToolExitCode::InvocationFailed;
        }
        else if (!ManifestPath || !SysrootOut)
        {
            Diagnostics.report<DiagnosticKind::DriverMissingInput>({}, ToolName, "requires --manifest and --sysroot-out");
            ExitCode = ToolExitCode::InvocationFailed;
        }
        else
        {
            auto ResolvedTarget = TargetSpecResolver::resolve(TargetIn);
            if (!ResolvedTarget)
            {
                Diagnostics.report(std::move(ResolvedTarget.error()));
                ExitCode = ToolExitCode::InvocationFailed;
            }
            else
            {
                auto RawJsonRes = readFileText(*ManifestPath);
                if (!RawJsonRes)
                {
                    Diagnostics.report<DiagnosticKind::DriverSourceReadFailed>({}, pathToUtf8(*ManifestPath), "cannot open std build manifest");
                    ExitCode = ToolExitCode::InvocationFailed;
                }
                else
                {
                    auto Parsed = formats::parseJson(*RawJsonRes);
                    if (!Parsed || !Parsed->isObject())
                    {
                        Diagnostics.report<DiagnosticKind::DriverSourceReadFailed>({}, pathToUtf8(*ManifestPath), "invalid JSON in std build manifest");
                        ExitCode = ToolExitCode::InvocationFailed;
                    }
                    else
                    {
                        const auto* RootObj = Parsed->asObject();
                        const auto* SchemaVerVal = formats::findKey(*RootObj, "schemaVersion");
                        const auto* SchemaVer = SchemaVerVal != nullptr ? SchemaVerVal->asInt() : nullptr;
                        const auto* PkgsVal = formats::findKey(*RootObj, "packages");
                        const auto* PkgsArr = PkgsVal != nullptr ? PkgsVal->asArray() : nullptr;
                        if (SchemaVer == nullptr || *SchemaVer != 1)
                        {
                            Diagnostics.report<DiagnosticKind::DriverSourceReadFailed>({}, pathToUtf8(*ManifestPath), "unsupported or missing std build manifest 'schemaVersion' (expected 1)");
                            ExitCode = ToolExitCode::InvocationFailed;
                        }
                        else if (PkgsArr == nullptr)
                        {
                            Diagnostics.report<DiagnosticKind::DriverSourceReadFailed>({}, pathToUtf8(*ManifestPath), "missing 'packages' array");
                            ExitCode = ToolExitCode::InvocationFailed;
                        }
                        else
                        {
                            std::vector<StdPkgSpec> Specs;
                            for (const auto& Elem : *PkgsArr)
                            {
                                const auto* Obj = Elem.asObject();
                                if (Obj == nullptr)
                                {
                                    continue;
                                }
                                StdPkgSpec Spec;
                                Spec.Name = formats::getStringOr(*Obj, "name");
                                Spec.Version = formats::getStringOr(*Obj, "version", ink::core::DefaultPackageSemVer);
                                Spec.BootstrapMode = formats::getStringOr(*Obj, "bootstrapMode", "normal");
                                Spec.RootMode = formats::getStringOr(*Obj, "rootMode", "directory");
                                Spec.PackageRoot = formats::getStringOr(*Obj, "packageRoot");
                                if (const auto* SrcsVal = formats::findKey(*Obj, "sources"); SrcsVal != nullptr && SrcsVal->isArray())
                                {
                                    for (const auto& S : *SrcsVal->asArray())
                                    {
                                        if (const auto* Str = S.asString(); Str != nullptr)
                                        {
                                            Spec.Sources.push_back(*Str);
                                        }
                                    }
                                }
                                if (const auto* DepsVal = formats::findKey(*Obj, "directDependencies"); DepsVal != nullptr && DepsVal->isArray())
                                {
                                    for (const auto& D : *DepsVal->asArray())
                                    {
                                        if (const auto* Str = D.asString(); Str != nullptr)
                                        {
                                            Spec.DirectDeps.push_back(*Str);
                                        }
                                    }
                                }
                                if (OnlyBase && Spec.Name != "std.builtin" && Spec.Name != "std.core")
                                {
                                    continue;
                                }
                                Specs.push_back(std::move(Spec));
                            }

                            // Topologically order manifest packages by directDependencies so build order does not rely on JSON array ordering.
                            std::map<std::string, std::size_t> NameToSpecIdx;
                            bool GraphOk = true;
                            for (std::size_t I = 0U; I < Specs.size(); ++I)
                            {
                                if (!NameToSpecIdx.emplace(Specs[I].Name, I).second)
                                {
                                    Diagnostics.report<DiagnosticKind::DriverSourceReadFailed>({}, pathToUtf8(*ManifestPath), "duplicate std package '" + Specs[I].Name + "' in manifest");
                                    ExitCode = ToolExitCode::InvocationFailed;
                                    GraphOk = false;
                                    break;
                                }
                            }
                            std::vector<std::vector<std::size_t>> DepToDependents(Specs.size());
                            std::vector<std::vector<std::size_t>> DirectDepIndices(Specs.size());
                            if (GraphOk)
                            {
                                for (std::size_t I = 0U; I < Specs.size() && GraphOk; ++I)
                                {
                                    for (const std::string& DepName : Specs[I].DirectDeps)
                                    {
                                        const auto DepIt = NameToSpecIdx.find(DepName);
                                        if (DepIt == NameToSpecIdx.end())
                                        {
                                            Diagnostics.report<DiagnosticKind::DriverSourceReadFailed>({}, pathToUtf8(*ManifestPath), "std package '" + Specs[I].Name + "' depends on unknown package '" + DepName + "'");
                                            ExitCode = ToolExitCode::InvocationFailed;
                                            GraphOk = false;
                                            break;
                                        }
                                        if (DepIt->second == I)
                                        {
                                            Diagnostics.report<DiagnosticKind::DriverSourceReadFailed>({}, pathToUtf8(*ManifestPath), "std package dependency cycle: " + Specs[I].Name + " -> " + Specs[I].Name);
                                            ExitCode = ToolExitCode::InvocationFailed;
                                            GraphOk = false;
                                            break;
                                        }
                                        DirectDepIndices[I].push_back(DepIt->second);
                                        DepToDependents[DepIt->second].push_back(I);
                                    }
                                }
                            }
                            if (GraphOk)
                            {
                                const auto Condensation = computeCondensationGraph(Specs.size(), DepToDependents);
                                for (const auto& Comp : Condensation.Components)
                                {
                                    if (Comp.size() > 1U)
                                    {
                                        const auto Cycle = findShortestCycleInComponent(Specs.size(), Comp, [&](std::size_t Idx) -> const auto&
                                                                                        {
                                                                                            return DirectDepIndices[Idx];
                                                                                        },
                                                                                        [&](std::size_t A, std::size_t B)
                                                                                        {
                                                                                            return Specs[A].Name < Specs[B].Name;
                                                                                        });
                                        std::string CycleText;
                                        for (std::size_t C = 0U; C < Cycle.size(); ++C)
                                        {
                                            if (C > 0U)
                                            {
                                                CycleText.append(" -> ");
                                            }
                                            CycleText.append(Specs[Cycle[C]].Name);
                                        }
                                        Diagnostics.report<DiagnosticKind::DriverSourceReadFailed>({}, pathToUtf8(*ManifestPath), "std package dependency cycle: " + CycleText);
                                        ExitCode = ToolExitCode::InvocationFailed;
                                        GraphOk = false;
                                        break;
                                    }
                                }
                                if (GraphOk)
                                {
                                    const auto Order = topologicalOrderCondensation(Condensation, [&](std::size_t Left, std::size_t Right)
                                                                                    {
                                                                                        return Specs[Condensation.Components[Left].front()].Name < Specs[Condensation.Components[Right].front()].Name;
                                                                                    });
                                    std::vector<StdPkgSpec> SortedSpecs;
                                    SortedSpecs.reserve(Specs.size());
                                    for (const std::size_t CompId : Order)
                                    {
                                        SortedSpecs.push_back(std::move(Specs[Condensation.Components[CompId].front()]));
                                    }
                                    Specs = std::move(SortedSpecs);
                                }
                            }

                            const fs::path StdSourceDir = ManifestPath->parent_path();
                            const fs::path TargetDir = *SysrootOut / validatedPath(ResolvedTarget->NormalizedTriple);
                            const fs::path MetaDir = TargetDir / "meta";
                            const fs::path LibDir = TargetDir / "lib";
                            std::error_code DirEc;
                            fs::create_directories(MetaDir, DirEc);
                            fs::create_directories(LibDir, DirEc);

                            std::map<std::string, fs::path> BuiltMetas;
                            std::map<std::string, std::vector<std::string>> SpecDepsByName;
                            for (const StdPkgSpec& S : Specs)
                            {
                                SpecDepsByName[S.Name] = S.DirectDeps;
                            }
                            struct DeliveredPkg
                            {
                                    std::string Name;
                                    std::string Version;
                                    std::string BuildUuidHex;
                                    std::string MetaRelPath;
                                    std::string MetaSha256;
                                    std::vector<std::string> DirectDeps;
                                    std::vector<std::pair<std::string, std::string>> Companions;
                            };
                            std::vector<DeliveredPkg> Delivered;

                            bool AllOk = GraphOk;
                            for (const StdPkgSpec& Spec : Specs)
                            {
                                if (!AllOk)
                                {
                                    break;
                                }
                                SourceManager PkgSources;
                                DiagnosticEngine PkgDiags(PkgSources);
                                ScopedDiagnosticConsumer PkgSub(PkgDiags, Collector);
                                CompilerDriver Driver(PkgSources, PkgDiags);

                                DriverCompileRequest Req;
                                Req.PackageSemVer = Spec.Version;
                                Req.OutputCrateType = CrateType::Lib;
                                Req.HasExplicitCrateType = true;
                                Req.EmitKinds = {EmitKind::InkMeta};
                                Req.TargetInput = TargetIn;
                                Req.OptLevel = OptLevel;
                                Req.DebugInfo = DebugInfo;
                                Req.RelocModel = RelocModel;
                                Req.ExplicitSysroot = *SysrootOut;

                                if (Spec.BootstrapMode == "builtin")
                                {
                                    Req.BootstrapMode = DriverBootstrapMode::BuildingBuiltin;
                                }
                                else if (Spec.BootstrapMode == "core")
                                {
                                    Req.BootstrapMode = DriverBootstrapMode::BuildingCore;
                                }
                                else if (Spec.BootstrapMode == "std-concurrency")
                                {
                                    Req.BootstrapMode = DriverBootstrapMode::BuildingStdConcurrency;
                                }
                                else
                                {
                                    Req.BootstrapMode = DriverBootstrapMode::Normal;
                                    Req.StdPackageName = Spec.Name;
                                }

                                if (Spec.RootMode == "directory" && !Spec.PackageRoot.empty())
                                {
                                    auto Root = pathFromUtf8(Spec.PackageRoot);
                                    if (!Root)
                                    {
                                        Diagnostics.report<DiagnosticKind::DriverInvalidArgument>({}, Spec.Name, "invalid package root path");
                                        ExitCode = ToolExitCode::InvocationFailed;
                                        AllOk = false;
                                        break;
                                    }
                                    Req.PackageRoot = StdSourceDir / *Root;
                                }
                                for (const std::string& RelSrc : Spec.Sources)
                                {
                                    auto Input = pathFromUtf8(RelSrc);
                                    if (!Input || Input->empty())
                                    {
                                        Diagnostics.report<DiagnosticKind::DriverInvalidArgument>({}, Spec.Name, "invalid source path");
                                        ExitCode = ToolExitCode::InvocationFailed;
                                        AllOk = false;
                                        break;
                                    }
                                    Req.InputFiles.push_back(StdSourceDir / *Input);
                                }
                                if (!AllOk)
                                {
                                    break;
                                }

                                std::set<std::string> DirectSet(Spec.DirectDeps.begin(), Spec.DirectDeps.end());
                                std::set<std::string> ClosureSet;
                                std::vector<std::string> Queue(Spec.DirectDeps.begin(), Spec.DirectDeps.end());
                                while (!Queue.empty())
                                {
                                    std::string Cur = std::move(Queue.back());
                                    Queue.pop_back();
                                    if (!ClosureSet.insert(Cur).second)
                                    {
                                        continue;
                                    }
                                    if (const auto It = SpecDepsByName.find(Cur); It != SpecDepsByName.end())
                                    {
                                        for (const std::string& Sub : It->second)
                                        {
                                            Queue.push_back(Sub);
                                        }
                                    }
                                }
                                for (const std::string& DepPkg : ClosureSet)
                                {
                                    if (const auto It = BuiltMetas.find(DepPkg); It != BuiltMetas.end())
                                    {
                                        Req.ExternDeps.push_back({DepPkg, It->second, DirectSet.contains(DepPkg)});
                                    }
                                }

                                const fs::path OutMeta = MetaDir / (Spec.Name + ".inkmeta");
                                Req.OutputInkMetaFile = OutMeta;
                                Req.OutDir = MetaDir;

                                const auto Res = Driver.compile(Req);
                                if (!Res.Succeeded || Res.ExitCode != ToolExitCode::Success)
                                {
                                    ExitCode = Res.ExitCode == ToolExitCode::Success ? ToolExitCode::CheckFailed : Res.ExitCode;
                                    AllOk = false;
                                    break;
                                }

                                BuiltMetas[Spec.Name] = OutMeta;
                                ink::inkmeta::PackageStoreRegistry VerifyReg;
                                auto Root = VerifyReg.loadInspectionRoot(pathToUtf8(OutMeta));
                                if (!Root)
                                {
                                    auto Diag = ink::inkmeta::metaErrorToDiagnostic(Root.error());
                                    ExitCode = classifyDiagnosticExitCode(Diag);
                                    Diagnostics.report(std::move(Diag));
                                    AllOk = false;
                                    break;
                                }
                                DeliveredPkg Info;
                                Info.Name = Spec.Name;
                                Info.Version = Spec.Version;
                                Info.BuildUuidHex = toLowerHex((*Root)->buildUuid());
                                Info.MetaRelPath = "meta/" + Spec.Name + ".inkmeta";
                                Info.MetaSha256 = sha256FileHex(OutMeta).value_or("");
                                Info.DirectDeps = Spec.DirectDeps;
                                for (const auto& Comp : (*Root)->companionArtifacts())
                                {
                                    auto Path = pathFromUtf8(Comp.RelativePath);
                                    if (!Path || Path->empty())
                                    {
                                        Diagnostics.report<DiagnosticKind::DriverInvalidArgument>({}, Spec.Name, "invalid companion path");
                                        ExitCode = ToolExitCode::InvocationFailed;
                                        AllOk = false;
                                        break;
                                    }
                                    const fs::path CompAbs = MetaDir / *Path;
                                    Info.Companions.emplace_back("meta/" + Comp.RelativePath, sha256FileHex(CompAbs).value_or(""));
                                }
                                Delivered.push_back(std::move(Info));
                            }

                            if (AllOk)
                            {
                                std::optional<std::pair<std::string, std::string>> RuntimeEntry;
                                if (RuntimeLibIn.has_value())
                                {
                                    const std::string LibName = ResolvedTarget->Target.os() == ink::target::TargetOS::Windows ? "ink_runtime.lib" : "libink_runtime.a";
                                    const fs::path DstRuntime = LibDir / LibName;
                                    std::error_code CopyEc;
                                    fs::copy_file(*RuntimeLibIn, DstRuntime, fs::copy_options::overwrite_existing, CopyEc);
                                    if (CopyEc)
                                    {
                                        Diagnostics.report<DiagnosticKind::DriverArtifactWriteFailed>({}, pathToUtf8(DstRuntime), CopyEc.message());
                                        ExitCode = ToolExitCode::InvocationFailed;
                                        AllOk = false;
                                    }
                                    else
                                    {
                                        RuntimeEntry = {"lib/" + LibName, sha256FileHex(DstRuntime).value_or("")};
                                    }
                                }

                                if (AllOk)
                                {
                                    formats::JsonArray PkgEntries;
                                    PkgEntries.reserve(Delivered.size());
                                    for (const auto& P : Delivered)
                                    {
                                        formats::JsonArray DepArr;
                                        for (const auto& D : P.DirectDeps)
                                        {
                                            DepArr.push_back(formats::JsonValue{D});
                                        }
                                        formats::JsonArray CompArr;
                                        for (const auto& [CPath, CSha] : P.Companions)
                                        {
                                            formats::JsonObject CompObj;
                                            CompObj.emplace("path", formats::JsonValue{CPath});
                                            CompObj.emplace("sha256", formats::JsonValue{CSha});
                                            CompArr.push_back(formats::JsonValue{std::move(CompObj)});
                                        }
                                        formats::JsonObject PkgObj;
                                        PkgObj.emplace("name", formats::JsonValue{P.Name});
                                        PkgObj.emplace("version", formats::JsonValue{P.Version});
                                        PkgObj.emplace("buildUuid", formats::JsonValue{P.BuildUuidHex});
                                        PkgObj.emplace("metaPath", formats::JsonValue{P.MetaRelPath});
                                        PkgObj.emplace("metaSha256", formats::JsonValue{P.MetaSha256});
                                        PkgObj.emplace("directDependencies", formats::JsonValue{std::move(DepArr)});
                                        PkgObj.emplace("companions", formats::JsonValue{std::move(CompArr)});
                                        PkgEntries.push_back(formats::JsonValue{std::move(PkgObj)});
                                    }

                                    formats::JsonObject ManifestRoot;
                                    ManifestRoot.emplace("schemaVersion", formats::JsonValue{std::int64_t{1}});
                                    ManifestRoot.emplace("target", formats::JsonValue{ResolvedTarget->NormalizedTriple});
                                    ManifestRoot.emplace("complete", formats::JsonValue{!OnlyBase});
                                    if (RuntimeEntry.has_value())
                                    {
                                        formats::JsonObject RtObj;
                                        RtObj.emplace("path", formats::JsonValue{RuntimeEntry->first});
                                        RtObj.emplace("sha256", formats::JsonValue{RuntimeEntry->second});
                                        ManifestRoot.emplace("runtime", formats::JsonValue{std::move(RtObj)});
                                    }
                                    ManifestRoot.emplace("packages", formats::JsonValue{std::move(PkgEntries)});

                                    const fs::path DeliveryManifestPath = TargetDir / "delivery_manifest.json";
                                    const std::string Serialized = formats::serializeJson(formats::JsonValue{std::move(ManifestRoot)}, true) + "\n";
                                    if (auto Written = writeFileText(DeliveryManifestPath, Serialized); !Written)
                                    {
                                        Diagnostics.report<DiagnosticKind::DriverArtifactWriteFailed>({}, pathToUtf8(DeliveryManifestPath), "failed writing delivery_manifest.json");
                                        ExitCode = ToolExitCode::InvocationFailed;
                                    }
                                    else
                                    {
                                        StdoutText = "Built " + std::to_string(Delivered.size()) + " standard library package(s) for " + ResolvedTarget->NormalizedTriple + "\n";
                                    }
                                }
                            }
                        }
                    }
                }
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
    StdoutLog->flush();
    StderrLog->flush();
    return ExitCode;
}
