#include "ink/toolchain/workspace/prebuilt_packager.h"
#include "ink/toolchain/workspace/http_registry_client.h"
#include "ink/toolchain/workspace/workspace_path.h"

#include "ink/codegen/package_compiler.h"
#include "ink/core/diagnostic/diagnostic_builder.h"
#include "ink/core/diagnostic/diagnostic_consumer.h"
#include "ink/core/name/module_names.h"
#include "ink/core/support/file_io.h"
#include "ink/core/support/hex.h"
#include "ink/core/support/macro_utils.h"
#include "ink/core/support/native_path.h"
#include "ink/frontend/context.h"
#include "ink/inkmeta/container_reader.h"
#include "ink/inkmeta/manifest_lite.h"
#include "ink/sema/diagnostics/lint_registry.h"
#include "ink/toolchain/driver/program_linker.h"
#include "ink/toolchain/formats/json_mini.h"
#include "ink/toolchain/workspace/lockfile.h"
#include "ink/toolchain/workspace/workspace_check.h"

#include <algorithm>
#include <atomic>
#include <filesystem>
#include <unordered_map>
#include <unordered_set>

namespace ink::toolchain::workspace
{
    namespace
    {
        namespace fs = std::filesystem;

        std::atomic<std::uint64_t> StageSeq{1U};

        std::expected<void, core::Diagnostic> writeTextFile(const fs::path& Path, std::string_view Text)
        {
            auto Written = core::writeFileText(Path, Text);
            if (!Written)
            {
                return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::WorkspaceCacheIoFailed>({}, utf8Path(Path), "failed to write output file: " + Written.error().message()));
            }
            return {};
        }

        struct PrebuiltManifestVariantInfo
        {
                std::string TargetKey;
                bool MarkAsDefaultVariant = false;
                std::string MetaLocator;
                std::string ArtifactLocator;
                std::string MetaShaHex;
                std::string ArtifactShaHex;
                std::string BuildUuidHex;
                std::optional<std::string> RemoteBaseUrl;
                const std::unordered_map<std::string, std::string>* StagedMetaByPkg = nullptr;
                std::string PkgStageDirUtf8;
                std::span<const inkmeta::DependentPackageSummary> DependentPackages;
        };

        std::string serializePrebuiltManifestJson(const PackageNode& Node, const PrebuiltManifestVariantInfo& Info)
        {
            formats::JsonObject Root;
            Root.emplace("package", formats::JsonValue{Node.Manifest.Name});
            Root.emplace("version", formats::JsonValue{Node.Manifest.Version.toString()});
            if (Node.Manifest.RequiredInkVersion.has_value())
            {
                Root.emplace("ink_version", formats::JsonValue{Node.Manifest.RequiredInkVersion->toString()});
            }

            formats::JsonObject FeaturesObj;
            for (const auto& [FName, Targets] : Node.Manifest.Features)
            {
                formats::JsonArray TargetArr;
                for (const auto& T : Targets)
                {
                    TargetArr.push_back(formats::JsonValue{T});
                }
                FeaturesObj.emplace(FName, formats::JsonValue{std::move(TargetArr)});
            }
            Root.emplace("features", formats::JsonValue{std::move(FeaturesObj)});

            formats::JsonArray DepsArr;
            for (const auto& Dep : Node.Manifest.Dependencies)
            {
                formats::JsonObject DepObj;
                DepObj.emplace("name", formats::JsonValue{Dep.Name});
                if (!Dep.VersionReq.empty())
                {
                    DepObj.emplace("version", formats::JsonValue{Dep.VersionReq});
                }
                if (Dep.Origin == PackageOriginKind::Sysroot)
                {
                    DepObj.emplace("sysroot", formats::JsonValue{true});
                }
                else if (Info.RemoteBaseUrl.has_value())
                {
                    DepObj.emplace("index", formats::JsonValue{*Info.RemoteBaseUrl + "/v1/packages/" + Dep.Name + "/index.json"});
                }
                else if (Info.StagedMetaByPkg != nullptr)
                {
                    if (const auto MIt = Info.StagedMetaByPkg->find(Dep.Name); MIt != Info.StagedMetaByPkg->end())
                    {
                        DepObj.emplace("meta", formats::JsonValue{LockfileManager::formatRelativeLocator(MIt->second, Info.PkgStageDirUtf8)});
                    }
                }
                if (Dep.DefaultFeatures.has_value())
                {
                    DepObj.emplace("default_features", formats::JsonValue{*Dep.DefaultFeatures});
                }
                formats::JsonArray DepFeats;
                for (const auto& F : Dep.Features)
                {
                    DepFeats.push_back(formats::JsonValue{F});
                }
                DepObj.emplace("features", formats::JsonValue{std::move(DepFeats)});
                DepsArr.push_back(formats::JsonValue{std::move(DepObj)});
            }
            Root.emplace("dependencies", formats::JsonValue{std::move(DepsArr)});

            formats::JsonObject VariantObj;
            VariantObj.emplace("target_key", formats::JsonValue{Info.TargetKey});
            VariantObj.emplace("is_default", formats::JsonValue{Info.MarkAsDefaultVariant});
            VariantObj.emplace("meta", formats::JsonValue{Info.MetaLocator});
            if (!Info.ArtifactLocator.empty())
            {
                VariantObj.emplace("artifact", formats::JsonValue{Info.ArtifactLocator});
            }
            VariantObj.emplace("sha256", formats::JsonValue{Info.MetaShaHex});
            if (!Info.ArtifactShaHex.empty())
            {
                VariantObj.emplace("artifact_sha256", formats::JsonValue{Info.ArtifactShaHex});
            }
            VariantObj.emplace("build_uuid", formats::JsonValue{Info.BuildUuidHex});

            std::vector<std::pair<std::string, bool>> SortedFeats(Node.FeatureInputs.begin(), Node.FeatureInputs.end());
            std::ranges::sort(SortedFeats, {}, &std::pair<std::string, bool>::first);
            formats::JsonArray EffFeats;
            for (const auto& [FName, FVal] : SortedFeats)
            {
                formats::JsonArray Pair;
                Pair.push_back(formats::JsonValue{FName});
                Pair.push_back(formats::JsonValue{FVal});
                EffFeats.push_back(formats::JsonValue{std::move(Pair)});
            }
            VariantObj.emplace("effective_features", formats::JsonValue{std::move(EffFeats)});

            formats::JsonArray ReqDeps;
            for (const auto& DepSummary : Info.DependentPackages)
            {
                if (DepSummary.PackageName == core::BuiltinModulePath || DepSummary.PackageName == core::CoreModulePath)
                {
                    continue;
                }
                formats::JsonArray Pair;
                Pair.push_back(formats::JsonValue{DepSummary.PackageName});
                Pair.push_back(formats::JsonValue{core::toLowerHex(DepSummary.BuildUuid)});
                ReqDeps.push_back(formats::JsonValue{std::move(Pair)});
            }
            VariantObj.emplace("required_dependency_builds", formats::JsonValue{std::move(ReqDeps)});

            formats::JsonArray VariantsArr;
            VariantsArr.push_back(formats::JsonValue{std::move(VariantObj)});
            Root.emplace("variants", formats::JsonValue{std::move(VariantsArr)});
            return formats::serializeJson(formats::JsonValue{std::move(Root)}, true) + "\n";
        }

        struct ScopedTempDir final
        {
                fs::path Path;
                bool RemoveOnExit = false;

                ~ScopedTempDir()
                {
                    if (RemoveOnExit && !Path.empty())
                    {
                        std::error_code Ignored;
                        fs::remove_all(Path, Ignored);
                    }
                }
        };
    } // namespace

    std::expected<PrebuiltPublishResult, core::Diagnostic> PrebuiltPackager::publish(const WorkspaceGraph& Graph, const PrebuiltPublishOptions& Options, core::DiagnosticEngine& Diagnostics)
    {
        PrebuiltPublishResult Result;
        Result.DryRun = Options.DryRun;

        driver::TargetSpecInput TargetIn = Options.BuildOptions.TargetSpec;
        if (Options.PrebuiltTargetTriple.has_value() && !Options.PrebuiltTargetTriple->empty())
        {
            TargetIn.Triple = *Options.PrebuiltTargetTriple;
        }
        else if (TargetIn.Triple.empty())
        {
            TargetIn.Triple = Graph.EffectiveTarget.NormalizedTriple;
        }
        INK_TRY_ASSIGN(const auto ResolvedTarget, driver::TargetSpecResolver::resolve(TargetIn));
        INK_TRY_ASSIGN(auto Archiver, driver::DefaultLinkerInvokerFactory::createArchiver(ResolvedTarget.Target));

        // Locate sysroot for bootstrap packages.
        std::optional<driver::ResolvedSysroot> ActiveSysroot = Graph.Sysroot;
        if (!ActiveSysroot.has_value() || !ActiveSysroot->Exists || !ActiveSysroot->BuiltinInkMetaPath.has_value())
        {
            driver::SysrootLocateOptions SysOpts;
            if (!Options.BuildOptions.ExplicitSysroot.empty())
            {
                INK_TRY_ASSIGN(SysOpts.ExplicitSysroot, workspacePath<core::DiagnosticKind::DriverInvalidArgument>(Options.BuildOptions.ExplicitSysroot, "--sysroot"));
            }
            SysOpts.EnvInkSysroot = Options.BuildOptions.EnvInkSysroot.has_value() ? Options.BuildOptions.EnvInkSysroot : driver::readSysrootEnvironment();
            SysOpts.ExecutablePath = Options.BuildOptions.ExecutablePath;
            SysOpts.NormalizedTriple = ResolvedTarget.NormalizedTriple;
            SysOpts.RequireTargetLibDir = false;
            auto Located = driver::SysrootLocator::locate(SysOpts);
            if (Located && Located->Exists)
            {
                ActiveSysroot = std::move(*Located);
            }
        }

        // Create an isolated staging directory (removed automatically on DryRun or error).
        ScopedTempDir StageGuard;
        {
            std::error_code Ec;
            INK_TRY_ASSIGN(const auto OutputDir, workspacePath<core::DiagnosticKind::WorkspaceCacheIoFailed>(Options.OutputDir));
            const fs::path Base = Options.DryRun || Options.OutputDir.empty() ? (fs::temp_directory_path(Ec) / ("ink-prebuilt-stage-" + std::to_string(StageSeq.fetch_add(1U)))) : OutputDir;
            INK_RETURN_UNEXPECTED_IF(Ec, core::makeDiagnostic<core::DiagnosticKind::WorkspaceCacheIoFailed>({}, utf8Path(Base), "failed to locate staging directory: " + Ec.message()));
            fs::create_directories(Base, Ec);
            INK_RETURN_UNEXPECTED_IF(Ec, core::makeDiagnostic<core::DiagnosticKind::WorkspaceCacheIoFailed>({}, utf8Path(Base), "failed to create staging directory: " + Ec.message()));
            StageGuard.Path = Base;
            StageGuard.RemoveOnExit = Options.DryRun;
        }

        const std::string TargetKey = LockfileManager::formatTargetKey(ResolvedTarget.Target);
        std::unordered_map<std::string, std::string> StagedMetaByPkg;
        std::unordered_map<std::string, std::array<std::uint8_t, 16>> StagedUuidByPkg;

        for (const std::uint32_t NodeIdx : Graph.TopologicalOrder)
        {
            const auto& Node = Graph.Nodes[NodeIdx];
            if (Node.isPrebuilt())
            {
                StagedMetaByPkg[Node.Manifest.Name] = *Node.PrebuiltInkMetaPath;
                if (Node.PrebuiltBuildUuid.has_value())
                {
                    StagedUuidByPkg[Node.Manifest.Name] = *Node.PrebuiltBuildUuid;
                }
                continue;
            }

            INK_TRY_ASSIGN(const auto PackageDir, workspacePath<core::DiagnosticKind::WorkspaceCacheIoFailed>(Node.Manifest.Name));
            const fs::path PkgStageDir = StageGuard.Path / PackageDir / core::validatedPath(Node.Manifest.Version.toString());
            std::error_code MkEc;
            fs::create_directories(PkgStageDir, MkEc);
            INK_RETURN_UNEXPECTED_IF(MkEc, core::makeDiagnostic<core::DiagnosticKind::WorkspaceCacheIoFailed>({}, utf8Path(PkgStageDir), "failed to create package staging directory: " + MkEc.message()));

            auto ResolvedReqCfg = core::resolveRequestConfig(Options.BuildOptions.Environment, Node.Manifest.LimitOverrides.rawOverrides(), Options.BuildOptions.LimitOverrides.rawOverrides(), Node.Manifest.ManifestPath);
            if (!ResolvedReqCfg)
            {
                return std::unexpected(ResolvedReqCfg.error().toDiagnostic());
            }

            codegen::PackageBuildOptions BuildOpts;
            BuildOpts.PackageName = Node.Manifest.Name;
            BuildOpts.PackageSemVer = Node.Manifest.Version.toString();
            INK_TRY_ASSIGN(const auto SourceRoot, packageSourceRoot(Node.Manifest.RootDir, Node.Manifest.SourceRootRelPath));
            BuildOpts.PackageRootDir = utf8Path(SourceRoot);
            BuildOpts.SourceFilePaths = Node.SourceFiles;
            BuildOpts.NativeProviders = Node.Manifest.NativeProviders;
            BuildOpts.Cancel = Options.BuildOptions.Cancel;
            BuildOpts.Target = ResolvedTarget.Target;
            BuildOpts.NormalizedTriple = ResolvedTarget.NormalizedTriple;
            BuildOpts.Limits = ResolvedReqCfg->Sema;
            BuildOpts.Lints = sema::LintRegistry::defaultInstance();
            BuildOpts.EnableIncremental = false;
            BuildOpts.PublishPackage = true;
            BuildOpts.DebugInfo = Graph.EffectiveProfile.DebugInfo;
            BuildOpts.OptLevel = Graph.EffectiveProfile.OptLevel;
            BuildOpts.RelocModel = Graph.EffectiveProfile.RelocModel == codegen::RelocModelKind::Default ? codegen::RelocModelKind::PIC : Graph.EffectiveProfile.RelocModel;
            BuildOpts.CodeModel = Graph.EffectiveProfile.CodeModel;
            BuildOpts.OutputInkMetaPath = utf8Path(PkgStageDir / core::validatedPath(Node.Manifest.Name + ".inkmeta"));
            BuildOpts.OutputCodeArtifactPath = utf8Path(PkgStageDir / core::validatedPath(Node.Manifest.Name + ResolvedTarget.StaticLibExtension));

            // Single-package archive callback: invokes NativeLinkerInvoker::createStaticArchive with empty PackageArtifacts and ONLY this package's ObjectPath!
            BuildOpts.BuildCompanionArchive = [&](std::string_view ObjectPath, std::string_view ArchivePath) -> std::expected<void, core::Diagnostic>
            {
                const std::string ObjStr(ObjectPath);
                const std::array<std::string, 1> SingleObj{ObjStr};
                return Archiver->createStaticArchive(ResolvedTarget.Target, {}, SingleObj, ArchivePath);
            };

            BuildOpts.PreprocOptions = buildPreprocOptions(Node, Graph.EffectiveProfile, ResolvedTarget, ResolvedReqCfg->InkVersion);

            BuildOpts.SessionOptions.Cancel = Options.BuildOptions.Cancel;
            BuildOpts.SessionOptions.CurrentPackageName = Node.Manifest.Name;
            BuildOpts.SessionOptions.PackageSemVer = Node.Manifest.Version.toString();
            BuildOpts.SessionOptions.PackageRootDir = Node.Manifest.RootDir;
            BuildOpts.SessionOptions.IsExecutableRoot = false;
            BuildOpts.SessionOptions.IsUnitTestBuild = false;
            BuildOpts.SessionOptions.Mode = toSemaBootstrapMode(Node.BootstrapMode);
            BuildOpts.SessionOptions.ComptimeFileRequest = sema::PackageFilePermission{Node.Manifest.ComptimeFileRequest.AllowComptimeAbsIo, Node.Manifest.ComptimeFileRequest.AllowComptimeOutsideIo};
            for (const auto& [Pkg, Grant] : Graph.BuildFileAccess)
            {
                BuildOpts.SessionOptions.PackageFileAccess.emplace(Pkg, sema::PackageFilePermission{Grant.AllowComptimeAbsIo, Grant.AllowComptimeOutsideIo});
            }
            BuildOpts.SessionOptions.LintOverrides = Options.BuildOptions.LintOverrides;
            BuildOpts.SessionOptions.PackageResourceRoots.emplace(Node.Manifest.Name, Node.Manifest.RootDir);

            const std::vector<std::uint32_t> Closure = Graph.transitiveClosure(NodeIdx);
            const std::unordered_set<std::uint32_t> DirectSet(Node.DirectDepIndices.begin(), Node.DirectDepIndices.end());
            std::unordered_set<std::string> DirectNames{Node.Manifest.Name};
            for (const std::uint32_t DepIdx : Closure)
            {
                const auto& DepNode = Graph.Nodes[DepIdx];
                const bool IsDir = DirectSet.contains(DepIdx);
                if (IsDir)
                {
                    DirectNames.insert(DepNode.Manifest.Name);
                }
                BuildOpts.Dependencies.push_back(codegen::DependencyInput{DepNode.Manifest.Name, StagedMetaByPkg.at(DepNode.Manifest.Name), IsDir});
                if (DepNode.ExplicitResourceRoot.has_value())
                {
                    BuildOpts.DependencyResourceRoots.PackageNameToDirectory.emplace(DepNode.Manifest.Name, *DepNode.ExplicitResourceRoot);
                    BuildOpts.SessionOptions.PackageResourceRoots.emplace(DepNode.Manifest.Name, *DepNode.ExplicitResourceRoot);
                }
                else if (!DepNode.isPrebuilt())
                {
                    BuildOpts.DependencyResourceRoots.PackageNameToDirectory.emplace(DepNode.Manifest.Name, DepNode.Manifest.RootDir);
                    BuildOpts.SessionOptions.PackageResourceRoots.emplace(DepNode.Manifest.Name, DepNode.Manifest.RootDir);
                }
            }
            if (ActiveSysroot.has_value())
            {
                if ((Node.BootstrapMode == driver::DriverBootstrapMode::Normal || Node.BootstrapMode == driver::DriverBootstrapMode::NoCore) && !Graph.findNode(core::BuiltinModulePath).has_value() && ActiveSysroot->BuiltinInkMetaPath.has_value())
                {
                    BuildOpts.Dependencies.push_back(codegen::DependencyInput{std::string(core::BuiltinModulePath), utf8Path(*ActiveSysroot->BuiltinInkMetaPath), true});
                    DirectNames.insert(std::string(core::BuiltinModulePath));
                }
                if (Node.BootstrapMode == driver::DriverBootstrapMode::Normal && !Graph.findNode(core::CoreModulePath).has_value() && ActiveSysroot->CoreInkMetaPath.has_value())
                {
                    BuildOpts.Dependencies.push_back(codegen::DependencyInput{std::string(core::CoreModulePath), utf8Path(*ActiveSysroot->CoreInkMetaPath), true});
                    DirectNames.insert(std::string(core::CoreModulePath));
                }
            }
            BuildOpts.SessionOptions.DirectDependencyPackages = std::move(DirectNames);

            core::SourceManager LocalSources;
            core::CollectingDiagnosticConsumer LocalCollector;
            core::DiagnosticEngine LocalDiag(LocalSources);
            core::ScopedDiagnosticConsumer LocalSub(LocalDiag, LocalCollector);
            frontend::FrontendContext LocalFrontend(LocalSources, LocalDiag, ResolvedReqCfg->Frontend);
            codegen::PackageCompiler Compiler(LocalFrontend);

            const codegen::PackageBuildResult BuildRes = Compiler.compilePackage(BuildOpts);
            for (const auto& D : LocalCollector.takeDiagnostics())
            {
                Diagnostics.report(D);
            }
            if (!BuildRes.Succeeded || BuildRes.PublishedPackage == nullptr)
            {
                return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::WorkspaceCacheIoFailed>({}, BuildOpts.OutputInkMetaPath, "failed to compile prebuilt artifact for package '" + Node.Manifest.Name + "'"));
            }

            std::array<std::uint8_t, 16> BuildUuid{};
            const auto UuidSpan = BuildRes.PublishedPackage->buildUuid();
            std::copy(UuidSpan.begin(), UuidSpan.end(), BuildUuid.begin());

            std::string CompanionRelPath;
            std::array<std::uint8_t, 32> ArchiveSha{};
            for (const auto& Art : BuildRes.PublishedPackage->companionArtifacts())
            {
                if (Art.Kind == inkmeta::CompanionArtifactKind::StaticArchive || Art.Kind == inkmeta::CompanionArtifactKind::ObjectFile)
                {
                    CompanionRelPath = Art.RelativePath;
                    ArchiveSha = Art.Sha256;
                    break;
                }
            }
            INK_TRY_ASSIGN(const auto MetaSha, LockfileManager::computeFileSha256(BuildOpts.OutputInkMetaPath));

            StagedMetaByPkg[Node.Manifest.Name] = BuildOpts.OutputInkMetaPath;
            StagedUuidByPkg[Node.Manifest.Name] = BuildUuid;

            // Emit manifest.json and index.json describing this prebuilt variant and feature declarations.
            const std::string MetaShaHex = core::toLowerHex(MetaSha);
            const std::string BuildUuidHex = core::toLowerHex(BuildUuid);
            const std::string LocalManifestBody = serializePrebuiltManifestJson(Node, PrebuiltManifestVariantInfo{TargetKey, Options.MarkAsDefaultVariant, Node.Manifest.Name + ".inkmeta", CompanionRelPath, MetaShaHex, {}, BuildUuidHex, std::nullopt, &StagedMetaByPkg, utf8Path(PkgStageDir), BuildRes.PublishedPackage->dependentPackages()});

            const fs::path ManifestJsonPath = PkgStageDir / "manifest.json";
            INK_TRY(writeTextFile(ManifestJsonPath, LocalManifestBody));

            const fs::path IndexJsonPath = StageGuard.Path / PackageDir / "index.json";
            formats::JsonObject VersionObj;
            VersionObj.emplace("version", formats::JsonValue{Node.Manifest.Version.toString()});
            VersionObj.emplace("manifest", formats::JsonValue{Node.Manifest.Version.toString() + "/manifest.json"});
            formats::JsonArray VersionsArr;
            VersionsArr.push_back(formats::JsonValue{std::move(VersionObj)});
            formats::JsonObject IndexObj;
            IndexObj.emplace("package", formats::JsonValue{Node.Manifest.Name});
            IndexObj.emplace("versions", formats::JsonValue{std::move(VersionsArr)});
            INK_TRY(writeTextFile(IndexJsonPath, formats::serializeJson(formats::JsonValue{std::move(IndexObj)}, true) + "\n"));

            PublishedPackageArtifact Published;
            Published.PackageName = Node.Manifest.Name;
            Published.Version = Node.Manifest.Version.toString();
            Published.InkMetaPath = Options.DryRun ? std::string{} : BuildOpts.OutputInkMetaPath;
            Published.CompanionArchivePath = (Options.DryRun || CompanionRelPath.empty()) ? std::string{} : utf8Path(PkgStageDir / core::validatedPath(CompanionRelPath));
            Published.ManifestJsonPath = Options.DryRun ? std::string{} : utf8Path(ManifestJsonPath);
            Published.IndexJsonPath = Options.DryRun ? std::string{} : utf8Path(IndexJsonPath);
            Published.BuildUuid = BuildUuid;
            Published.MetaSha256 = MetaSha;
            Published.ArchiveSha256 = ArchiveSha;

            // Optional Stage 8.5 remote HTTP(S) registry upload: stage artifacts by SHA-256 first, then atomically register manifest.json!
            if (Options.RemoteRegistryUrl.has_value() && !Options.RemoteRegistryUrl->empty() && !Options.DryRun)
            {
                if (Options.BuildOptions.Offline || Options.BuildOptions.Frozen)
                {
                    return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::WorkspaceDependencyResolutionFailed>({}, Node.Manifest.Name, "cannot publish to remote registry in --offline/--frozen mode"));
                }
                const RegistryTransport* Transport = Options.RemoteRegistry != nullptr ? Options.RemoteRegistry : &HttpRegistryTransport::defaultInstance();
                std::string BaseUrl = *Options.RemoteRegistryUrl;
                while (!BaseUrl.empty() && BaseUrl.back() == '/')
                {
                    BaseUrl.pop_back();
                }

                auto UploadArtifact = [&](const fs::path& LocalFile, std::string_view HexDigest) -> std::expected<void, core::Diagnostic>
                {
                    auto Bytes = core::readFileBytes(LocalFile);
                    if (!Bytes)
                    {
                        return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::WorkspaceCacheIoFailed>({}, utf8Path(LocalFile), "unable to read staged artifact for remote upload: " + Bytes.error().message()));
                    }
                    const std::string Url = BaseUrl + "/v1/artifacts/" + std::string(HexDigest);
                    INK_TRY_ASSIGN(const auto Resp, Transport->httpPut(Url, *Bytes, "application/octet-stream"));
                    if (Resp.StatusCode == 409)
                    {
                        return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::WorkspaceDependencyResolutionFailed>({}, Node.Manifest.Name, "remote registry rejected conflicting artifact overwrite for sha256 '" + std::string(HexDigest) + "' (HTTP 409)"));
                    }
                    if (Resp.StatusCode < 200 || Resp.StatusCode >= 300)
                    {
                        return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::WorkspaceDependencyResolutionFailed>({}, Node.Manifest.Name, "remote registry artifact upload failed (HTTP " + std::to_string(Resp.StatusCode) + ")"));
                    }
                    return {};
                };

                INK_TRY(UploadArtifact(core::validatedPath(BuildOpts.OutputInkMetaPath), MetaShaHex));

                std::string ArchShaHex;
                if (!CompanionRelPath.empty())
                {
                    ArchShaHex = core::toLowerHex(ArchiveSha);
                    INK_TRY(UploadArtifact(PkgStageDir / core::validatedPath(CompanionRelPath), ArchShaHex));
                }

                const std::string RemoteManifestBody = serializePrebuiltManifestJson(Node, PrebuiltManifestVariantInfo{TargetKey, Options.MarkAsDefaultVariant, BaseUrl + "/v1/artifacts/" + MetaShaHex, ArchShaHex.empty() ? std::string{} : (BaseUrl + "/v1/artifacts/" + ArchShaHex), MetaShaHex, ArchShaHex, BuildUuidHex, BaseUrl, nullptr, {}, BuildRes.PublishedPackage->dependentPackages()});
                const std::string ManifestUrl = BaseUrl + "/v1/packages/" + Node.Manifest.Name + "/" + Node.Manifest.Version.toString() + "/manifest.json";
                INK_TRY_ASSIGN(const auto PutResp, Transport->httpPut(ManifestUrl, std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(RemoteManifestBody.data()), RemoteManifestBody.size()), "application/json"));
                if (PutResp.StatusCode == 409)
                {
                    return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::WorkspaceDependencyResolutionFailed>({}, Node.Manifest.Name, "remote registry rejected conflicting version manifest overwrite (HTTP 409)"));
                }
                if (PutResp.StatusCode < 200 || PutResp.StatusCode >= 300)
                {
                    return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::WorkspaceDependencyResolutionFailed>({}, Node.Manifest.Name, "remote registry manifest registration failed (HTTP " + std::to_string(PutResp.StatusCode) + ")"));
                }
            }

            Result.Artifacts.push_back(std::move(Published));
        }

        return Result;
    }
} // namespace ink::toolchain::workspace
