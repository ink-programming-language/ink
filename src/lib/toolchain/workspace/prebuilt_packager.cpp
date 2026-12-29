#include "ink/toolchain/workspace/prebuilt_packager.h"
#include "ink/toolchain/workspace/http_registry_client.h"

#include "ink/codegen/package_compiler.h"
#include "ink/core/diagnostic/diagnostic_builder.h"
#include "ink/core/diagnostic/diagnostic_consumer.h"
#include "ink/core/name/module_names.h"
#include "ink/core/support/hex.h"
#include "ink/core/support/macro_utils.h"
#include "ink/core/support/native_path.h"
#include "ink/frontend/context.h"
#include "ink/inkmeta/container_reader.h"
#include "ink/inkmeta/manifest_lite.h"
#include "ink/sema/diagnostics/lint_registry.h"
#include "ink/toolchain/driver/program_linker.h"
#include "ink/toolchain/workspace/lockfile.h"

#include <algorithm>
#include <atomic>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <unordered_map>
#include <unordered_set>

#if defined(_WIN32)
#include <windows.h>
#else
#include <unistd.h>
#endif

namespace ink::toolchain::workspace
{
    namespace
    {
        namespace fs = std::filesystem;

        std::atomic<std::uint64_t> StageSeq{1U};

        std::string toForwardSlashes(std::string Text)
        {
            std::replace(Text.begin(), Text.end(), '\\', '/');
            return Text;
        }

        std::string utf8Path(const fs::path& Path)
        {
            return toForwardSlashes(driver::pathToUtf8(Path));
        }

        fs::path fromUtf8Path(std::string_view Text)
        {
            if (auto Parsed = core::pathFromUtf8(Text); Parsed.has_value())
            {
                return std::move(*Parsed);
            }
            return fs::path(std::string(Text));
        }

        std::expected<void, core::Diagnostic> writeTextFile(const fs::path& Path, std::string_view Text)
        {
            std::error_code Ec;
            if (Path.has_parent_path())
            {
                fs::create_directories(Path.parent_path(), Ec);
                INK_RETURN_UNEXPECTED_IF(Ec, core::makeDiagnostic<core::DiagnosticKind::WorkspaceCacheIoFailed>({}, utf8Path(Path), "failed to create output directory: " + Ec.message()));
            }
            std::ofstream Out(Path, std::ios::binary | std::ios::trunc);
            INK_RETURN_UNEXPECTED_IF(!Out.is_open(), core::makeDiagnostic<core::DiagnosticKind::WorkspaceCacheIoFailed>({}, utf8Path(Path), "failed to open output file"));
            Out.write(Text.data(), static_cast<std::streamsize>(Text.size()));
            Out.flush();
            INK_RETURN_UNEXPECTED_IF(!Out.good(), core::makeDiagnostic<core::DiagnosticKind::WorkspaceCacheIoFailed>({}, utf8Path(Path), "failed to write output file"));
            return {};
        }

        sema::BootstrapMode toSemaBootstrapMode(driver::DriverBootstrapMode Mode) noexcept
        {
            switch (Mode)
            {
            case driver::DriverBootstrapMode::Normal:
                return sema::BootstrapMode::Normal;
            case driver::DriverBootstrapMode::NoCore:
                return sema::BootstrapMode::NoCore;
            case driver::DriverBootstrapMode::BuildingBuiltin:
                return sema::BootstrapMode::BuildingBuiltin;
            case driver::DriverBootstrapMode::BuildingCore:
                return sema::BootstrapMode::BuildingCore;
            case driver::DriverBootstrapMode::BuildingStdConcurrency:
                return sema::BootstrapMode::BuildingStdConcurrency;
            }
            return sema::BootstrapMode::Normal;
        }

        std::string jsonQuote(std::string_view Text)
        {
            static constexpr char Hex[] = "0123456789abcdef";
            std::string Out;
            Out.reserve(Text.size() + 2U);
            Out.push_back('"');
            for (const unsigned char Ch : Text)
            {
                switch (Ch)
                {
                case '"':
                    Out.append("\\\"");
                    break;
                case '\\':
                    Out.append("\\\\");
                    break;
                case '\n':
                    Out.append("\\n");
                    break;
                case '\r':
                    Out.append("\\r");
                    break;
                case '\t':
                    Out.append("\\t");
                    break;
                default:
                    if (Ch < 0x20U)
                    {
                        Out.append("\\u00");
                        Out.push_back(Hex[(Ch >> 4U) & 0x0FU]);
                        Out.push_back(Hex[Ch & 0x0FU]);
                    }
                    else
                    {
                        Out.push_back(static_cast<char>(Ch));
                    }
                    break;
                }
            }
            Out.push_back('"');
            return Out;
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
                SysOpts.ExplicitSysroot = fromUtf8Path(Options.BuildOptions.ExplicitSysroot);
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
            const fs::path Base = Options.DryRun || Options.OutputDir.empty() ? (fs::temp_directory_path(Ec) / ("ink-prebuilt-stage-" + std::to_string(StageSeq.fetch_add(1U)))) : fromUtf8Path(Options.OutputDir);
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

            const fs::path PkgStageDir = StageGuard.Path / fromUtf8Path(Node.Manifest.Name) / fromUtf8Path(Node.Manifest.Version.toString());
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
            BuildOpts.PackageRootDir = (Node.Manifest.SourceRootRelPath == ".") ? Node.Manifest.RootDir : utf8Path(fromUtf8Path(Node.Manifest.RootDir) / fromUtf8Path(Node.Manifest.SourceRootRelPath));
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
            BuildOpts.OutputInkMetaPath = utf8Path(PkgStageDir / (Node.Manifest.Name + ".inkmeta"));
            BuildOpts.OutputCodeArtifactPath = utf8Path(PkgStageDir / (Node.Manifest.Name + ResolvedTarget.StaticLibExtension));

            // Single-package archive callback: invokes NativeLinkerInvoker::createStaticArchive with empty PackageArtifacts and ONLY this package's ObjectPath!
            BuildOpts.BuildCompanionArchive = [&](std::string_view ObjectPath, std::string_view ArchivePath) -> std::expected<void, core::Diagnostic>
            {
                const std::string ObjStr(ObjectPath);
                const std::array<std::string, 1> SingleObj{ObjStr};
                return Archiver->createStaticArchive(ResolvedTarget.Target, {}, SingleObj, ArchivePath);
            };

            BuildOpts.PreprocOptions.Target = ResolvedTarget.Target;
            BuildOpts.PreprocOptions.Mode = (Graph.EffectiveProfile.BuildModeValue == driver::DriverBuildMode::Release) ? frontend::preprocessor::BuildMode::Release : frontend::preprocessor::BuildMode::Debug;
            BuildOpts.PreprocOptions.InkVersion = ResolvedReqCfg->InkVersion;
            for (const auto& [FName, Enabled] : Node.FeatureInputs)
            {
                BuildOpts.PreprocOptions.FeatureEntries.emplace_back(FName, Enabled);
            }
            std::ranges::sort(BuildOpts.PreprocOptions.FeatureEntries, {}, &std::pair<std::string, bool>::first);
            for (const auto& [K, V] : Node.EffectiveConfig)
            {
                if (const auto* B = std::get_if<bool>(&V))
                {
                    BuildOpts.PreprocOptions.ConfigEntries.emplace_back(K, frontend::preprocessor::PreprocessorConfigValue{*B});
                }
                else if (const auto* I = std::get_if<std::int64_t>(&V))
                {
                    BuildOpts.PreprocOptions.ConfigEntries.emplace_back(K, frontend::preprocessor::PreprocessorConfigValue{*I});
                }
                else if (const auto* S = std::get_if<std::string>(&V))
                {
                    BuildOpts.PreprocOptions.ConfigEntries.emplace_back(K, frontend::preprocessor::PreprocessorConfigValue{*S});
                }
            }
            std::ranges::sort(BuildOpts.PreprocOptions.ConfigEntries, {}, &std::pair<std::string, frontend::preprocessor::PreprocessorConfigValue>::first);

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
            frontend::FrontendContext LocalFrontend(LocalSources, LocalDiag);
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
            std::ostringstream MJson;
            MJson << "{\n";
            MJson << "  \"package\": " << jsonQuote(Node.Manifest.Name) << ",\n";
            MJson << "  \"version\": " << jsonQuote(Node.Manifest.Version.toString()) << ",\n";
            if (Node.Manifest.RequiredInkVersion.has_value())
            {
                MJson << "  \"ink_version\": " << jsonQuote(Node.Manifest.RequiredInkVersion->toString()) << ",\n";
            }
            MJson << "  \"features\": {";
            {
                std::vector<std::string> FeatKeys;
                FeatKeys.reserve(Node.Manifest.Features.size());
                for (const auto& [FName, Targets] : Node.Manifest.Features)
                {
                    (void)Targets;
                    FeatKeys.push_back(FName);
                }
                std::ranges::sort(FeatKeys);
                for (std::size_t FI = 0U; FI < FeatKeys.size(); ++FI)
                {
                    if (FI > 0U)
                    {
                        MJson << ",";
                    }
                    const auto& Targets = Node.Manifest.Features.at(FeatKeys[FI]);
                    MJson << "\n    " << jsonQuote(FeatKeys[FI]) << ": [";
                    for (std::size_t TI = 0U; TI < Targets.size(); ++TI)
                    {
                        if (TI > 0U)
                        {
                            MJson << ", ";
                        }
                        MJson << jsonQuote(Targets[TI]);
                    }
                    MJson << "]";
                }
                if (!FeatKeys.empty())
                {
                    MJson << "\n  ";
                }
            }
            MJson << "},\n";
            MJson << "  \"dependencies\": [";
            for (std::size_t DI = 0U; DI < Node.Manifest.Dependencies.size(); ++DI)
            {
                const auto& Dep = Node.Manifest.Dependencies[DI];
                if (DI > 0U)
                {
                    MJson << ",";
                }
                MJson << "\n    {\"name\": " << jsonQuote(Dep.Name);
                if (!Dep.VersionReq.empty())
                {
                    MJson << ", \"version\": " << jsonQuote(Dep.VersionReq);
                }
                if (Dep.Origin == PackageOriginKind::Sysroot)
                {
                    MJson << ", \"sysroot\": true";
                }
                else if (const auto MIt = StagedMetaByPkg.find(Dep.Name); MIt != StagedMetaByPkg.end())
                {
                    MJson << ", \"meta\": " << jsonQuote(LockfileManager::formatRelativeLocator(MIt->second, utf8Path(PkgStageDir)));
                }
                if (Dep.DefaultFeatures.has_value())
                {
                    MJson << ", \"default_features\": " << (*Dep.DefaultFeatures ? "true" : "false");
                }
                MJson << ", \"features\": [";
                for (std::size_t FI = 0U; FI < Dep.Features.size(); ++FI)
                {
                    if (FI > 0U)
                    {
                        MJson << ", ";
                    }
                    MJson << jsonQuote(Dep.Features[FI]);
                }
                MJson << "]}";
            }
            if (!Node.Manifest.Dependencies.empty())
            {
                MJson << "\n  ";
            }
            MJson << "],\n";
            MJson << "  \"variants\": [\n    {\n";
            MJson << "      \"target_key\": " << jsonQuote(TargetKey) << ",\n";
            MJson << "      \"is_default\": " << (Options.MarkAsDefaultVariant ? "true" : "false") << ",\n";
            MJson << "      \"meta\": " << jsonQuote(Node.Manifest.Name + ".inkmeta") << ",\n";
            if (!CompanionRelPath.empty())
            {
                MJson << "      \"artifact\": " << jsonQuote(CompanionRelPath) << ",\n";
            }
            MJson << "      \"sha256\": " << jsonQuote(core::toLowerHex(MetaSha)) << ",\n";
            MJson << "      \"build_uuid\": " << jsonQuote(core::toLowerHex(BuildUuid)) << ",\n";
            MJson << "      \"effective_features\": [";
            {
                std::vector<std::pair<std::string, bool>> SortedFeats(Node.FeatureInputs.begin(), Node.FeatureInputs.end());
                std::ranges::sort(SortedFeats, {}, &std::pair<std::string, bool>::first);
                for (std::size_t FI = 0U; FI < SortedFeats.size(); ++FI)
                {
                    if (FI > 0U)
                    {
                        MJson << ", ";
                    }
                    MJson << "[" << jsonQuote(SortedFeats[FI].first) << ", " << (SortedFeats[FI].second ? "true" : "false") << "]";
                }
            }
            MJson << "],\n";
            MJson << "      \"required_dependency_builds\": [";
            {
                bool FirstDep = true;
                for (const auto& DepSummary : BuildRes.PublishedPackage->dependentPackages())
                {
                    if (DepSummary.PackageName == core::BuiltinModulePath || DepSummary.PackageName == core::CoreModulePath)
                    {
                        continue;
                    }
                    if (!FirstDep)
                    {
                        MJson << ", ";
                    }
                    FirstDep = false;
                    MJson << "[" << jsonQuote(DepSummary.PackageName) << ", " << jsonQuote(core::toLowerHex(DepSummary.BuildUuid)) << "]";
                }
            }
            MJson << "]\n    }\n  ]\n}\n";

            const fs::path ManifestJsonPath = PkgStageDir / "manifest.json";
            INK_TRY(writeTextFile(ManifestJsonPath, MJson.str()));

            const fs::path IndexJsonPath = StageGuard.Path / fromUtf8Path(Node.Manifest.Name) / "index.json";
            std::ostringstream IJson;
            IJson << "{\n  \"package\": " << jsonQuote(Node.Manifest.Name) << ",\n  \"versions\": [\n    {\"version\": " << jsonQuote(Node.Manifest.Version.toString()) << ", \"manifest\": " << jsonQuote(Node.Manifest.Version.toString() + "/manifest.json") << "}\n  ]\n}\n";
            INK_TRY(writeTextFile(IndexJsonPath, IJson.str()));

            PublishedPackageArtifact Published;
            Published.PackageName = Node.Manifest.Name;
            Published.Version = Node.Manifest.Version.toString();
            Published.InkMetaPath = Options.DryRun ? std::string{} : BuildOpts.OutputInkMetaPath;
            Published.CompanionArchivePath = (Options.DryRun || CompanionRelPath.empty()) ? std::string{} : utf8Path(PkgStageDir / fromUtf8Path(CompanionRelPath));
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

                auto ReadFileBytes = [&](const fs::path& FilePath) -> std::expected<std::vector<std::uint8_t>, core::Diagnostic>
                {
                    std::ifstream In(FilePath, std::ios::binary);
                    if (!In.is_open())
                    {
                        return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::WorkspaceCacheIoFailed>({}, utf8Path(FilePath), "unable to read staged artifact for remote upload"));
                    }
                    return std::vector<std::uint8_t>((std::istreambuf_iterator<char>(In)), std::istreambuf_iterator<char>());
                };

                auto UploadArtifact = [&](const fs::path& LocalFile, std::string_view HexDigest) -> std::expected<void, core::Diagnostic>
                {
                    INK_TRY_ASSIGN(const auto Bytes, ReadFileBytes(LocalFile));
                    const std::string Url = BaseUrl + "/v1/artifacts/" + std::string(HexDigest);
                    INK_TRY_ASSIGN(const auto Resp, Transport->httpPut(Url, Bytes, "application/octet-stream"));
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

                const std::string MetaShaHex = core::toLowerHex(MetaSha);
                INK_TRY(UploadArtifact(fromUtf8Path(BuildOpts.OutputInkMetaPath), MetaShaHex));

                std::string ArchShaHex;
                if (!CompanionRelPath.empty())
                {
                    ArchShaHex = core::toLowerHex(ArchiveSha);
                    INK_TRY(UploadArtifact(PkgStageDir / fromUtf8Path(CompanionRelPath), ArchShaHex));
                }

                // Emit remote manifest JSON referencing content-addressed `/v1/artifacts/<sha256>` URLs.
                std::ostringstream RMJson;
                RMJson << "{\n";
                RMJson << "  \"package\": " << jsonQuote(Node.Manifest.Name) << ",\n";
                RMJson << "  \"version\": " << jsonQuote(Node.Manifest.Version.toString()) << ",\n";
                if (Node.Manifest.RequiredInkVersion.has_value())
                {
                    RMJson << "  \"ink_version\": " << jsonQuote(Node.Manifest.RequiredInkVersion->toString()) << ",\n";
                }
                RMJson << "  \"features\": {";
                {
                    std::vector<std::string> FeatKeys;
                    for (const auto& [FName, Targets] : Node.Manifest.Features)
                    {
                        static_cast<void>(Targets);
                        FeatKeys.push_back(FName);
                    }
                    std::ranges::sort(FeatKeys);
                    for (std::size_t FI = 0U; FI < FeatKeys.size(); ++FI)
                    {
                        if (FI > 0U)
                        {
                            RMJson << ",";
                        }
                        const auto& Targets = Node.Manifest.Features.at(FeatKeys[FI]);
                        RMJson << "\n    " << jsonQuote(FeatKeys[FI]) << ": [";
                        for (std::size_t TI = 0U; TI < Targets.size(); ++TI)
                        {
                            if (TI > 0U)
                            {
                                RMJson << ", ";
                            }
                            RMJson << jsonQuote(Targets[TI]);
                        }
                        RMJson << "]";
                    }
                }
                RMJson << "},\n";
                RMJson << "  \"dependencies\": [";
                for (std::size_t DI = 0U; DI < Node.Manifest.Dependencies.size(); ++DI)
                {
                    const auto& Dep = Node.Manifest.Dependencies[DI];
                    if (DI > 0U)
                    {
                        RMJson << ",";
                    }
                    RMJson << "\n    {\"name\": " << jsonQuote(Dep.Name);
                    if (!Dep.VersionReq.empty())
                    {
                        RMJson << ", \"version\": " << jsonQuote(Dep.VersionReq);
                    }
                    if (Dep.Origin == PackageOriginKind::Sysroot)
                    {
                        RMJson << ", \"sysroot\": true";
                    }
                    else
                    {
                        RMJson << ", \"index\": " << jsonQuote(BaseUrl + "/v1/packages/" + Dep.Name + "/index.json");
                    }
                    if (Dep.DefaultFeatures.has_value())
                    {
                        RMJson << ", \"default_features\": " << (*Dep.DefaultFeatures ? "true" : "false");
                    }
                    RMJson << ", \"features\": [";
                    for (std::size_t FI = 0U; FI < Dep.Features.size(); ++FI)
                    {
                        if (FI > 0U)
                        {
                            RMJson << ", ";
                        }
                        RMJson << jsonQuote(Dep.Features[FI]);
                    }
                    RMJson << "]}";
                }
                RMJson << "],\n";
                RMJson << "  \"variants\": [\n    {\n";
                RMJson << "      \"target_key\": " << jsonQuote(TargetKey) << ",\n";
                RMJson << "      \"is_default\": " << (Options.MarkAsDefaultVariant ? "true" : "false") << ",\n";
                RMJson << "      \"meta\": " << jsonQuote(BaseUrl + "/v1/artifacts/" + MetaShaHex) << ",\n";
                if (!ArchShaHex.empty())
                {
                    RMJson << "      \"artifact\": " << jsonQuote(BaseUrl + "/v1/artifacts/" + ArchShaHex) << ",\n";
                }
                RMJson << "      \"sha256\": " << jsonQuote(MetaShaHex) << ",\n";
                if (!ArchShaHex.empty())
                {
                    RMJson << "      \"artifact_sha256\": " << jsonQuote(ArchShaHex) << ",\n";
                }
                RMJson << "      \"build_uuid\": " << jsonQuote(core::toLowerHex(BuildUuid)) << ",\n";
                RMJson << "      \"effective_features\": [";
                {
                    std::vector<std::pair<std::string, bool>> SortedFeats(Node.FeatureInputs.begin(), Node.FeatureInputs.end());
                    std::ranges::sort(SortedFeats, {}, &std::pair<std::string, bool>::first);
                    for (std::size_t FI = 0U; FI < SortedFeats.size(); ++FI)
                    {
                        if (FI > 0U)
                        {
                            RMJson << ", ";
                        }
                        RMJson << "[" << jsonQuote(SortedFeats[FI].first) << ", " << (SortedFeats[FI].second ? "true" : "false") << "]";
                    }
                }
                RMJson << "],\n";
                RMJson << "      \"required_dependency_builds\": [";
                {
                    bool FirstDep = true;
                    for (const auto& DepSummary : BuildRes.PublishedPackage->dependentPackages())
                    {
                        if (DepSummary.PackageName == core::BuiltinModulePath || DepSummary.PackageName == core::CoreModulePath)
                        {
                            continue;
                        }
                        if (!FirstDep)
                        {
                            RMJson << ", ";
                        }
                        FirstDep = false;
                        RMJson << "[" << jsonQuote(DepSummary.PackageName) << ", " << jsonQuote(core::toLowerHex(DepSummary.BuildUuid)) << "]";
                    }
                }
                RMJson << "]\n    }\n  ]\n}\n";

                const std::string RemoteManifestBody = RMJson.str();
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
