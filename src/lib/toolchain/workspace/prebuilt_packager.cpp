#include "ink/toolchain/workspace/prebuilt_packager.h"
#include "ink/toolchain/workspace/build_scheduler.h"
#include "ink/toolchain/workspace/http_registry_client.h"
#include "ink/toolchain/workspace/registry_schema.h"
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
#include <cstring>
#include <filesystem>
#include <sstream>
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
            namespace rs = registry_schema;
            formats::JsonObject Root;
            Root.emplace(rs::KeyPackage, formats::JsonValue{Node.Manifest.Name});
            Root.emplace(rs::KeyVersion, formats::JsonValue{Node.Manifest.Version.toString()});
            if (Node.Manifest.RequiredInkVersion.has_value())
            {
                Root.emplace(rs::KeyInkVersion, formats::JsonValue{Node.Manifest.RequiredInkVersion->toString()});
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
            Root.emplace(rs::KeyFeatures, formats::JsonValue{std::move(FeaturesObj)});

            formats::JsonArray DepsArr;
            for (const auto& Dep : Node.Manifest.Dependencies)
            {
                formats::JsonObject DepObj;
                DepObj.emplace(rs::KeyName, formats::JsonValue{Dep.Name});
                if (!Dep.VersionReq.empty())
                {
                    DepObj.emplace(rs::KeyVersion, formats::JsonValue{Dep.VersionReq});
                }
                if (Dep.Origin == PackageOriginKind::Sysroot)
                {
                    DepObj.emplace(rs::KeySysroot, formats::JsonValue{true});
                }
                else if (Info.RemoteBaseUrl.has_value())
                {
                    DepObj.emplace(rs::KeyIndex, formats::JsonValue{rs::packageIndexUrl(*Info.RemoteBaseUrl, Dep.Name)});
                }
                else if (Info.StagedMetaByPkg != nullptr)
                {
                    if (const auto MIt = Info.StagedMetaByPkg->find(Dep.Name); MIt != Info.StagedMetaByPkg->end())
                    {
                        DepObj.emplace(rs::KeyMeta, formats::JsonValue{LockfileManager::formatRelativeLocator(MIt->second, Info.PkgStageDirUtf8)});
                    }
                }
                if (Dep.DefaultFeatures.has_value())
                {
                    DepObj.emplace(rs::KeyDefaultFeatures, formats::JsonValue{*Dep.DefaultFeatures});
                }
                formats::JsonArray DepFeats;
                for (const auto& F : Dep.Features)
                {
                    DepFeats.push_back(formats::JsonValue{F});
                }
                DepObj.emplace(rs::KeyFeatures, formats::JsonValue{std::move(DepFeats)});
                DepsArr.push_back(formats::JsonValue{std::move(DepObj)});
            }
            Root.emplace(rs::KeyDependencies, formats::JsonValue{std::move(DepsArr)});

            formats::JsonObject VariantObj;
            VariantObj.emplace(rs::KeyTargetKey, formats::JsonValue{Info.TargetKey});
            VariantObj.emplace(rs::KeyIsDefault, formats::JsonValue{Info.MarkAsDefaultVariant});
            VariantObj.emplace(rs::KeyMeta, formats::JsonValue{Info.MetaLocator});
            if (!Info.ArtifactLocator.empty())
            {
                VariantObj.emplace(rs::KeyArtifact, formats::JsonValue{Info.ArtifactLocator});
            }
            VariantObj.emplace(rs::KeySha256, formats::JsonValue{Info.MetaShaHex});
            if (!Info.ArtifactShaHex.empty())
            {
                VariantObj.emplace(rs::KeyArtifactSha256, formats::JsonValue{Info.ArtifactShaHex});
            }
            VariantObj.emplace(rs::KeyBuildUuid, formats::JsonValue{Info.BuildUuidHex});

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
            VariantObj.emplace(rs::KeyEffectiveFeatures, formats::JsonValue{std::move(EffFeats)});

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
            VariantObj.emplace(rs::KeyRequiredDependencyBuilds, formats::JsonValue{std::move(ReqDeps)});

            formats::JsonArray VariantsArr;
            VariantsArr.push_back(formats::JsonValue{std::move(VariantObj)});
            Root.emplace(rs::KeyVariants, formats::JsonValue{std::move(VariantsArr)});
            return formats::serializeJson(formats::JsonValue{std::move(Root)}, true) + "\n";
        }

        std::expected<void, core::Diagnostic> writeBytesFile(const fs::path& Path, std::span<const std::uint8_t> Bytes)
        {
            auto Written = core::writeFileBytes(Path, Bytes);
            if (!Written)
            {
                return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::WorkspaceCacheIoFailed>({}, utf8Path(Path), "failed to write output file: " + Written.error().message()));
            }
            return {};
        }

        // Builds a deterministic POSIX ustar .tar archive containing the package manifest and source/declared files.
        std::expected<std::vector<std::uint8_t>, core::Diagnostic> createDeterministicSourceTar(const PackageNode& Node)
        {
            const fs::path PkgRoot = core::validatedPath(Node.Manifest.RootDir);
            std::vector<std::string> RelFiles;
            RelFiles.push_back(std::string(core::ManifestFileName));
            for (const std::string& Src : Node.SourceFiles)
            {
                const fs::path Rel = core::validatedPath(Src).lexically_relative(PkgRoot);
                if (!Rel.empty() && *Rel.begin() != "..")
                {
                    RelFiles.push_back(utf8Path(Rel));
                }
            }
            for (const std::string& Decl : Node.Manifest.DeclaredInputFiles)
            {
                if (!Decl.empty())
                {
                    RelFiles.push_back(Decl);
                }
            }
            std::ranges::sort(RelFiles);
            RelFiles.erase(std::unique(RelFiles.begin(), RelFiles.end()), RelFiles.end());

            std::vector<std::uint8_t> Tar;
            for (const std::string& Rel : RelFiles)
            {
                INK_TRY_ASSIGN(const auto RelPath, workspacePath<core::DiagnosticKind::WorkspaceCacheIoFailed>(Rel));
                const fs::path FullPath = PkgRoot / RelPath;
                auto Bytes = core::readFileBytes(FullPath);
                if (!Bytes)
                {
                    return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::WorkspaceCacheIoFailed>({}, utf8Path(FullPath), "unable to read source file for archive: " + Bytes.error().message()));
                }
                std::array<std::uint8_t, 512> Header{};
                const std::string EntryName = Rel.size() <= 100U ? Rel : Rel.substr(Rel.size() - 100U);
                std::memcpy(Header.data(), EntryName.data(), EntryName.size());
                std::memcpy(Header.data() + 100U, "0000644\0", 8U);
                std::memcpy(Header.data() + 108U, "0000000\0", 8U);
                std::memcpy(Header.data() + 116U, "0000000\0", 8U);
                {
                    std::ostringstream SizeOct;
                    SizeOct << std::oct << Bytes->size();
                    std::string S = SizeOct.str();
                    if (S.size() < 11U)
                    {
                        S.insert(0U, 11U - S.size(), '0');
                    }
                    std::memcpy(Header.data() + 124U, S.data(), std::min<std::size_t>(11U, S.size()));
                }
                std::memcpy(Header.data() + 136U, "00000000000\0", 12U);
                std::memset(Header.data() + 148U, ' ', 8U);
                Header[156U] = static_cast<std::uint8_t>('0');
                std::memcpy(Header.data() + 257U, "ustar\0", 6U);
                std::memcpy(Header.data() + 263U, "00", 2U);
                std::uint32_t Checksum = 0U;
                for (const std::uint8_t B : Header)
                {
                    Checksum += B;
                }
                {
                    std::ostringstream CkOct;
                    CkOct << std::oct << Checksum;
                    std::string Ck = CkOct.str();
                    if (Ck.size() < 6U)
                    {
                        Ck.insert(0U, 6U - Ck.size(), '0');
                    }
                    std::memcpy(Header.data() + 148U, Ck.data(), std::min<std::size_t>(6U, Ck.size()));
                    Header[154U] = '\0';
                    Header[155U] = ' ';
                }
                Tar.insert(Tar.end(), Header.begin(), Header.end());
                Tar.insert(Tar.end(), Bytes->begin(), Bytes->end());
                const std::size_t Pad = (512U - (Bytes->size() % 512U)) % 512U;
                Tar.insert(Tar.end(), Pad, 0U);
            }
            Tar.insert(Tar.end(), 1024U, 0U);
            return Tar;
        }

        std::string serializeSourceManifestJson(const PackageNode& Node, std::string_view ArchiveLocator, std::string_view ArchiveShaHex, const std::optional<std::string>& RemoteBaseUrl)
        {
            namespace rs = registry_schema;
            formats::JsonObject Root;
            Root.emplace(rs::KeyPackage, formats::JsonValue{Node.Manifest.Name});
            Root.emplace(rs::KeyVersion, formats::JsonValue{Node.Manifest.Version.toString()});
            if (Node.Manifest.RequiredInkVersion.has_value())
            {
                Root.emplace(rs::KeyInkVersion, formats::JsonValue{Node.Manifest.RequiredInkVersion->toString()});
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
            Root.emplace(rs::KeyFeatures, formats::JsonValue{std::move(FeaturesObj)});

            formats::JsonArray DepsArr;
            for (const auto& Dep : Node.Manifest.Dependencies)
            {
                formats::JsonObject DepObj;
                DepObj.emplace(rs::KeyName, formats::JsonValue{Dep.Name});
                if (!Dep.VersionReq.empty())
                {
                    DepObj.emplace(rs::KeyVersion, formats::JsonValue{Dep.VersionReq});
                }
                if (Dep.Origin == PackageOriginKind::Sysroot)
                {
                    DepObj.emplace(rs::KeySysroot, formats::JsonValue{true});
                }
                else if (RemoteBaseUrl.has_value())
                {
                    DepObj.emplace(rs::KeyIndex, formats::JsonValue{rs::packageIndexUrl(*RemoteBaseUrl, Dep.Name)});
                }
                if (Dep.DefaultFeatures.has_value())
                {
                    DepObj.emplace(rs::KeyDefaultFeatures, formats::JsonValue{*Dep.DefaultFeatures});
                }
                formats::JsonArray DepFeats;
                for (const auto& F : Dep.Features)
                {
                    DepFeats.push_back(formats::JsonValue{F});
                }
                DepObj.emplace(rs::KeyFeatures, formats::JsonValue{std::move(DepFeats)});
                DepsArr.push_back(formats::JsonValue{std::move(DepObj)});
            }
            Root.emplace(rs::KeyDependencies, formats::JsonValue{std::move(DepsArr)});

            formats::JsonObject SourceObj;
            SourceObj.emplace(rs::KeyArchive, formats::JsonValue{std::string(ArchiveLocator)});
            SourceObj.emplace(rs::KeySha256, formats::JsonValue{std::string(ArchiveShaHex)});
            Root.emplace(rs::KeySource, formats::JsonValue{std::move(SourceObj)});
            return formats::serializeJson(formats::JsonValue{std::move(Root)}, true) + "\n";
        }

        struct RemoteMatchedVariant
        {
                std::string MetaUrl;
                std::string MetaShaHex;
                std::string ArtifactUrl;
                std::string ArtifactShaHex;
                std::array<std::uint8_t, 16> BuildUuid{};
        };

        std::optional<RemoteMatchedVariant> tryFindMatchingRemoteVariant(const PackageNode& Node, std::string_view TargetKey, const std::unordered_map<std::string, std::array<std::uint8_t, 16>>& StagedUuidByPkg, const RegistryTransport& Transport, std::string_view BaseUrl)
        {
            namespace rs = registry_schema;
            const std::string ManUrl = rs::packageManifestUrl(BaseUrl, Node.Manifest.Name, Node.Manifest.Version.toString());
            auto Raw = Transport.httpGet(ManUrl);
            if (!Raw)
            {
                return std::nullopt;
            }
            auto Parsed = formats::parseJson(std::string_view(reinterpret_cast<const char*>(Raw->data()), Raw->size()));
            if (!Parsed || !Parsed->isObject())
            {
                return std::nullopt;
            }
            const auto* VariantsVal = formats::findKey(*Parsed->asObject(), rs::KeyVariants);
            const auto* Variants = VariantsVal != nullptr ? VariantsVal->asArray() : nullptr;
            if (Variants == nullptr)
            {
                return std::nullopt;
            }
            std::vector<std::pair<std::string, bool>> ExpectedFeats(Node.FeatureInputs.begin(), Node.FeatureInputs.end());
            std::ranges::sort(ExpectedFeats, {}, &std::pair<std::string, bool>::first);

            for (const auto& V : *Variants)
            {
                const auto* Obj = V.asObject();
                if (Obj == nullptr || formats::getStringOr(*Obj, rs::KeyTargetKey) != TargetKey)
                {
                    continue;
                }
                const auto ParsedUuid = core::parseFixedHex<16U>(formats::getStringOr(*Obj, rs::KeyBuildUuid), true);
                const std::string MetaUrl = formats::getStringOr(*Obj, rs::KeyMeta);
                const std::string MetaSha = formats::getStringOr(*Obj, rs::KeySha256);
                if (!ParsedUuid || MetaUrl.empty() || MetaSha.size() != 64U)
                {
                    continue;
                }
                std::vector<std::pair<std::string, bool>> ActualFeats;
                if (const auto* FeatsVal = formats::findKey(*Obj, rs::KeyEffectiveFeatures); FeatsVal != nullptr && FeatsVal->isArray())
                {
                    for (const auto& F : *FeatsVal->asArray())
                    {
                        if (const auto* Pair = F.asArray(); Pair != nullptr && Pair->size() == 2U && (*Pair)[0].isString() && (*Pair)[1].isBool())
                        {
                            ActualFeats.emplace_back(*(*Pair)[0].asString(), *(*Pair)[1].asBool());
                        }
                    }
                    std::ranges::sort(ActualFeats, {}, &std::pair<std::string, bool>::first);
                }
                if (ActualFeats != ExpectedFeats)
                {
                    continue;
                }
                bool DepsMatch = true;
                if (const auto* ReqVal = formats::findKey(*Obj, rs::KeyRequiredDependencyBuilds); ReqVal != nullptr && ReqVal->isArray())
                {
                    for (const auto& D : *ReqVal->asArray())
                    {
                        const auto* Pair = D.asArray();
                        if (Pair == nullptr || Pair->size() != 2U || !(*Pair)[0].isString() || !(*Pair)[1].isString())
                        {
                            DepsMatch = false;
                            break;
                        }
                        const auto It = StagedUuidByPkg.find(*(*Pair)[0].asString());
                        const auto NeedUuid = core::parseFixedHex<16U>(*(*Pair)[1].asString(), true);
                        if (It == StagedUuidByPkg.end() || !NeedUuid || It->second != *NeedUuid)
                        {
                            DepsMatch = false;
                            break;
                        }
                    }
                }
                if (!DepsMatch)
                {
                    continue;
                }
                RemoteMatchedVariant Match;
                Match.MetaUrl = MetaUrl;
                Match.MetaShaHex = MetaSha;
                Match.ArtifactUrl = formats::getStringOr(*Obj, rs::KeyArtifact);
                Match.ArtifactShaHex = formats::getStringOr(*Obj, rs::KeyArtifactSha256);
                Match.BuildUuid = *ParsedUuid;
                return Match;
            }
            return std::nullopt;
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
        core::SourceManager LocalSources;
        return publish(Graph, Options, LocalSources, Diagnostics);
    }

    std::expected<PrebuiltPublishResult, core::Diagnostic> PrebuiltPackager::publish(const WorkspaceGraph& Graph, const PrebuiltPublishOptions& Options, core::SourceManager& Sources, core::DiagnosticEngine& Diagnostics)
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
        const bool HasRemote = Options.RemoteRegistryUrl.has_value() && !Options.RemoteRegistryUrl->empty();
        const RegistryTransport* Transport = Options.RemoteRegistry != nullptr ? Options.RemoteRegistry : &HttpRegistryTransport::defaultInstance();
        const std::string BaseUrl = HasRemote ? registry_schema::trimTrailingSlashes(*Options.RemoteRegistryUrl) : std::string{};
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

            // Source-package publishing mode (when --prebuilt-target is omitted).
            if (Options.SourceOnly)
            {
                if (!Node.IsSelectedRoot)
                {
                    continue;
                }
                INK_TRY_ASSIGN(const auto TarBytes, createDeterministicSourceTar(Node));
                const auto TarSha = core::sha256(TarBytes);
                const std::string TarShaHex = core::toLowerHex(TarSha);
                const std::string ArchiveFileName = Node.Manifest.Name + "-" + Node.Manifest.Version.toString() + ".tar";
                const fs::path LocalArchivePath = PkgStageDir / core::validatedPath(ArchiveFileName);
                INK_TRY(writeBytesFile(LocalArchivePath, TarBytes));

                const std::string LocalManifestBody = serializeSourceManifestJson(Node, ArchiveFileName, TarShaHex, std::nullopt);
                const fs::path ManifestJsonPath = PkgStageDir / registry_schema::ManifestFileName;
                INK_TRY(writeTextFile(ManifestJsonPath, LocalManifestBody));

                const fs::path IndexJsonPath = StageGuard.Path / PackageDir / registry_schema::IndexFileName;
                formats::JsonObject VersionObj;
                VersionObj.emplace(registry_schema::KeyVersion, formats::JsonValue{Node.Manifest.Version.toString()});
                VersionObj.emplace(registry_schema::KeyManifest, formats::JsonValue{Node.Manifest.Version.toString() + "/" + std::string(registry_schema::ManifestFileName)});
                formats::JsonArray VersionsArr;
                VersionsArr.push_back(formats::JsonValue{std::move(VersionObj)});
                formats::JsonObject IndexObj;
                IndexObj.emplace(registry_schema::KeyPackage, formats::JsonValue{Node.Manifest.Name});
                IndexObj.emplace(registry_schema::KeyVersions, formats::JsonValue{std::move(VersionsArr)});
                INK_TRY(writeTextFile(IndexJsonPath, formats::serializeJson(formats::JsonValue{std::move(IndexObj)}, true) + "\n"));

                if (HasRemote && !Options.DryRun)
                {
                    if (Options.BuildOptions.Offline || Options.BuildOptions.Frozen)
                    {
                        return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::WorkspaceDependencyResolutionFailed>({}, Node.Manifest.Name, "cannot publish to remote registry in --offline/--frozen mode"));
                    }
                    const std::string ArtUrl = registry_schema::artifactUrl(BaseUrl, TarShaHex);
                    INK_TRY_ASSIGN(const auto PutResp, Transport->httpPut(ArtUrl, TarBytes, "application/octet-stream"));
                    if (PutResp.StatusCode == 409)
                    {
                        return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::WorkspaceDependencyResolutionFailed>({}, Node.Manifest.Name, "remote registry rejected conflicting source archive overwrite (HTTP 409)"));
                    }
                    if (PutResp.StatusCode < 200 || PutResp.StatusCode >= 300)
                    {
                        return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::WorkspaceDependencyResolutionFailed>({}, Node.Manifest.Name, "remote registry source archive upload failed (HTTP " + std::to_string(PutResp.StatusCode) + ")"));
                    }
                    const std::string RemoteManifestBody = serializeSourceManifestJson(Node, ArtUrl, TarShaHex, BaseUrl);
                    const std::string ManifestUrl = registry_schema::packageManifestUrl(BaseUrl, Node.Manifest.Name, Node.Manifest.Version.toString());
                    INK_TRY_ASSIGN(const auto PostResp, Transport->httpPost(ManifestUrl, std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(RemoteManifestBody.data()), RemoteManifestBody.size()), "application/json"));
                    if (PostResp.StatusCode == 409)
                    {
                        return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::WorkspaceDependencyResolutionFailed>({}, Node.Manifest.Name, "remote registry rejected conflicting version manifest overwrite (HTTP 409)"));
                    }
                    if (PostResp.StatusCode < 200 || PostResp.StatusCode >= 300)
                    {
                        return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::WorkspaceDependencyResolutionFailed>({}, Node.Manifest.Name, "remote registry manifest registration failed (HTTP " + std::to_string(PostResp.StatusCode) + ")"));
                    }
                }

                PublishedPackageArtifact Published;
                Published.PackageName = Node.Manifest.Name;
                Published.Version = Node.Manifest.Version.toString();
                Published.SourceArchivePath = Options.DryRun ? std::string{} : utf8Path(LocalArchivePath);
                Published.ManifestJsonPath = Options.DryRun ? std::string{} : utf8Path(ManifestJsonPath);
                Published.IndexJsonPath = Options.DryRun ? std::string{} : utf8Path(IndexJsonPath);
                Published.SourceArchiveSha256 = TarSha;
                Result.Artifacts.push_back(std::move(Published));
                continue;
            }

            // Before compiling a non-selected upstream dependency, reuse an already-registered matching BuildUuid from the remote registry if available.
            if (HasRemote && !Options.BuildOptions.Offline && !Options.BuildOptions.Frozen && !Node.IsSelectedRoot)
            {
                if (const auto RemoteMatch = tryFindMatchingRemoteVariant(Node, TargetKey, StagedUuidByPkg, *Transport, BaseUrl); RemoteMatch.has_value())
                {
                    auto MetaBytes = Transport->httpGet(RemoteMatch->MetaUrl);
                    const auto ExpectedMetaSha = core::parseFixedHex<32U>(RemoteMatch->MetaShaHex, true);
                    if (MetaBytes && ExpectedMetaSha && core::sha256(*MetaBytes) == *ExpectedMetaSha)
                    {
                        const fs::path ReusedMeta = PkgStageDir / core::validatedPath(Node.Manifest.Name + ".inkmeta");
                        if (writeBytesFile(ReusedMeta, *MetaBytes))
                        {
                            bool CompanionOk = true;
                            if (!RemoteMatch->ArtifactUrl.empty() && !RemoteMatch->ArtifactShaHex.empty())
                            {
                                auto ArtBytes = Transport->httpGet(RemoteMatch->ArtifactUrl);
                                const auto ExpectedArtSha = core::parseFixedHex<32U>(RemoteMatch->ArtifactShaHex, true);
                                if (!ArtBytes || !ExpectedArtSha || core::sha256(*ArtBytes) != *ExpectedArtSha)
                                {
                                    CompanionOk = false;
                                }
                                else
                                {
                                    const fs::path ReusedArt = PkgStageDir / core::validatedPath(Node.Manifest.Name + ResolvedTarget.StaticLibExtension);
                                    CompanionOk = writeBytesFile(ReusedArt, *ArtBytes).has_value();
                                }
                            }
                            if (CompanionOk)
                            {
                                StagedMetaByPkg[Node.Manifest.Name] = utf8Path(ReusedMeta);
                                StagedUuidByPkg[Node.Manifest.Name] = RemoteMatch->BuildUuid;
                                continue;
                            }
                        }
                    }
                }
            }

            INK_TRY_ASSIGN(auto Prepared, prepareNodePackageBuildOptions(Graph, Node, Options.BuildOptions, false, false, ResolvedTarget, ActiveSysroot, [&](const PackageNode& DepNode) -> std::string
                                                                         {
                                                                             return StagedMetaByPkg.at(DepNode.Manifest.Name);
                                                                         }));
            auto& BuildOpts = Prepared.Package;
            BuildOpts.EnableIncremental = false;
            BuildOpts.PublishPackage = true;
            BuildOpts.RelocModel = Graph.EffectiveProfile.RelocModel == codegen::RelocModelKind::Default ? codegen::RelocModelKind::PIC : Graph.EffectiveProfile.RelocModel;
            BuildOpts.OutputInkMetaPath = utf8Path(PkgStageDir / core::validatedPath(Node.Manifest.Name + ".inkmeta"));
            BuildOpts.OutputCodeArtifactPath = utf8Path(PkgStageDir / core::validatedPath(Node.Manifest.Name + ResolvedTarget.StaticLibExtension));

            // Single-package archive callback: invokes NativeLinkerInvoker::createStaticArchive with empty PackageArtifacts and ONLY this package's ObjectPath!
            BuildOpts.BuildCompanionArchive = [&](std::string_view ObjectPath, std::string_view ArchivePath) -> std::expected<void, core::Diagnostic>
            {
                const std::string ObjStr(ObjectPath);
                const std::array<std::string, 1> SingleObj{ObjStr};
                return Archiver->createStaticArchive(ResolvedTarget.Target, {}, SingleObj, ArchivePath);
            };

            frontend::FrontendContext LocalFrontend(Sources, Diagnostics, Prepared.Frontend);
            codegen::PackageCompiler Compiler(LocalFrontend);

            const codegen::PackageBuildResult BuildRes = Compiler.compilePackage(BuildOpts);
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
            const std::string LocalArchShaHex = CompanionRelPath.empty() ? std::string{} : core::toLowerHex(ArchiveSha);
            const std::string BuildUuidHex = core::toLowerHex(BuildUuid);
            const std::string LocalManifestBody = serializePrebuiltManifestJson(Node, PrebuiltManifestVariantInfo{TargetKey, Options.MarkAsDefaultVariant, Node.Manifest.Name + ".inkmeta", CompanionRelPath, MetaShaHex, LocalArchShaHex, BuildUuidHex, std::nullopt, &StagedMetaByPkg, utf8Path(PkgStageDir), BuildRes.PublishedPackage->dependentPackages()});

            const fs::path ManifestJsonPath = PkgStageDir / registry_schema::ManifestFileName;
            INK_TRY(writeTextFile(ManifestJsonPath, LocalManifestBody));

            const fs::path IndexJsonPath = StageGuard.Path / PackageDir / registry_schema::IndexFileName;
            formats::JsonObject VersionObj;
            VersionObj.emplace(registry_schema::KeyVersion, formats::JsonValue{Node.Manifest.Version.toString()});
            VersionObj.emplace(registry_schema::KeyManifest, formats::JsonValue{Node.Manifest.Version.toString() + "/" + std::string(registry_schema::ManifestFileName)});
            formats::JsonArray VersionsArr;
            VersionsArr.push_back(formats::JsonValue{std::move(VersionObj)});
            formats::JsonObject IndexObj;
            IndexObj.emplace(registry_schema::KeyPackage, formats::JsonValue{Node.Manifest.Name});
            IndexObj.emplace(registry_schema::KeyVersions, formats::JsonValue{std::move(VersionsArr)});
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

            // Optional Stage 8.5 remote HTTP(S) registry upload: stage artifacts by SHA-256 via PUT first, then atomically register manifest.json via POST!
            if (HasRemote && !Options.DryRun)
            {
                if (Options.BuildOptions.Offline || Options.BuildOptions.Frozen)
                {
                    return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::WorkspaceDependencyResolutionFailed>({}, Node.Manifest.Name, "cannot publish to remote registry in --offline/--frozen mode"));
                }

                auto UploadArtifact = [&](const fs::path& LocalFile, std::string_view HexDigest) -> std::expected<void, core::Diagnostic>
                {
                    auto Bytes = core::readFileBytes(LocalFile);
                    if (!Bytes)
                    {
                        return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::WorkspaceCacheIoFailed>({}, utf8Path(LocalFile), "unable to read staged artifact for remote upload: " + Bytes.error().message()));
                    }
                    const std::string Url = registry_schema::artifactUrl(BaseUrl, HexDigest);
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

                const std::string RemoteManifestBody = serializePrebuiltManifestJson(Node, PrebuiltManifestVariantInfo{TargetKey, Options.MarkAsDefaultVariant, registry_schema::artifactUrl(BaseUrl, MetaShaHex), ArchShaHex.empty() ? std::string{} : registry_schema::artifactUrl(BaseUrl, ArchShaHex), MetaShaHex, ArchShaHex, BuildUuidHex, BaseUrl, nullptr, {}, BuildRes.PublishedPackage->dependentPackages()});
                const std::string ManifestUrl = registry_schema::packageManifestUrl(BaseUrl, Node.Manifest.Name, Node.Manifest.Version.toString());
                INK_TRY_ASSIGN(const auto PostResp, Transport->httpPost(ManifestUrl, std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(RemoteManifestBody.data()), RemoteManifestBody.size()), "application/json"));
                if (PostResp.StatusCode == 409)
                {
                    return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::WorkspaceDependencyResolutionFailed>({}, Node.Manifest.Name, "remote registry rejected conflicting version manifest overwrite (HTTP 409)"));
                }
                if (PostResp.StatusCode < 200 || PostResp.StatusCode >= 300)
                {
                    return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::WorkspaceDependencyResolutionFailed>({}, Node.Manifest.Name, "remote registry manifest registration failed (HTTP " + std::to_string(PostResp.StatusCode) + ")"));
                }
            }

            Result.Artifacts.push_back(std::move(Published));
        }

        return Result;
    }
} // namespace ink::toolchain::workspace
