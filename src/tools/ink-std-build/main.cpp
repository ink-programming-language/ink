#include "ink/core/config/config_manager.h"
#include "ink/core/diagnostic/diagnostic_consumer.h"
#include "ink/core/diagnostic/diagnostic_engine.h"
#include "ink/core/diagnostic/structured_diagnostic_formatter.h"
#include "ink/core/diagnostic/tool_exit_code.h"
#include "ink/core/source/source_manager.h"
#include "ink/core/support/hex.h"
#include "ink/core/support/macro_utils.h"
#include "ink/core/support/native_path.h"
#include "ink/core/support/sha256.h"
#include "ink/inkmeta/package_metadata_store.h"
#include "ink/toolchain/driver/compiler_driver.h"

#include <llvm/Support/JSON.h>
#include <spdlog/logger.h>
#include <spdlog/sinks/stdout_sinks.h>

#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

#if defined(_WIN32)
#include <windows.h>
#include <shellapi.h>
#endif

namespace
{
    namespace fs = std::filesystem;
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

    std::string escapeJson(std::string_view Text)
    {
        std::string Out;
        Out.reserve(Text.size() + 8U);
        for (const unsigned char Ch : Text)
        {
            if (Ch == '"')
            {
                Out.append("\\\"");
            }
            else if (Ch == '\\')
            {
                Out.append("\\\\");
            }
            else if (Ch == '\n')
            {
                Out.append("\\n");
            }
            else
            {
                Out.push_back(static_cast<char>(Ch));
            }
        }
        return Out;
    }

    std::optional<std::string> sha256FileHex(const fs::path& File)
    {
        std::ifstream In(File, std::ios::binary);
        if (!In.good())
        {
            return std::nullopt;
        }
        const std::string Data((std::istreambuf_iterator<char>(In)), std::istreambuf_iterator<char>());
        const auto Digest = ink::core::sha256(std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(Data.data()), Data.size()));
        return ink::core::toLowerHex(Digest);
    }

    struct StdPkgSpec
    {
            std::string Name;
            std::string Version = "0.1.0";
            std::string BootstrapMode = "normal";
            std::string RootMode = "directory";
            std::string PackageRoot;
            std::vector<std::string> Sources;
            std::vector<std::string> DirectDeps;
    };

    std::string helpText()
    {
        return "Usage: ink-std-build --manifest <std_build_manifest.json> --sysroot-out <DIR> [OPTIONS]\n"
               "Options:\n"
               "  --manifest <PATH>      Path to std_build_manifest.json\n"
               "  --sysroot-out <DIR>    Output sysroot root directory (writes <DIR>/<triple>/meta and lib)\n"
               "  --target <TRIPLE>      Target triple (defaults to host)\n"
               "  --runtime-lib <PATH>   Prebuilt target ink_runtime static library to install\n"
               "  --only-base            Build only std.builtin and std.core\n"
               "  -O <LEVEL>             Optimization level (0, 1, 2, 3, s, z)\n"
               "  --debug-info <LEVEL>   Debug info level (none, line-tables, full)\n"
               "  --reloc-model <MODEL>  Relocation model (default, static, pic)\n";
    }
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

    int ExitCode = ToolExitCode::Success;
    std::string StdoutText;

    const auto FullArgs = collectUtf8Arguments(Argc, Argv);
    if (!FullArgs || FullArgs->empty())
    {
        Diagnostics.report<DiagnosticKind::DriverInvalidArgument>({}, ToolName, "unable to decode command line");
        ExitCode = ToolExitCode::InvocationFailed;
    }
    else
    {
        std::optional<fs::path> ManifestPath;
        std::optional<fs::path> SysrootOut;
        std::optional<fs::path> RuntimeLibIn;
        TargetSpecInput TargetIn;
        ink::codegen::CodeGenOptLevel OptLevel = ink::codegen::CodeGenOptLevel::O0;
        ink::codegen::DebugInfoLevel DebugInfo = ink::codegen::DebugInfoLevel::None;
        ink::codegen::RelocModelKind RelocModel = ink::codegen::RelocModelKind::Default;
        bool OnlyBase = false;
        bool ShowHelp = false;
        bool ShowVersion = false;
        bool ArgOk = true;

        for (std::size_t I = 1U; I < FullArgs->size() && ArgOk; ++I)
        {
            const std::string_view Arg = (*FullArgs)[I];
            const auto NextVal = [&](std::string_view Opt) -> std::optional<std::string_view>
            {
                if (const std::size_t Eq = Arg.find('='); Eq != std::string_view::npos)
                {
                    return Arg.substr(Eq + 1U);
                }
                if (I + 1U >= FullArgs->size())
                {
                    Diagnostics.report<DiagnosticKind::DriverInvalidArgument>({}, std::string(Opt), "option requires a value");
                    ArgOk = false;
                    return std::nullopt;
                }
                return (*FullArgs)[++I];
            };

            if (Arg == "-h" || Arg == "--help")
            {
                ShowHelp = true;
                break;
            }
            if (Arg == "-V" || Arg == "--version")
            {
                ShowVersion = true;
                break;
            }
            if (Arg == "--only-base")
            {
                OnlyBase = true;
            }
            else if (Arg == "--manifest" || Arg.starts_with("--manifest="))
            {
                if (auto V = NextVal("--manifest"))
                {
                    ManifestPath = pathFromUtf8(*V).value_or(fs::path(*V));
                }
            }
            else if (Arg == "--sysroot-out" || Arg.starts_with("--sysroot-out="))
            {
                if (auto V = NextVal("--sysroot-out"))
                {
                    SysrootOut = pathFromUtf8(*V).value_or(fs::path(*V));
                }
            }
            else if (Arg == "--runtime-lib" || Arg.starts_with("--runtime-lib="))
            {
                if (auto V = NextVal("--runtime-lib"))
                {
                    RuntimeLibIn = pathFromUtf8(*V).value_or(fs::path(*V));
                }
            }
            else if (Arg == "--target" || Arg.starts_with("--target="))
            {
                if (auto V = NextVal("--target"))
                {
                    TargetIn.Triple = std::string(*V);
                }
            }
            else if (Arg == "--abi-env" || Arg.starts_with("--abi-env="))
            {
                if (auto V = NextVal("--abi-env"))
                {
                    TargetIn.AbiEnvironment = std::string(*V);
                }
            }
            else if (Arg == "--abi-flag" || Arg.starts_with("--abi-flag="))
            {
                if (auto V = NextVal("--abi-flag"))
                {
                    TargetIn.AbiFlags.push_back(std::string(*V));
                }
            }
            else if (Arg == "--debug-info" || Arg.starts_with("--debug-info="))
            {
                if (auto V = NextVal("--debug-info"))
                {
                    if (auto D = ink::codegen::parseDebugInfoLevel(*V))
                    {
                        DebugInfo = *D;
                    }
                    else
                    {
                        Diagnostics.report<DiagnosticKind::DriverInvalidArgument>({}, "--debug-info", "invalid level");
                        ArgOk = false;
                    }
                }
            }
            else if (Arg == "--reloc-model" || Arg.starts_with("--reloc-model="))
            {
                if (auto V = NextVal("--reloc-model"))
                {
                    if (auto R = ink::codegen::parseRelocModelKind(*V))
                    {
                        RelocModel = *R;
                    }
                    else
                    {
                        Diagnostics.report<DiagnosticKind::DriverInvalidArgument>({}, "--reloc-model", "invalid reloc model");
                        ArgOk = false;
                    }
                }
            }
            else if (Arg == "-O" || Arg.starts_with("-O"))
            {
                std::string_view LevelStr;
                if (Arg == "-O")
                {
                    if (auto V = NextVal("-O"))
                    {
                        LevelStr = *V;
                    }
                }
                else
                {
                    LevelStr = Arg.substr(2U);
                }
                if (ArgOk)
                {
                    if (auto L = ink::codegen::parseCodeGenOptLevel("O" + std::string(LevelStr)))
                    {
                        OptLevel = *L;
                    }
                    else
                    {
                        Diagnostics.report<DiagnosticKind::DriverInvalidArgument>({}, "-O", "invalid optimization level");
                        ArgOk = false;
                    }
                }
            }
            else
            {
                Diagnostics.report<DiagnosticKind::DriverInvalidArgument>({}, std::string(Arg), "unknown option");
                ArgOk = false;
            }
        }

        if (ShowHelp)
        {
            StdoutText = helpText();
        }
        else if (ShowVersion)
        {
            StdoutText = std::string(ToolName) + " " + std::string(ConfigManager::defaultValue<ConfigKind::InkVersion>()) + "\n";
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
                std::ifstream In(*ManifestPath, std::ios::binary);
                if (!In.good())
                {
                    Diagnostics.report<DiagnosticKind::DriverSourceReadFailed>({}, pathToUtf8(*ManifestPath), "cannot open std build manifest");
                    ExitCode = ToolExitCode::InvocationFailed;
                }
                else
                {
                    const std::string RawJson((std::istreambuf_iterator<char>(In)), std::istreambuf_iterator<char>());
                    auto Parsed = llvm::json::parse(RawJson);
                    if (!Parsed || Parsed->getAsObject() == nullptr)
                    {
                        if (!Parsed)
                        {
                            llvm::consumeError(Parsed.takeError());
                        }
                        Diagnostics.report<DiagnosticKind::DriverSourceReadFailed>({}, pathToUtf8(*ManifestPath), "invalid JSON in std build manifest");
                        ExitCode = ToolExitCode::InvocationFailed;
                    }
                    else
                    {
                        const auto* RootObj = Parsed->getAsObject();
                        const auto* PkgsArr = RootObj->getArray("packages");
                        if (PkgsArr == nullptr)
                        {
                            Diagnostics.report<DiagnosticKind::DriverSourceReadFailed>({}, pathToUtf8(*ManifestPath), "missing 'packages' array");
                            ExitCode = ToolExitCode::InvocationFailed;
                        }
                        else
                        {
                            std::vector<StdPkgSpec> Specs;
                            for (const auto& Elem : *PkgsArr)
                            {
                                const auto* Obj = Elem.getAsObject();
                                if (Obj == nullptr)
                                {
                                    continue;
                                }
                                StdPkgSpec Spec;
                                Spec.Name = Obj->getString("name").value_or("").str();
                                Spec.Version = Obj->getString("version").value_or("0.1.0").str();
                                Spec.BootstrapMode = Obj->getString("bootstrapMode").value_or("normal").str();
                                Spec.RootMode = Obj->getString("rootMode").value_or("directory").str();
                                Spec.PackageRoot = Obj->getString("packageRoot").value_or("").str();
                                if (const auto* Srcs = Obj->getArray("sources"))
                                {
                                    for (const auto& S : *Srcs)
                                    {
                                        if (auto Str = S.getAsString())
                                        {
                                            Spec.Sources.push_back(Str->str());
                                        }
                                    }
                                }
                                if (const auto* Deps = Obj->getArray("directDependencies"))
                                {
                                    for (const auto& D : *Deps)
                                    {
                                        if (auto Str = D.getAsString())
                                        {
                                            Spec.DirectDeps.push_back(Str->str());
                                        }
                                    }
                                }
                                if (OnlyBase && Spec.Name != "std.builtin" && Spec.Name != "std.core")
                                {
                                    continue;
                                }
                                Specs.push_back(std::move(Spec));
                            }

                            const fs::path StdSourceDir = ManifestPath->parent_path();
                            const fs::path TargetDir = *SysrootOut / pathFromUtf8(ResolvedTarget->NormalizedTriple).value_or(fs::path(ResolvedTarget->NormalizedTriple));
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

                            bool AllOk = true;
                            for (const StdPkgSpec& Spec : Specs)
                            {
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
                                    Req.PackageRoot = StdSourceDir / pathFromUtf8(Spec.PackageRoot).value_or(fs::path(Spec.PackageRoot));
                                }
                                for (const std::string& RelSrc : Spec.Sources)
                                {
                                    Req.InputFiles.push_back(StdSourceDir / pathFromUtf8(RelSrc).value_or(fs::path(RelSrc)));
                                }

                                // Provide direct dependencies plus exact transitive closure of Spec.DirectDeps only.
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
                                    Diagnostics.report<DiagnosticKind::InkMetaContainerCorrupted>({}, pathToUtf8(OutMeta), Root.error().Message);
                                    ExitCode = ToolExitCode::CheckFailed;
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
                                    const fs::path CompAbs = MetaDir / pathFromUtf8(Comp.RelativePath).value_or(fs::path(Comp.RelativePath));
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
                                    std::ostringstream Out;
                                    Out << "{\n";
                                    Out << "  \"schemaVersion\": 1,\n";
                                    Out << "  \"target\": \"" << escapeJson(ResolvedTarget->NormalizedTriple) << "\",\n";
                                    Out << "  \"complete\": " << (OnlyBase ? "false" : "true") << ",\n";
                                    if (RuntimeEntry.has_value())
                                    {
                                        Out << "  \"runtime\": {\"path\": \"" << escapeJson(RuntimeEntry->first) << "\", \"sha256\": \"" << RuntimeEntry->second << "\"},\n";
                                    }
                                    Out << "  \"packages\": [\n";
                                    for (std::size_t I = 0U; I < Delivered.size(); ++I)
                                    {
                                        const auto& P = Delivered[I];
                                        Out << "    {\"name\": \"" << escapeJson(P.Name) << "\", \"version\": \"" << escapeJson(P.Version) << "\", \"buildUuid\": \"" << P.BuildUuidHex << "\", \"metaPath\": \"" << escapeJson(P.MetaRelPath) << "\", \"metaSha256\": \"" << P.MetaSha256 << "\", \"directDependencies\": [";
                                        for (std::size_t D = 0U; D < P.DirectDeps.size(); ++D)
                                        {
                                            if (D > 0U)
                                            {
                                                Out << ", ";
                                            }
                                            Out << "\"" << escapeJson(P.DirectDeps[D]) << "\"";
                                        }
                                        Out << "], \"companions\": [";
                                        for (std::size_t C = 0U; C < P.Companions.size(); ++C)
                                        {
                                            if (C > 0U)
                                            {
                                                Out << ", ";
                                            }
                                            Out << "{\"path\": \"" << escapeJson(P.Companions[C].first) << "\", \"sha256\": \"" << P.Companions[C].second << "\"}";
                                        }
                                        Out << "]}" << (I + 1U < Delivered.size() ? "," : "") << "\n";
                                    }
                                    Out << "  ]\n";
                                    Out << "}\n";
                                    const fs::path DeliveryManifestPath = TargetDir / "delivery_manifest.json";
                                    std::ofstream ManifestOut(DeliveryManifestPath, std::ios::binary | std::ios::trunc);
                                    ManifestOut << std::move(Out).str();
                                    ManifestOut.close();
                                    if (!ManifestOut.good())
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
    StructuredDiagnosticFormatter Formatter(Sources, DiagnosticOutputStyle::Human, false);
    for (const auto& Entry : Collector.diagnostics())
    {
        writeRecord(*StderrLog, spdlog::level::err, Formatter.formatDiagnostic(Entry));
    }
    StdoutLog->flush();
    StderrLog->flush();
    return ExitCode;
}
