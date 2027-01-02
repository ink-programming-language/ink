#include "ink/core/diagnostic/diagnostic_builder.h"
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
#include "ink/toolchain/driver/program_linker.h"
#include "ink/toolchain/formats/delivery_manifest.h"
#include "ink/toolchain/formats/json_mini.h"

#include <spdlog/logger.h>
#include <spdlog/sinks/ostream_sink.h>
#include <spdlog/sinks/stdout_sinks.h>

#include <atomic>
#include <chrono>
#include <expected>
#include <filesystem>
#include <fstream>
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
    using namespace ink::core;
    using namespace ink::toolchain::driver;
    using ink::toolchain::driver::pathToUtf8;

    constexpr char ToolName[] = "ink-std-build";

    std::atomic<std::uint64_t> StageNonce{1U};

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

    std::expected<std::string, Diagnostic> sha256FileHexChecked(const fs::path& File)
    {
        auto Digest = sha256File(File);
        if (!Digest)
        {
            return std::unexpected(makeDiagnostic<DiagnosticKind::DriverSourceReadFailed>({}, pathToUtf8(File), "failed hashing file: " + Digest.error().message()));
        }
        return toLowerHex(*Digest);
    }

    struct StdPkgSpec
    {
            std::string Name;
            std::string Version = std::string(DefaultPackageSemVer);
            DriverBootstrapMode BootstrapMode = DriverBootstrapMode::Normal;
            std::string RootMode = "directory";
            std::string PackageRoot;
            std::vector<std::string> Sources;
            std::vector<std::string> DirectDeps;
    };

    struct StdBuildCliConfig
    {
            cli::CommonOptions Common;
            std::optional<fs::path> ManifestPath;
            std::optional<fs::path> SysrootOut;
            std::optional<fs::path> RuntimeLibIn;
            std::vector<std::pair<std::string, fs::path>> SupportLibsIn;
            TargetSpecInput TargetIn;
            DriverBuildMode BuildMode = DriverBuildMode::Debug;
            std::optional<ink::codegen::CodeGenOptLevel> OptLevel;
            ink::codegen::DebugInfoLevel DebugInfo = ink::codegen::DebugInfoLevel::None;
            ink::codegen::RelocModelKind RelocModel = ink::codegen::RelocModelKind::Default;
            bool OnlyBase = false;
    };

    bool isKnownSupportLibKind(std::string_view Kind) noexcept
    {
        return Kind == "compiler-rt" || Kind == "libgcc" || Kind == "libatomic" || Kind == "unwind";
    }

    std::expected<std::vector<StdPkgSpec>, Diagnostic> loadAndSortStdManifest(const fs::path& ManifestPath, bool OnlyBase)
    {
        const std::string ManifestUtf8 = pathToUtf8(ManifestPath);
        auto RawJsonRes = readFileText(ManifestPath);
        if (!RawJsonRes)
        {
            return std::unexpected(makeDiagnostic<DiagnosticKind::DriverSourceReadFailed>({}, ManifestUtf8, "cannot open std build manifest"));
        }
        auto Parsed = formats::parseJson(*RawJsonRes);
        if (!Parsed || !Parsed->isObject())
        {
            return std::unexpected(makeDiagnostic<DiagnosticKind::DriverSourceReadFailed>({}, ManifestUtf8, "invalid JSON in std build manifest"));
        }
        const auto& RootObj = *Parsed->asObject();
        const auto* SchemaVerVal = formats::findKey(RootObj, "schemaVersion");
        const auto* SchemaVer = SchemaVerVal != nullptr ? SchemaVerVal->asInt() : nullptr;
        if (SchemaVer == nullptr || *SchemaVer != 1)
        {
            return std::unexpected(makeDiagnostic<DiagnosticKind::DriverSourceReadFailed>({}, ManifestUtf8, "unsupported or missing std build manifest 'schemaVersion' (expected 1)"));
        }
        const auto* PkgsVal = formats::findKey(RootObj, "packages");
        const auto* PkgsArr = PkgsVal != nullptr ? PkgsVal->asArray() : nullptr;
        if (PkgsArr == nullptr)
        {
            return std::unexpected(makeDiagnostic<DiagnosticKind::DriverSourceReadFailed>({}, ManifestUtf8, "missing 'packages' array"));
        }

        std::vector<StdPkgSpec> Specs;
        for (const auto& Elem : *PkgsArr)
        {
            const auto* Obj = Elem.asObject();
            if (Obj == nullptr)
            {
                return std::unexpected(makeDiagnostic<DiagnosticKind::DriverSourceReadFailed>({}, ManifestUtf8, "malformed non-object entry in 'packages' array"));
            }
            StdPkgSpec Spec;
            const auto* NameStr = formats::findString(*Obj, "name");
            if (NameStr == nullptr || NameStr->empty())
            {
                return std::unexpected(makeDiagnostic<DiagnosticKind::DriverSourceReadFailed>({}, ManifestUtf8, "package entry missing non-empty 'name'"));
            }
            if (NameStr->find('/') != std::string::npos || NameStr->find('\\') != std::string::npos || NameStr->find("..") != std::string::npos)
            {
                return std::unexpected(makeDiagnostic<DiagnosticKind::DriverInvalidArgument>({}, *NameStr, "package name must not contain path separators or '..'"));
            }
            Spec.Name = *NameStr;
            Spec.Version = formats::getStringOr(*Obj, "version", DefaultPackageSemVer);
            const std::string ModeStr = formats::getStringOr(*Obj, "bootstrapMode", "normal");
            const auto Mode = parseAnyBootstrapMode(ModeStr);
            if (!Mode)
            {
                return std::unexpected(makeDiagnostic<DiagnosticKind::DriverInvalidArgument>({}, Spec.Name, "unknown bootstrapMode '" + ModeStr + "'"));
            }
            Spec.BootstrapMode = *Mode;
            Spec.RootMode = formats::getStringOr(*Obj, "rootMode", "directory");
            if (Spec.RootMode != "single-file" && Spec.RootMode != "directory")
            {
                return std::unexpected(makeDiagnostic<DiagnosticKind::DriverInvalidArgument>({}, Spec.Name, "unknown rootMode '" + Spec.RootMode + "'"));
            }
            Spec.PackageRoot = formats::getStringOr(*Obj, "packageRoot");
            if (Spec.RootMode == "directory" && Spec.PackageRoot.empty())
            {
                return std::unexpected(makeDiagnostic<DiagnosticKind::DriverInvalidArgument>({}, Spec.Name, "directory rootMode requires non-empty 'packageRoot'"));
            }

            const auto* SrcsVal = formats::findKey(*Obj, "sources");
            const auto* SrcsArr = SrcsVal != nullptr ? SrcsVal->asArray() : nullptr;
            if (SrcsArr == nullptr || SrcsArr->empty())
            {
                return std::unexpected(makeDiagnostic<DiagnosticKind::DriverSourceReadFailed>({}, ManifestUtf8, "package '" + Spec.Name + "' missing non-empty 'sources' array"));
            }
            for (const auto& S : *SrcsArr)
            {
                const auto* Str = S.asString();
                if (Str == nullptr || Str->empty())
                {
                    return std::unexpected(makeDiagnostic<DiagnosticKind::DriverSourceReadFailed>({}, ManifestUtf8, "package '" + Spec.Name + "' has malformed source path entry"));
                }
                Spec.Sources.push_back(*Str);
            }
            if (const auto* DepsVal = formats::findKey(*Obj, "directDependencies"); DepsVal != nullptr)
            {
                const auto* DepsArr = DepsVal->asArray();
                if (DepsArr == nullptr)
                {
                    return std::unexpected(makeDiagnostic<DiagnosticKind::DriverSourceReadFailed>({}, ManifestUtf8, "package '" + Spec.Name + "' has malformed 'directDependencies' array"));
                }
                for (const auto& D : *DepsArr)
                {
                    const auto* Str = D.asString();
                    if (Str == nullptr || Str->empty())
                    {
                        return std::unexpected(makeDiagnostic<DiagnosticKind::DriverSourceReadFailed>({}, ManifestUtf8, "package '" + Spec.Name + "' has malformed dependency name"));
                    }
                    Spec.DirectDeps.push_back(*Str);
                }
            }
            if (OnlyBase && Spec.Name != BuiltinModulePath && Spec.Name != CoreModulePath)
            {
                continue;
            }
            Specs.push_back(std::move(Spec));
        }

        std::map<std::string, std::size_t> NameToSpecIdx;
        for (std::size_t I = 0U; I < Specs.size(); ++I)
        {
            if (!NameToSpecIdx.emplace(Specs[I].Name, I).second)
            {
                return std::unexpected(makeDiagnostic<DiagnosticKind::DriverSourceReadFailed>({}, ManifestUtf8, "duplicate std package '" + Specs[I].Name + "' in manifest"));
            }
        }
        std::vector<std::vector<std::size_t>> DepToDependents(Specs.size());
        std::vector<std::vector<std::size_t>> DirectDepIndices(Specs.size());
        for (std::size_t I = 0U; I < Specs.size(); ++I)
        {
            for (const std::string& DepName : Specs[I].DirectDeps)
            {
                const auto DepIt = NameToSpecIdx.find(DepName);
                if (DepIt == NameToSpecIdx.end())
                {
                    return std::unexpected(makeDiagnostic<DiagnosticKind::DriverSourceReadFailed>({}, ManifestUtf8, "std package '" + Specs[I].Name + "' depends on unknown package '" + DepName + "'"));
                }
                if (DepIt->second == I)
                {
                    return std::unexpected(makeDiagnostic<DiagnosticKind::DriverSourceReadFailed>({}, ManifestUtf8, "std package dependency cycle: " + Specs[I].Name + " -> " + Specs[I].Name));
                }
                DirectDepIndices[I].push_back(DepIt->second);
                DepToDependents[DepIt->second].push_back(I);
            }
        }
        auto Sorted = topologicalSortAcyclic(Specs.size(), DepToDependents, [&](std::size_t Idx) -> const auto&
                                             {
                                                 return DirectDepIndices[Idx];
                                             },
                                             [&](std::size_t A, std::size_t B)
                                             {
                                                 return Specs[A].Name < Specs[B].Name;
                                             },
                                             [&](std::size_t Idx) -> std::string_view
                                             {
                                                 return Specs[Idx].Name;
                                             });
        if (!Sorted)
        {
            return std::unexpected(makeDiagnostic<DiagnosticKind::DriverSourceReadFailed>({}, ManifestUtf8, "std package dependency cycle: " + Sorted.error()));
        }
        std::vector<StdPkgSpec> SortedSpecs;
        SortedSpecs.reserve(Specs.size());
        for (const std::uint32_t Idx : *Sorted)
        {
            SortedSpecs.push_back(std::move(Specs[Idx]));
        }
        return SortedSpecs;
    }

    struct StagingCleanupGuard
    {
            fs::path Dir;
            bool Committed = false;

            ~StagingCleanupGuard()
            {
                if (!Committed && !Dir.empty())
                {
                    std::error_code Ec;
                    fs::remove_all(Dir, Ec);
                }
            }
    };

    std::expected<void, Diagnostic> publishStagedDirectory(const fs::path& StagingDir, const fs::path& FinalTargetDir)
    {
        std::error_code Ec;
        const bool TargetExists = fs::exists(FinalTargetDir, Ec);
        if (Ec)
        {
            return std::unexpected(makeDiagnostic<DiagnosticKind::DriverArtifactWriteFailed>({}, pathToUtf8(FinalTargetDir), Ec.message()));
        }
        fs::path BackupDir;
        if (TargetExists)
        {
            const auto Stamp = std::chrono::steady_clock::now().time_since_epoch().count();
            BackupDir = FinalTargetDir.parent_path() / (FinalTargetDir.filename().string() + ".old." + std::to_string(Stamp) + "." + std::to_string(StageNonce.fetch_add(1U)));
            fs::rename(FinalTargetDir, BackupDir, Ec);
            if (Ec)
            {
                return std::unexpected(makeDiagnostic<DiagnosticKind::DriverArtifactWriteFailed>({}, pathToUtf8(FinalTargetDir), "failed rotating existing target sysroot: " + Ec.message()));
            }
        }
        fs::rename(StagingDir, FinalTargetDir, Ec);
        if (Ec)
        {
            if (!BackupDir.empty())
            {
                std::error_code RestoreEc;
                fs::rename(BackupDir, FinalTargetDir, RestoreEc);
            }
            return std::unexpected(makeDiagnostic<DiagnosticKind::DriverArtifactWriteFailed>({}, pathToUtf8(FinalTargetDir), "failed publishing staged target sysroot: " + Ec.message()));
        }
        if (!BackupDir.empty())
        {
            std::error_code CleanEc;
            fs::remove_all(BackupDir, CleanEc);
        }
        return {};
    }

    int runStdBuild(const StdBuildCliConfig& Cfg, SourceManager& Sources, DiagnosticEngine& Diagnostics, const std::shared_ptr<spdlog::logger>& TraceLog, std::string& StdoutText)
    {
        auto ResolvedTarget = TargetSpecResolver::resolve(Cfg.TargetIn);
        if (!ResolvedTarget)
        {
            Diagnostics.report(std::move(ResolvedTarget.error()));
            return ToolExitCode::InvocationFailed;
        }
        auto SpecsRes = loadAndSortStdManifest(*Cfg.ManifestPath, Cfg.OnlyBase);
        if (!SpecsRes)
        {
            Diagnostics.report(std::move(SpecsRes.error()));
            return ToolExitCode::InvocationFailed;
        }
        const auto& Specs = *SpecsRes;

        // Validate support-lib kinds and duplicates up front before compiling std packages.
        std::set<std::string> SeenSupportKinds;
        for (const auto& [Kind, SrcLib] : Cfg.SupportLibsIn)
        {
            if (!isKnownSupportLibKind(Kind))
            {
                Diagnostics.report(cli::invalidOption("--support-lib", "unknown support library kind '" + Kind + "' (expected compiler-rt, libgcc, libatomic, or unwind)"));
                return ToolExitCode::InvocationFailed;
            }
            if (!SeenSupportKinds.insert(Kind).second)
            {
                Diagnostics.report(cli::invalidOption("--support-lib", "duplicate support library kind '" + Kind + "'"));
                return ToolExitCode::InvocationFailed;
            }
            if (auto Verified = verifyStaticArchiveForTarget(pathToUtf8(SrcLib), ResolvedTarget->Target, {}, false, DiagnosticKind::DriverInvalidArgument); !Verified)
            {
                Diagnostics.report(std::move(Verified.error()));
                return ToolExitCode::InvocationFailed;
            }
        }
        if (Cfg.RuntimeLibIn.has_value())
        {
            if (auto Verified = verifyStaticArchiveForTarget(pathToUtf8(*Cfg.RuntimeLibIn), ResolvedTarget->Target, {}, true, DiagnosticKind::DriverInvalidArgument); !Verified)
            {
                Diagnostics.report(std::move(Verified.error()));
                return ToolExitCode::InvocationFailed;
            }
        }

        // Stage into a clean temporary directory under --sysroot-out so prior sysroot artifacts never bleed into the build.
        std::error_code DirEc;
        fs::create_directories(*Cfg.SysrootOut, DirEc);
        if (DirEc)
        {
            Diagnostics.report<DiagnosticKind::DriverArtifactWriteFailed>({}, pathToUtf8(*Cfg.SysrootOut), "failed creating sysroot output directory: " + DirEc.message());
            return ToolExitCode::InvocationFailed;
        }
        const auto Stamp = std::chrono::steady_clock::now().time_since_epoch().count();
        const fs::path FinalTargetDir = *Cfg.SysrootOut / validatedPath(ResolvedTarget->NormalizedTriple);
        const fs::path StagingDir = *Cfg.SysrootOut / validatedPath(".staging_" + ResolvedTarget->NormalizedTriple + "_" + std::to_string(Stamp) + "_" + std::to_string(StageNonce.fetch_add(1U)));
        const fs::path MetaDir = StagingDir / "meta";
        const fs::path LibDir = StagingDir / "lib";
        StagingCleanupGuard Cleanup{StagingDir, false};

        fs::create_directories(MetaDir, DirEc);
        if (!DirEc)
        {
            fs::create_directories(LibDir, DirEc);
        }
        if (DirEc)
        {
            Diagnostics.report<DiagnosticKind::DriverArtifactWriteFailed>({}, pathToUtf8(StagingDir), "failed creating staging directories: " + DirEc.message());
            return ToolExitCode::InvocationFailed;
        }

        const fs::path StdSourceDir = Cfg.ManifestPath->parent_path();
        std::map<std::string, fs::path> BuiltMetas;
        std::map<std::string, std::vector<std::string>> SpecDepsByName;
        for (const StdPkgSpec& S : Specs)
        {
            SpecDepsByName[S.Name] = S.DirectDeps;
        }

        formats::DeliveryManifest Manifest;
        Manifest.SchemaVersion = 1;
        Manifest.Target = ResolvedTarget->NormalizedTriple;
        Manifest.Complete = !Cfg.OnlyBase;

        for (const StdPkgSpec& Spec : Specs)
        {
            if (TraceLog != nullptr)
            {
                TraceLog->info("ink-std-build: compiling {} for {}", Spec.Name, ResolvedTarget->NormalizedTriple);
            }
            CompilerDriver Driver(Sources, Diagnostics);

            DriverCompileRequest Req;
            Req.PackageSemVer = Spec.Version;
            Req.OutputCrateType = CrateType::Lib;
            Req.HasExplicitCrateType = true;
            Req.EmitKinds = {EmitKind::InkMeta};
            Req.TargetInput = Cfg.TargetIn;
            Req.BuildMode = Cfg.BuildMode;
            Req.OptLevel = Cfg.OptLevel.value_or(Cfg.BuildMode == DriverBuildMode::Release ? ink::codegen::CodeGenOptLevel::O3 : ink::codegen::CodeGenOptLevel::O0);
            Req.DebugInfo = Cfg.DebugInfo;
            Req.RelocModel = Cfg.RelocModel;
            Req.BootstrapMode = Spec.BootstrapMode;
            if (Spec.BootstrapMode == DriverBootstrapMode::Normal || Spec.BootstrapMode == DriverBootstrapMode::NoCore)
            {
                Req.StdPackageName = Spec.Name;
            }

            if (Spec.RootMode == "directory" && !Spec.PackageRoot.empty())
            {
                auto Root = pathFromUtf8(Spec.PackageRoot);
                if (!Root)
                {
                    Diagnostics.report<DiagnosticKind::DriverInvalidArgument>({}, Spec.Name, "invalid package root path");
                    return ToolExitCode::InvocationFailed;
                }
                Req.PackageRoot = StdSourceDir / *Root;
            }
            for (const std::string& RelSrc : Spec.Sources)
            {
                auto Input = pathFromUtf8(RelSrc);
                if (!Input || Input->empty())
                {
                    Diagnostics.report<DiagnosticKind::DriverInvalidArgument>({}, Spec.Name, "invalid source path");
                    return ToolExitCode::InvocationFailed;
                }
                Req.InputFiles.push_back(StdSourceDir / *Input);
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
                return Res.ExitCode == ToolExitCode::Success ? ToolExitCode::CheckFailed : Res.ExitCode;
            }

            BuiltMetas[Spec.Name] = OutMeta;
            ink::inkmeta::PackageStoreRegistry VerifyReg;
            auto Root = VerifyReg.loadInspectionRoot(pathToUtf8(OutMeta));
            if (!Root)
            {
                auto Diag = ink::inkmeta::metaErrorToDiagnostic(Root.error());
                const int Code = classifyDiagnosticExitCode(Diag);
                Diagnostics.report(std::move(Diag));
                return Code;
            }

            auto MetaSha = sha256FileHexChecked(OutMeta);
            if (!MetaSha)
            {
                Diagnostics.report(std::move(MetaSha.error()));
                return ToolExitCode::InvocationFailed;
            }

            formats::DeliveryManifestPackage PkgInfo;
            PkgInfo.Name = Spec.Name;
            PkgInfo.Version = Spec.Version;
            PkgInfo.BuildUuid = toLowerHex((*Root)->buildUuid());
            PkgInfo.MetaPath = "meta/" + Spec.Name + ".inkmeta";
            PkgInfo.MetaSha256 = std::move(*MetaSha);
            PkgInfo.DirectDependencies = Spec.DirectDeps;
            for (const auto& Comp : (*Root)->companionArtifacts())
            {
                auto CompPath = pathFromUtf8(Comp.RelativePath);
                if (!CompPath || CompPath->empty())
                {
                    Diagnostics.report<DiagnosticKind::DriverInvalidArgument>({}, Spec.Name, "invalid companion path");
                    return ToolExitCode::InvocationFailed;
                }
                const fs::path CompAbs = MetaDir / *CompPath;
                auto CompSha = sha256FileHexChecked(CompAbs);
                if (!CompSha)
                {
                    Diagnostics.report(std::move(CompSha.error()));
                    return ToolExitCode::InvocationFailed;
                }
                PkgInfo.Companions.push_back(formats::DeliveryManifestFile{"meta/" + Comp.RelativePath, std::move(*CompSha)});
            }
            Manifest.Packages.push_back(std::move(PkgInfo));
        }

        if (Cfg.RuntimeLibIn.has_value())
        {
            const std::string LibName = staticArchiveFileName(ResolvedTarget->Target, "ink_runtime");
            const fs::path DstRuntime = LibDir / validatedPath(LibName);
            std::error_code CopyEc;
            fs::copy_file(*Cfg.RuntimeLibIn, DstRuntime, fs::copy_options::overwrite_existing, CopyEc);
            if (CopyEc)
            {
                Diagnostics.report<DiagnosticKind::DriverArtifactWriteFailed>({}, pathToUtf8(DstRuntime), CopyEc.message());
                return ToolExitCode::InvocationFailed;
            }
            auto RtSha = sha256FileHexChecked(DstRuntime);
            if (!RtSha)
            {
                Diagnostics.report(std::move(RtSha.error()));
                return ToolExitCode::InvocationFailed;
            }
            Manifest.Runtime = formats::DeliveryManifestFile{"lib/" + LibName, std::move(*RtSha)};
        }

        for (const auto& [Kind, SrcLib] : Cfg.SupportLibsIn)
        {
            const std::string FileName = staticArchiveFileName(ResolvedTarget->Target, Kind);
            auto ParsedFile = cli::parsePath(FileName, "--support-lib");
            if (!ParsedFile)
            {
                Diagnostics.report(std::move(ParsedFile.error()));
                return ToolExitCode::InvocationFailed;
            }
            const fs::path DstLib = LibDir / *ParsedFile;
            std::error_code CopyEc;
            fs::copy_file(SrcLib, DstLib, fs::copy_options::overwrite_existing, CopyEc);
            if (CopyEc)
            {
                Diagnostics.report<DiagnosticKind::DriverArtifactWriteFailed>({}, pathToUtf8(DstLib), CopyEc.message());
                return ToolExitCode::InvocationFailed;
            }
            auto LibSha = sha256FileHexChecked(DstLib);
            if (!LibSha)
            {
                Diagnostics.report(std::move(LibSha.error()));
                return ToolExitCode::InvocationFailed;
            }
            Manifest.SupportLibraries.push_back(formats::DeliveryManifestSupportLib{Kind, "lib/" + FileName, std::move(*LibSha)});
        }

        const fs::path DeliveryManifestPath = StagingDir / "delivery_manifest.json";
        if (auto Written = writeFileText(DeliveryManifestPath, formats::serializeDeliveryManifest(Manifest)); !Written)
        {
            Diagnostics.report<DiagnosticKind::DriverArtifactWriteFailed>({}, pathToUtf8(DeliveryManifestPath), "failed writing delivery_manifest.json");
            return ToolExitCode::InvocationFailed;
        }

        if (auto Published = publishStagedDirectory(StagingDir, FinalTargetDir); !Published)
        {
            Diagnostics.report(std::move(Published.error()));
            return ToolExitCode::InvocationFailed;
        }
        Cleanup.Committed = true;
        StdoutText = "Built " + std::to_string(Manifest.Packages.size()) + " standard library package(s) for " + ResolvedTarget->NormalizedTriple + "\n";
        return ToolExitCode::Success;
    }
} // namespace

int main(int Argc, char** Argv)
{
    auto StdoutLog = createRawStreamLogger("ink_std_build_stdout", false);
    auto StderrLog = createRawStreamLogger("ink_std_build_stderr", true);

    SourceManager Sources;
    CollectingDiagnosticConsumer Collector;
    DiagnosticEngine Diagnostics(Sources);
    ScopedDiagnosticConsumer Subscription(Diagnostics, Collector);

    StdBuildCliConfig Cfg;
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
        cli::prescanDiagnosticFormat(CliArgs, Cfg.Common.ErrorStyle, Cfg.Common.Color);

        cli::OptionParser Parser("Usage: ink-std-build --manifest <std_build_manifest.json> --sysroot-out <DIR> [OPTIONS]");
        cli::registerCommonOptions(Parser, Cfg.Common);
        registerTargetSpecOptions(Parser, Cfg.TargetIn, true);
        registerCodegenOptions(Parser, OptionalCodegenOptionTargets{&Cfg.OptLevel, nullptr, nullptr, nullptr, false});
        registerCodegenOptions(Parser, CodegenOptionTargets{nullptr, &Cfg.DebugInfo, &Cfg.RelocModel, nullptr, false});
        Parser.value("--build-mode", "<debug|release>", [&Cfg](std::string_view Val) -> std::expected<void, Diagnostic>
                     {
                         const auto Mode = parseDriverBuildMode(Val);
                         if (!Mode)
                         {
                             return std::unexpected(cli::invalidOption("--build-mode", "expected 'debug' or 'release'"));
                         }
                         Cfg.BuildMode = *Mode;
                         return {};
                     },
                     "Build mode passed to preprocessor (#if debug / #if release)");
        Parser.flag("--only-base", Cfg.OnlyBase, "Build only std.builtin and std.core");
        Parser.optionalPath("--manifest", "<PATH>", Cfg.ManifestPath, "Path to std_build_manifest.json");
        Parser.optionalPath("--sysroot-out", "<DIR>", Cfg.SysrootOut, "Output sysroot root directory");
        Parser.optionalPath("--runtime-lib", "<PATH>", Cfg.RuntimeLibIn, "Prebuilt target ink_runtime static library");
        Parser.value("--support-lib", "<KIND=PATH>", [&Cfg](std::string_view Val) -> std::expected<void, Diagnostic>
                     {
                         INK_TRY_ASSIGN(auto Kv, cli::splitKeyValue(Val, "--support-lib", "KIND=PATH"));
                         INK_TRY_ASSIGN(auto LibPath, cli::parsePath(Kv.second, "--support-lib"));
                         Cfg.SupportLibsIn.emplace_back(std::move(Kv.first), std::move(LibPath));
                         return {};
                     },
                     "Prebuilt target compiler support library (repeatable)");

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
        if (auto Valid = Cfg.Common.validate(); ArgOk && !Valid)
        {
            Diagnostics.report(std::move(Valid.error()));
            ArgOk = false;
        }

        std::ofstream TraceFile;
        std::shared_ptr<spdlog::logger> TraceLog;
        if (ArgOk && !Cfg.Common.ShowHelp && !Cfg.Common.ShowVersion && Cfg.Common.Verbose && Cfg.Common.LogFile.has_value())
        {
            TraceFile.open(validatedPath(*Cfg.Common.LogFile), std::ios::app | std::ios::binary);
            if (!TraceFile)
            {
                Diagnostics.report(cli::invalidOption("--log-file", "could not open log file"));
                ArgOk = false;
            }
            else
            {
                auto FileSink = std::make_shared<spdlog::sinks::ostream_sink_mt>(TraceFile);
                TraceLog = std::make_shared<spdlog::logger>("ink_std_build_trace", FileSink);
                TraceLog->set_pattern("%v");
            }
        }

        if (ArgOk && Cfg.Common.ShowHelp)
        {
            StdoutText = Parser.helpText();
        }
        else if (ArgOk && Cfg.Common.ShowVersion)
        {
            StdoutText = std::string(ToolName) + " " + DefaultInkVersion.toString() + "\n";
        }
        else if (!ArgOk)
        {
            ExitCode = ToolExitCode::InvocationFailed;
        }
        else if (!Cfg.ManifestPath || !Cfg.SysrootOut)
        {
            Diagnostics.report<DiagnosticKind::DriverMissingInput>({}, ToolName, "requires --manifest and --sysroot-out");
            ExitCode = ToolExitCode::InvocationFailed;
        }
        else
        {
            ExitCode = runStdBuild(Cfg, Sources, Diagnostics, TraceLog, StdoutText);
        }
    }

    if (!StdoutText.empty())
    {
        writeRecord(*StdoutLog, spdlog::level::info, std::move(StdoutText));
    }
    StructuredDiagnosticFormatter Formatter(Sources, Cfg.Common.ErrorStyle, cli::useColor(Cfg.Common.ErrorStyle, Cfg.Common.Color));
    for (const auto& Line : Formatter.formatBatch(Collector.diagnostics(), ToolName, DefaultInkVersion.toString(), false, Cfg.Common.ShowHelp || Cfg.Common.ShowVersion))
    {
        StderrLog->error("{}", Line);
    }
    StdoutLog->flush();
    StderrLog->flush();
    return ExitCode;
}
