#include "ink/toolchain/workspace/workspace_graph.h"
#include "ink/toolchain/workspace/http_registry_client.h"

#include "ink/core/diagnostic/diagnostic_builder.h"
#include "ink/core/name/module_names.h"
#include "ink/core/support/byte_io.h"
#include "ink/core/support/graph_scc.h"
#include "ink/core/support/hex.h"
#include "ink/core/support/macro_utils.h"
#include "ink/core/support/native_path.h"
#include "ink/core/support/sha256.h"
#include "ink/inkmeta/container_reader.h"
#include "ink/inkmeta/manifest_lite.h"
#include "ink/inkmeta/meta_format.h"
#include "json_mini.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <queue>
#include <set>
#include <unordered_map>
#include <unordered_set>

namespace ink::toolchain::workspace
{
    namespace
    {
        namespace fs = std::filesystem;

        constexpr std::array<core::Version, 2> BuiltinSupportedLanguageVersions = {
            core::Version(0U, 0U, 1U),
            core::Version(1U, 0U, 0U),
        };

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

        bool isHttpUrl(std::string_view Text) noexcept
        {
            return Text.starts_with("http://") || Text.starts_with("https://");
        }

        std::string joinUrl(std::string_view Base, std::string_view Rel)
        {
            if (isHttpUrl(Rel))
            {
                return std::string(Rel);
            }
            std::string Out(Base);
            if (const std::size_t LastSlash = Out.rfind('/'); LastSlash != std::string::npos && !Out.ends_with('/'))
            {
                Out.resize(LastSlash + 1U);
            }
            while (!Out.empty() && Out.back() == '/' && Rel.starts_with('/'))
            {
                Out.pop_back();
            }
            Out.append(Rel);
            return Out;
        }

        std::string joinRegistryBaseUrl(std::string_view Base, std::string_view Suffix)
        {
            std::string Out(Base);
            while (!Out.empty() && Out.back() == '/')
            {
                Out.pop_back();
            }
            if (!Suffix.starts_with('/'))
            {
                Out.push_back('/');
            }
            Out.append(Suffix);
            return Out;
        }

        std::expected<std::string, core::Diagnostic> readFileString(std::string_view Path, std::string_view PackageName)
        {
            const fs::path Native = fromUtf8Path(Path);
            std::error_code Ec;
            const auto Size = fs::file_size(Native, Ec);
            INK_RETURN_UNEXPECTED_IF(Ec, core::makeDiagnostic<core::DiagnosticKind::WorkspaceDependencyResolutionFailed>({}, std::string(PackageName), "failed to stat '" + std::string(Path) + "': " + Ec.message()));
            std::ifstream In(Native, std::ios::binary);
            INK_RETURN_UNEXPECTED_IF(!In.is_open(), core::makeDiagnostic<core::DiagnosticKind::WorkspaceDependencyResolutionFailed>({}, std::string(PackageName), "failed to open '" + std::string(Path) + "'"));
            std::string Content(static_cast<std::size_t>(Size), '\0');
            if (Size > 0U)
            {
                In.read(Content.data(), static_cast<std::streamsize>(Size));
                INK_RETURN_UNEXPECTED_IF(!In.good() || static_cast<std::uintmax_t>(In.gcount()) != Size, core::makeDiagnostic<core::DiagnosticKind::WorkspaceDependencyResolutionFailed>({}, std::string(PackageName), "failed to read '" + std::string(Path) + "'"));
            }
            return Content;
        }

        std::expected<void, core::Diagnostic> writeBytesFile(const fs::path& Path, std::span<const std::uint8_t> Data)
        {
            std::error_code Ec;
            if (Path.has_parent_path())
            {
                fs::create_directories(Path.parent_path(), Ec);
                INK_RETURN_UNEXPECTED_IF(Ec, core::makeDiagnostic<core::DiagnosticKind::WorkspaceCacheIoFailed>({}, utf8Path(Path), "failed to create cache directory: " + Ec.message()));
            }
            std::ofstream Out(Path, std::ios::binary | std::ios::trunc);
            INK_RETURN_UNEXPECTED_IF(!Out.is_open(), core::makeDiagnostic<core::DiagnosticKind::WorkspaceCacheIoFailed>({}, utf8Path(Path), "failed to write cached artifact"));
            if (!Data.empty())
            {
                Out.write(reinterpret_cast<const char*>(Data.data()), static_cast<std::streamsize>(Data.size()));
            }
            Out.flush();
            INK_RETURN_UNEXPECTED_IF(!Out.good(), core::makeDiagnostic<core::DiagnosticKind::WorkspaceCacheIoFailed>({}, utf8Path(Path), "incomplete write to cached artifact"));
            return {};
        }

        core::Diagnostic metaErrorToWorkspaceDiag(const inkmeta::MetaError& Err, std::string_view PackageName)
        {
            const std::string Target = Err.ArtifactPath.empty() ? std::string(PackageName) : Err.ArtifactPath;
            switch (Err.Kind)
            {
            case inkmeta::MetaErrorKind::ContainerCorrupted:
                return core::makeDiagnostic<core::DiagnosticKind::InkMetaContainerCorrupted>({}, Target, Err.Message);
            case inkmeta::MetaErrorKind::InvalidRecordPayload:
                return core::makeDiagnostic<core::DiagnosticKind::InkMetaInvalidRecordPayload>({}, std::string(PackageName), Err.Message);
            case inkmeta::MetaErrorKind::IncompatibleDependency:
                return core::makeDiagnostic<core::DiagnosticKind::InkMetaIncompatibleDependency>({}, std::string(PackageName), Err.Message);
            case inkmeta::MetaErrorKind::CapacityExceeded:
                return core::makeDiagnostic<core::DiagnosticKind::InkMetaCapacityExceeded>({}, Target, Err.Message);
            case inkmeta::MetaErrorKind::Io:
                return core::makeDiagnostic<core::DiagnosticKind::WorkspaceDependencyResolutionFailed>({}, std::string(PackageName), "failed to read metadata '" + Target + "': " + Err.Message);
            }
            return core::makeDiagnostic<core::DiagnosticKind::InkMetaContainerCorrupted>({}, Target, Err.Message);
        }

        std::expected<inkmeta::PackageManifestLite, core::Diagnostic> inspectInkMetaHeader(std::string_view MetaPath, std::string_view ExpectedPackageName)
        {
            auto Reader = inkmeta::InkMetaContainerReader::openFile(MetaPath);
            if (!Reader)
            {
                return std::unexpected(metaErrorToWorkspaceDiag(Reader.error(), ExpectedPackageName));
            }
            auto Lite = inkmeta::readPackageManifestLite(**Reader, MetaPath, ExpectedPackageName);
            if (!Lite)
            {
                return std::unexpected(metaErrorToWorkspaceDiag(Lite.error(), ExpectedPackageName));
            }
            return std::move(*Lite);
        }

        bool manifestTargetMatches(const inkmeta::PackageManifestLite& Lite, const target::TargetContext& Target)
        {
            std::vector<std::string> TargetFlags(Target.abiFlags().begin(), Target.abiFlags().end());
            std::ranges::sort(TargetFlags);
            std::vector<std::string> LiteFlags = Lite.AbiFlags;
            std::ranges::sort(LiteFlags);
            return Lite.Arch == Target.arch() && Lite.OS == Target.os() && Lite.AbiEnvironment == Target.abiEnvironment() && LiteFlags == TargetFlags && Lite.PointerBits == static_cast<std::uint32_t>(Target.pointerWidth()) && Lite.CIntBitWidth == Target.cIntBitWidth() && Lite.SupportsCVariadic == Target.supportsCVariadic() && Lite.MaxAlignment == Target.maxAlignment() && Lite.Order == Target.byteOrder();
        }

        std::expected<std::array<std::uint8_t, 16>, std::string> parseUuidHex16(std::string_view Hex)
        {
            if (Hex.size() != 32U)
            {
                return std::unexpected("expected 32 lowercase hex digits for UUID");
            }
            const auto Bytes = core::fromLowerHex(Hex);
            if (!Bytes || Bytes->size() != 16U)
            {
                return std::unexpected("invalid lowercase hex UUID");
            }
            std::array<std::uint8_t, 16> Out{};
            std::memcpy(Out.data(), Bytes->data(), 16U);
            return Out;
        }

        std::expected<std::array<std::uint8_t, 32>, std::string> parseShaHex32(std::string_view Hex)
        {
            if (Hex.size() != 64U)
            {
                return std::unexpected("expected 64 lowercase hex digits for SHA-256");
            }
            const auto Bytes = core::fromLowerHex(Hex);
            if (!Bytes || Bytes->size() != 32U)
            {
                return std::unexpected("invalid lowercase hex SHA-256");
            }
            std::array<std::uint8_t, 32> Out{};
            std::memcpy(Out.data(), Bytes->data(), 32U);
            return Out;
        }

        bool supportsLanguageVersion(std::optional<core::Version> Required, std::span<const core::Version> Supported) noexcept
        {
            if (!Required.has_value())
            {
                return true;
            }
            for (const core::Version& Ver : Supported)
            {
                if (Ver >= *Required)
                {
                    return true;
                }
            }
            return false;
        }

        std::string formatVersionList(std::span<const core::Version> Versions)
        {
            std::string Out = "[";
            for (std::size_t I = 0U; I < Versions.size(); ++I)
            {
                if (I > 0U)
                {
                    Out.append(", ");
                }
                Out.append(Versions[I].toString());
            }
            Out.push_back(']');
            return Out;
        }

        struct IndexVariantRecord
        {
                std::string TargetKey;
                std::vector<std::pair<std::string, bool>> EffectiveFeatures;
                bool IsDefault = false;
                std::string MetaLocation;
                std::string ArtifactLocation;
                std::optional<std::array<std::uint8_t, 32>> ContentSha256;
                std::optional<std::array<std::uint8_t, 16>> BuildUuid;
                std::vector<std::pair<std::string, std::array<std::uint8_t, 16>>> RequiredDependencyBuilds;
                std::vector<std::string> CompanionLocations;
        };

        struct IndexVersionManifest
        {
                std::string PackageName;
                core::Version Version = core::Version(0U, 0U, 0U);
                std::optional<core::Version> RequiredInkVersion;
                bool HasFeatureDecls = false;
                std::unordered_map<std::string, std::vector<std::string>> Features;
                std::vector<DependencyDecl> Dependencies;
                std::optional<std::string> SourceArchiveLocation;
                std::optional<std::array<std::uint8_t, 32>> SourceArchiveSha256;
                std::optional<std::string> LocalSourceDir;
                std::vector<IndexVariantRecord> Variants;
                std::string ManifestLocation;
        };

        std::expected<IndexVersionManifest, core::Diagnostic> parseVersionManifestJson(const detail::JsonObject& Obj, std::string_view ExpectedPkg, std::string_view BaseLocation, std::string_view IndexBaseDirOrUrl)
        {
            IndexVersionManifest Out;
            Out.ManifestLocation = std::string(BaseLocation);
            Out.PackageName = std::string(ExpectedPkg);
            if (const auto It = Obj.find("package"); It != Obj.end())
            {
                const auto* S = It->second.asString();
                INK_RETURN_UNEXPECTED_IF(S == nullptr || *S != ExpectedPkg, core::makeDiagnostic<core::DiagnosticKind::InkMetaIncompatibleDependency>({}, std::string(ExpectedPkg), "version manifest package name mismatch"));
            }
            {
                const auto It = Obj.find("version");
                const auto* S = It != Obj.end() ? It->second.asString() : nullptr;
                const auto V = S != nullptr ? core::Version::parse(*S) : std::nullopt;
                INK_RETURN_UNEXPECTED_IF(!V.has_value(), core::makeDiagnostic<core::DiagnosticKind::WorkspaceDependencyResolutionFailed>({}, std::string(ExpectedPkg), "invalid or missing version in index manifest '" + std::string(BaseLocation) + "'"));
                Out.Version = *V;
            }
            if (const auto It = Obj.find("ink_version"); It != Obj.end() && !It->second.isNull())
            {
                const auto* S = It->second.asString();
                const auto V = S != nullptr ? core::Version::parse(*S) : std::nullopt;
                INK_RETURN_UNEXPECTED_IF(!V.has_value(), core::makeDiagnostic<core::DiagnosticKind::WorkspaceDependencyResolutionFailed>({}, std::string(ExpectedPkg), "invalid ink_version in index manifest '" + std::string(BaseLocation) + "'"));
                Out.RequiredInkVersion = *V;
            }
            if (const auto It = Obj.find("features"); It != Obj.end() && !It->second.isNull())
            {
                const auto* FObj = It->second.asObject();
                INK_RETURN_UNEXPECTED_IF(FObj == nullptr, core::makeDiagnostic<core::DiagnosticKind::InkMetaIncompatibleDependency>({}, std::string(ExpectedPkg), "invalid features table in index manifest"));
                Out.HasFeatureDecls = true;
                for (const auto& [FName, FVal] : *FObj)
                {
                    const auto* Arr = FVal.asArray();
                    INK_RETURN_UNEXPECTED_IF(Arr == nullptr, core::makeDiagnostic<core::DiagnosticKind::InkMetaIncompatibleDependency>({}, std::string(ExpectedPkg), "feature entry in index manifest must be array"));
                    std::vector<std::string> Targets;
                    for (const auto& Elem : *Arr)
                    {
                        const auto* S = Elem.asString();
                        INK_RETURN_UNEXPECTED_IF(S == nullptr, core::makeDiagnostic<core::DiagnosticKind::InkMetaIncompatibleDependency>({}, std::string(ExpectedPkg), "feature target must be string"));
                        Targets.push_back(*S);
                    }
                    Out.Features.emplace(FName, std::move(Targets));
                }
            }
            const auto ResolveLoc = [&](std::string_view Rel) -> std::string
            {
                if (isHttpUrl(Rel))
                {
                    return std::string(Rel);
                }
                if (isHttpUrl(IndexBaseDirOrUrl))
                {
                    return joinUrl(IndexBaseDirOrUrl, Rel);
                }
                const fs::path P = fromUtf8Path(Rel);
                if (P.is_absolute())
                {
                    return utf8Path(P.lexically_normal());
                }
                const fs::path BaseFs = fromUtf8Path(IndexBaseDirOrUrl);
                std::error_code Ec;
                const fs::path Joined = BaseFs / P;
                const fs::path Canon = fs::weakly_canonical(Joined, Ec);
                return Ec ? utf8Path(Joined.lexically_normal()) : utf8Path(Canon);
            };
            if (const auto It = Obj.find("dependencies"); It != Obj.end() && !It->second.isNull())
            {
                const auto* Arr = It->second.asArray();
                INK_RETURN_UNEXPECTED_IF(Arr == nullptr, core::makeDiagnostic<core::DiagnosticKind::WorkspaceDependencyResolutionFailed>({}, std::string(ExpectedPkg), "invalid dependencies array in index manifest"));
                for (const auto& DElem : *Arr)
                {
                    const auto* DObj = DElem.asObject();
                    INK_RETURN_UNEXPECTED_IF(DObj == nullptr, core::makeDiagnostic<core::DiagnosticKind::WorkspaceDependencyResolutionFailed>({}, std::string(ExpectedPkg), "dependency entry must be object"));
                    DependencyDecl Dep;
                    Dep.DeclaringManifest = Out.ManifestLocation;
                    const auto NIt = DObj->find("name");
                    const auto* NStr = NIt != DObj->end() ? NIt->second.asString() : nullptr;
                    INK_RETURN_UNEXPECTED_IF(NStr == nullptr || NStr->empty(), core::makeDiagnostic<core::DiagnosticKind::WorkspaceDependencyResolutionFailed>({}, std::string(ExpectedPkg), "dependency missing name"));
                    Dep.Name = *NStr;
                    if (const auto VIt = DObj->find("version"); VIt != DObj->end() && VIt->second.isString())
                    {
                        Dep.VersionReq = *VIt->second.asString();
                    }
                    if (const auto SIt = DObj->find("sysroot"); SIt != DObj->end() && SIt->second.isBool() && *SIt->second.asBool())
                    {
                        Dep.Origin = PackageOriginKind::Sysroot;
                    }
                    else if (const auto MIt = DObj->find("meta"); MIt != DObj->end() && MIt->second.isString())
                    {
                        Dep.Origin = PackageOriginKind::PrebuiltMetadata;
                        Dep.PrebuiltInkMetaPath = ResolveLoc(*MIt->second.asString());
                    }
                    else if (const auto IIt = DObj->find("index"); IIt != DObj->end() && IIt->second.isString())
                    {
                        Dep.Origin = PackageOriginKind::PrebuiltIndex;
                        Dep.PrebuiltIndexLocation = ResolveLoc(*IIt->second.asString());
                    }
                    else if (const auto PIt = DObj->find("path"); PIt != DObj->end() && PIt->second.isString())
                    {
                        Dep.Origin = PackageOriginKind::LocalPath;
                        Dep.LocalPath = ResolveLoc(*PIt->second.asString());
                    }
                    else
                    {
                        Dep.Origin = PackageOriginKind::RegistryPackage;
                    }
                    if (const auto DFIt = DObj->find("default_features"); DFIt != DObj->end() && DFIt->second.isBool())
                    {
                        Dep.DefaultFeatures = *DFIt->second.asBool();
                    }
                    if (const auto FIt = DObj->find("features"); FIt != DObj->end() && FIt->second.isArray())
                    {
                        for (const auto& F : *FIt->second.asArray())
                        {
                            if (const auto* FS = F.asString())
                            {
                                Dep.Features.push_back(*FS);
                            }
                        }
                    }
                    Out.Dependencies.push_back(std::move(Dep));
                }
            }
            if (const auto It = Obj.find("source"); It != Obj.end() && It->second.isObject())
            {
                const auto* SObj = It->second.asObject();
                if (const auto DIt = SObj->find("local_dir"); DIt != SObj->end() && DIt->second.isString())
                {
                    Out.LocalSourceDir = ResolveLoc(*DIt->second.asString());
                }
                if (const auto AIt = SObj->find("archive"); AIt != SObj->end() && AIt->second.isString())
                {
                    Out.SourceArchiveLocation = ResolveLoc(*AIt->second.asString());
                }
                if (const auto HIt = SObj->find("sha256"); HIt != SObj->end() && HIt->second.isString())
                {
                    auto ParsedSha = parseShaHex32(*HIt->second.asString());
                    INK_RETURN_UNEXPECTED_IF(!ParsedSha, core::makeDiagnostic<core::DiagnosticKind::WorkspaceDependencyResolutionFailed>({}, std::string(ExpectedPkg), "invalid source sha256 in index manifest"));
                    Out.SourceArchiveSha256 = *ParsedSha;
                }
            }
            if (const auto It = Obj.find("variants"); It != Obj.end() && It->second.isArray())
            {
                for (const auto& VElem : *It->second.asArray())
                {
                    const auto* VObj = VElem.asObject();
                    INK_RETURN_UNEXPECTED_IF(VObj == nullptr, core::makeDiagnostic<core::DiagnosticKind::InkMetaIncompatibleDependency>({}, std::string(ExpectedPkg), "variant record must be JSON object"));
                    IndexVariantRecord Var;
                    if (const auto F = VObj->find("target_key"); F != VObj->end() && F->second.isString())
                    {
                        Var.TargetKey = *F->second.asString();
                    }
                    if (const auto F = VObj->find("is_default"); F != VObj->end() && F->second.isBool())
                    {
                        Var.IsDefault = *F->second.asBool();
                    }
                    if (const auto F = VObj->find("meta"); F != VObj->end() && F->second.isString())
                    {
                        Var.MetaLocation = ResolveLoc(*F->second.asString());
                    }
                    if (const auto F = VObj->find("artifact"); F != VObj->end() && F->second.isString())
                    {
                        Var.ArtifactLocation = ResolveLoc(*F->second.asString());
                    }
                    if (const auto F = VObj->find("companions"); F != VObj->end() && F->second.isArray())
                    {
                        for (const auto& C : *F->second.asArray())
                        {
                            if (const auto* CS = C.asString())
                            {
                                Var.CompanionLocations.push_back(ResolveLoc(*CS));
                            }
                        }
                    }
                    if (const auto F = VObj->find("sha256"); F != VObj->end() && F->second.isString())
                    {
                        auto H = parseShaHex32(*F->second.asString());
                        INK_RETURN_UNEXPECTED_IF(!H, core::makeDiagnostic<core::DiagnosticKind::InkMetaIncompatibleDependency>({}, std::string(ExpectedPkg), "invalid variant sha256"));
                        Var.ContentSha256 = *H;
                    }
                    if (const auto F = VObj->find("build_uuid"); F != VObj->end() && F->second.isString())
                    {
                        auto U = parseUuidHex16(*F->second.asString());
                        INK_RETURN_UNEXPECTED_IF(!U, core::makeDiagnostic<core::DiagnosticKind::InkMetaIncompatibleDependency>({}, std::string(ExpectedPkg), "invalid variant build_uuid"));
                        Var.BuildUuid = *U;
                    }
                    if (const auto F = VObj->find("effective_features"); F != VObj->end() && F->second.isArray())
                    {
                        for (const auto& PairVal : *F->second.asArray())
                        {
                            const auto* Pair = PairVal.asArray();
                            INK_RETURN_UNEXPECTED_IF(Pair == nullptr || Pair->size() != 2U || !(*Pair)[0].isString() || !(*Pair)[1].isBool(), core::makeDiagnostic<core::DiagnosticKind::InkMetaIncompatibleDependency>({}, std::string(ExpectedPkg), "invalid effective_features entry in index variant"));
                            Var.EffectiveFeatures.emplace_back(*(*Pair)[0].asString(), *(*Pair)[1].asBool());
                        }
                        std::ranges::sort(Var.EffectiveFeatures, {}, &std::pair<std::string, bool>::first);
                    }
                    if (const auto F = VObj->find("required_dependency_builds"); F != VObj->end() && F->second.isArray())
                    {
                        for (const auto& PairVal : *F->second.asArray())
                        {
                            const auto* Pair = PairVal.asArray();
                            INK_RETURN_UNEXPECTED_IF(Pair == nullptr || Pair->size() != 2U || !(*Pair)[0].isString() || !(*Pair)[1].isString(), core::makeDiagnostic<core::DiagnosticKind::InkMetaIncompatibleDependency>({}, std::string(ExpectedPkg), "invalid required_dependency_builds entry in index variant"));
                            auto U = parseUuidHex16(*(*Pair)[1].asString());
                            INK_RETURN_UNEXPECTED_IF(!U, core::makeDiagnostic<core::DiagnosticKind::InkMetaIncompatibleDependency>({}, std::string(ExpectedPkg), "invalid dependency build UUID in index variant"));
                            Var.RequiredDependencyBuilds.emplace_back(*(*Pair)[0].asString(), *U);
                        }
                        std::ranges::sort(Var.RequiredDependencyBuilds, {}, &std::pair<std::string, std::array<std::uint8_t, 16>>::first);
                    }
                    Out.Variants.push_back(std::move(Var));
                }
            }
            return Out;
        }

        std::expected<std::vector<IndexVersionManifest>, core::Diagnostic> loadIndexCandidates(std::string_view PackageName, std::string_view IndexLocation, const BuildPlanOptions& Options)
        {
            const bool IsRemote = isHttpUrl(IndexLocation);
            std::string IndexText;
            std::string IndexBaseDirOrUrl;
            if (IsRemote)
            {
                if (Options.Offline || Options.Frozen)
                {
                    return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::WorkspaceDependencyResolutionFailed>({}, std::string(PackageName), "network access forbidden in --offline/--frozen mode for index '" + std::string(IndexLocation) + "'"));
                }
                const RegistryTransport* Transport = Options.RemoteRegistry != nullptr ? Options.RemoteRegistry : &HttpRegistryTransport::defaultInstance();
                INK_TRY_ASSIGN(const auto Bytes, Transport->httpGet(IndexLocation));
                IndexText.assign(reinterpret_cast<const char*>(Bytes.data()), Bytes.size());
                IndexBaseDirOrUrl = std::string(IndexLocation);
            }
            else
            {
                INK_TRY_ASSIGN(IndexText, readFileString(IndexLocation, PackageName));
                IndexBaseDirOrUrl = utf8Path(fromUtf8Path(IndexLocation).parent_path());
            }

            auto Parsed = detail::parseJson(IndexText);
            INK_RETURN_UNEXPECTED_IF(!Parsed || !Parsed->isObject(), core::makeDiagnostic<core::DiagnosticKind::WorkspaceDependencyResolutionFailed>({}, std::string(PackageName), "failed to parse index JSON '" + std::string(IndexLocation) + "'"));
            const auto& Root = *Parsed->asObject();
            const auto VIt = Root.find("versions");
            INK_RETURN_UNEXPECTED_IF(VIt == Root.end() || !VIt->second.isArray(), core::makeDiagnostic<core::DiagnosticKind::WorkspaceDependencyResolutionFailed>({}, std::string(PackageName), "index JSON missing 'versions' array"));

            std::vector<IndexVersionManifest> Out;
            for (const auto& Entry : *VIt->second.asArray())
            {
                const auto* EObj = Entry.asObject();
                INK_RETURN_UNEXPECTED_IF(EObj == nullptr, core::makeDiagnostic<core::DiagnosticKind::WorkspaceDependencyResolutionFailed>({}, std::string(PackageName), "index version entry must be JSON object"));
                if (const auto MIt = EObj->find("manifest"); MIt != EObj->end() && MIt->second.isString())
                {
                    const std::string ManifestLoc = IsRemote ? joinUrl(IndexBaseDirOrUrl, *MIt->second.asString()) : utf8Path(fromUtf8Path(IndexBaseDirOrUrl) / fromUtf8Path(*MIt->second.asString()));
                    std::string ManifestText;
                    std::string ManifestBase;
                    if (isHttpUrl(ManifestLoc))
                    {
                        INK_RETURN_UNEXPECTED_IF(Options.Offline || Options.Frozen, core::makeDiagnostic<core::DiagnosticKind::WorkspaceDependencyResolutionFailed>({}, std::string(PackageName), "cannot fetch remote version manifest '" + ManifestLoc + "' in --offline/--frozen mode"));
                        const RegistryTransport* Transport = Options.RemoteRegistry != nullptr ? Options.RemoteRegistry : &HttpRegistryTransport::defaultInstance();
                        INK_TRY_ASSIGN(const auto Bytes, Transport->httpGet(ManifestLoc));
                        ManifestText.assign(reinterpret_cast<const char*>(Bytes.data()), Bytes.size());
                        ManifestBase = ManifestLoc;
                    }
                    else
                    {
                        INK_TRY_ASSIGN(ManifestText, readFileString(ManifestLoc, PackageName));
                        ManifestBase = utf8Path(fromUtf8Path(ManifestLoc).parent_path());
                    }
                    auto MParsed = detail::parseJson(ManifestText);
                    INK_RETURN_UNEXPECTED_IF(!MParsed || !MParsed->isObject(), core::makeDiagnostic<core::DiagnosticKind::WorkspaceDependencyResolutionFailed>({}, std::string(PackageName), "failed to parse version manifest JSON '" + ManifestLoc + "'"));
                    INK_TRY_ASSIGN(auto VerMan, parseVersionManifestJson(*MParsed->asObject(), PackageName, ManifestLoc, ManifestBase));
                    Out.push_back(std::move(VerMan));
                }
                else
                {
                    INK_TRY_ASSIGN(auto VerMan, parseVersionManifestJson(*EObj, PackageName, IndexLocation, IndexBaseDirOrUrl));
                    Out.push_back(std::move(VerMan));
                }
            }
            // Sort highest version first for solver preference.
            std::ranges::sort(Out, [](const IndexVersionManifest& A, const IndexVersionManifest& B)
                              {
                                  return A.Version > B.Version;
                              });
            return Out;
        }

        std::expected<std::string, core::Diagnostic> materializeArtifactToCache(std::string_view PackageName, std::string_view Location, std::optional<std::array<std::uint8_t, 32>> ExpectedSha, std::string_view FileNameHint, const BuildPlanOptions& Options, std::string_view WorkspaceRootDir)
        {
            if (!isHttpUrl(Location))
            {
                if (ExpectedSha.has_value())
                {
                    INK_TRY_ASSIGN(const auto ActualSha, LockfileManager::computeFileSha256(Location));
                    if (ActualSha != *ExpectedSha)
                    {
                        return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::InkMetaContainerCorrupted>({}, std::string(Location), "SHA-256 digest mismatch for prebuilt artifact of '" + std::string(PackageName) + "'"));
                    }
                }
                return std::string(Location);
            }
            const std::string CacheRoot = !Options.RegistryCacheDir.empty() ? Options.RegistryCacheDir : utf8Path(fromUtf8Path(WorkspaceRootDir) / "target" / ".registry-cache");
            const std::string ShaHex = ExpectedSha.has_value() ? core::toLowerHex(*ExpectedSha) : core::toLowerHex(core::sha256(std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(Location.data()), Location.size())));
            const fs::path CachedFile = fromUtf8Path(CacheRoot) / "artifacts" / ShaHex / fromUtf8Path(FileNameHint);
            std::error_code Ec;
            if (fs::is_regular_file(CachedFile, Ec) && !Ec)
            {
                if (ExpectedSha.has_value())
                {
                    INK_TRY_ASSIGN(const auto ActualSha, LockfileManager::computeFileSha256(utf8Path(CachedFile)));
                    if (ActualSha == *ExpectedSha)
                    {
                        return utf8Path(CachedFile);
                    }
                }
                else
                {
                    return utf8Path(CachedFile);
                }
            }
            if (Options.Offline || Options.Frozen)
            {
                return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::WorkspaceDependencyResolutionFailed>({}, std::string(PackageName), "missing cached artifact '" + std::string(Location) + "' in --offline/--frozen mode"));
            }
            const RegistryTransport* Transport = Options.RemoteRegistry != nullptr ? Options.RemoteRegistry : &HttpRegistryTransport::defaultInstance();
            INK_TRY_ASSIGN(const auto Bytes, Transport->httpGet(Location));
            if (ExpectedSha.has_value())
            {
                const auto ActualSha = core::sha256(Bytes);
                if (ActualSha != *ExpectedSha)
                {
                    return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::InkMetaContainerCorrupted>({}, std::string(Location), "downloaded artifact SHA-256 mismatch for '" + std::string(PackageName) + "'"));
                }
            }
            INK_TRY(writeBytesFile(CachedFile, Bytes));
            return utf8Path(CachedFile);
        }

        std::string computePackageFingerprint(const PackageNode& Node, bool IsExecutableRoot, const ProfileSpec& Profile, const driver::ResolvedTargetSpec& Target, const core::SemaConfigLimits& Limits, const PackageFileGrant& EffectiveGrant, const BuildPlanOptions& Options, const std::vector<std::pair<std::string, std::string>>& DirectDepFingerprints)
        {
            core::Sha256Hasher Hasher;
            const auto HashStr = [&](std::string_view S)
            {
                const auto Len = core::littleEndianBytes(static_cast<std::uint64_t>(S.size()));
                Hasher.update(Len);
                Hasher.update(S);
            };
            const auto HashU64 = [&](std::uint64_t V)
            {
                Hasher.update(core::littleEndianBytes(V));
            };

            HashStr(Node.Manifest.Name);
            HashStr(Node.Manifest.Version.toString());
            HashU64(IsExecutableRoot ? 1ULL : 0ULL);
            HashU64(Node.IsUnitTestBuild ? 1ULL : 0ULL);
            HashStr(driver::driverBuildModeName(Profile.BuildModeValue));
            HashStr(codegen::codeGenOptLevelName(Profile.OptLevel));
            HashStr(codegen::debugInfoLevelName(Profile.DebugInfo));
            HashStr(codegen::relocModelKindName(Profile.RelocModel));
            HashStr(codegen::codeModelKindName(Profile.CodeModel));
            HashU64(Profile.StripSymbols ? 1ULL : 0ULL);

            HashStr(Target.NormalizedTriple);
            HashStr(LockfileManager::formatTargetKey(Target.Target));
            HashStr(Options.TargetSpec.Cpu);
            HashU64(Options.TargetSpec.MachineFeatures.size());
            for (const auto& F : Options.TargetSpec.MachineFeatures)
            {
                HashStr(F);
            }

            HashU64(Limits.ComptimeMaxSteps);
            HashU64(Limits.ComptimeMaxCallDepth);
            HashU64(Limits.ComptimeMaxHeapBytes);
            HashU64(Limits.ComptimeMaxHeapSlots);
            HashU64(Limits.TemplateMaxInstantiationDepth);

            HashU64(EffectiveGrant.AllowComptimeAbsIo ? 1ULL : 0ULL);
            HashU64(EffectiveGrant.AllowComptimeOutsideIo ? 1ULL : 0ULL);

            HashU64(Options.LintOverrides.size());
            for (const auto& O : Options.LintOverrides)
            {
                HashStr(O.LintName);
                HashU64(static_cast<std::uint64_t>(O.Level));
            }
            std::vector<std::string> SortedExtLints = Options.ExtensionLintNames;
            std::ranges::sort(SortedExtLints);
            HashU64(SortedExtLints.size());
            for (const auto& E : SortedExtLints)
            {
                HashStr(E);
            }

            // Normalized native providers
            std::vector<std::tuple<std::string, std::string, std::string, std::vector<std::string>>> NormProvs;
            for (const auto& P : Node.Manifest.NativeProviders)
            {
                std::vector<std::string> Syms = P.Symbols;
                std::ranges::sort(Syms);
                NormProvs.emplace_back(P.Target, P.Library, std::string(target::nativeProviderKindName(P.Kind)), std::move(Syms));
            }
            std::ranges::sort(NormProvs);
            HashU64(NormProvs.size());
            for (const auto& [Tgt, Lib, KindStr, Syms] : NormProvs)
            {
                HashStr(Tgt);
                HashStr(Lib);
                HashStr(KindStr);
                HashU64(Syms.size());
                for (const auto& Sym : Syms)
                {
                    HashStr(Sym);
                }
            }

            HashU64(inkmeta::CurrentInkCallAbiVersion);
            HashStr(inkmeta::CurrentSemanticsVer);

            // Sorted feature inputs
            std::vector<std::pair<std::string, bool>> SortedFeats(Node.FeatureInputs.begin(), Node.FeatureInputs.end());
            std::ranges::sort(SortedFeats, {}, &std::pair<std::string, bool>::first);
            HashU64(SortedFeats.size());
            for (const auto& [K, V] : SortedFeats)
            {
                HashStr(K);
                HashU64(V ? 1ULL : 0ULL);
            }

            // Sorted effective config values
            std::vector<std::pair<std::string, ConfigValue>> SortedCfg(Node.EffectiveConfig.begin(), Node.EffectiveConfig.end());
            std::ranges::sort(SortedCfg, {}, &std::pair<std::string, ConfigValue>::first);
            HashU64(SortedCfg.size());
            for (const auto& [K, V] : SortedCfg)
            {
                HashStr(K);
                HashU64(V.index());
                if (const auto* B = std::get_if<bool>(&V))
                {
                    HashU64(*B ? 1ULL : 0ULL);
                }
                else if (const auto* I = std::get_if<std::int64_t>(&V))
                {
                    HashU64(static_cast<std::uint64_t>(*I));
                }
                else if (const auto* S = std::get_if<std::string>(&V))
                {
                    HashStr(*S);
                }
            }

            if (Node.PrebuiltBuildUuid.has_value())
            {
                HashU64(1ULL);
                Hasher.update(*Node.PrebuiltBuildUuid);
            }
            else
            {
                HashU64(0ULL);
            }

            std::vector<std::pair<std::string, std::string>> SortedDeps = DirectDepFingerprints;
            std::ranges::sort(SortedDeps, {}, &std::pair<std::string, std::string>::first);
            HashU64(SortedDeps.size());
            for (const auto& [DepName, DepFp] : SortedDeps)
            {
                HashStr(DepName);
                HashStr(DepFp);
            }

            return core::toLowerHex(Hasher.finalize());
        }

        // Resolve one closed graph for either normal scope (Scope == nullopt) or a specific TestScope.
        struct ScopeSolveInput
        {
                const WorkspaceManifestSpec& RootSpec;
                const std::unordered_map<std::string, PackageManifestSpec>& MemberByName;
                const std::vector<std::string>& SelectedMemberNames;
                const ProfileSpec& EffectiveProfile;
                const driver::ResolvedTargetSpec& EffectiveTarget;
                const std::optional<driver::ResolvedSysroot>& Sysroot;
                const std::optional<LockfileDocument>& ExistingLock;
                std::unordered_map<std::string, std::array<std::uint8_t, 32>>& ManifestRevisions;
                const BuildPlanOptions& Options;
                std::span<const core::Version> SupportedLangVersions;
                std::optional<TestScope> Scope;
                std::optional<std::string> UnitTestTargetName;
                bool IncludeDevDepsForOwner = false;
                bool DiscoverIntegration = false;
                bool DiscoverUi = false;
        };

        struct ResolvedDepState
        {
                std::string Name;
                PackageOriginKind Origin = PackageOriginKind::LocalPath;
                std::string SourceLocator;
                core::Version Version = core::Version(0U, 0U, 0U);
                PackageManifestSpec Manifest;
                std::vector<DependencyDecl> ActiveDeps;
                std::optional<std::string> PrebuiltInkMetaPath;
                std::optional<std::array<std::uint8_t, 16>> PrebuiltBuildUuid;
                std::vector<std::string> PrebuiltCompanionPaths;
                std::optional<std::array<std::uint8_t, 32>> PrebuiltContentSha256;
                std::optional<std::string> PrebuiltArtifactLocator;
                std::vector<std::pair<std::string, std::array<std::uint8_t, 16>>> PrebuiltRequiredDepBuilds;
                bool PrebuiltHasFeatureDecls = false;
                bool PrebuiltSelectedWithoutRequest = false;
                std::vector<std::pair<std::string, bool>> PrebuiltEffectiveFeatures;
                std::optional<std::string> ExplicitResourceRoot;
        };

        std::string canonicalOriginIdentity(const DependencyDecl& Decl)
        {
            switch (Decl.Origin)
            {
            case PackageOriginKind::LocalPath:
                return "path:" + Decl.LocalPath.value_or("");
            case PackageOriginKind::GitRepository:
                return "git:" + Decl.GitUrl.value_or("") + "#" + Decl.GitRev.value_or("");
            case PackageOriginKind::PrebuiltMetadata:
                return "meta:" + Decl.PrebuiltInkMetaPath.value_or("");
            case PackageOriginKind::PrebuiltIndex:
                return "index:" + Decl.PrebuiltIndexLocation.value_or("");
            case PackageOriginKind::Sysroot:
                return "sysroot:" + Decl.Name;
            case PackageOriginKind::RegistryPackage:
                return "registry:" + Decl.RegistryName.value_or("") + ":" + Decl.Name;
            }
            return "";
        }

        const LockedPackageEntry* findLockedEntry(const std::optional<LockfileDocument>& Lock, const std::optional<TestScope>& Scope, std::string_view Name) noexcept
        {
            if (!Lock.has_value())
            {
                return nullptr;
            }
            for (const auto& Pkg : Lock->Packages)
            {
                if (Pkg.Scope == Scope && Pkg.Name == Name)
                {
                    return &Pkg;
                }
            }
            return nullptr;
        }

        std::expected<std::unordered_map<std::string, bool>, core::Diagnostic> evaluateFeaturesForPackage(std::string_view PackageName, const std::unordered_map<std::string, std::vector<std::string>>& DeclaredFeatures, const std::unordered_set<std::string>& RequestedNames, bool RequestDefault, std::vector<std::pair<std::string, std::string>>* OutDepActivations)
        {
            std::unordered_set<std::string> Active;
            std::queue<std::string> Queue;

            const auto Enqueue = [&](const std::string& Name) -> std::expected<void, core::Diagnostic>
            {
                if (!DeclaredFeatures.contains(Name))
                {
                    return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::WorkspaceUnknownFeatureOrProfile>({}, Name, std::string(PackageName)));
                }
                if (Active.insert(Name).second)
                {
                    Queue.push(Name);
                }
                return {};
            };

            if (RequestDefault)
            {
                if (const auto DefIt = DeclaredFeatures.find("default"); DefIt != DeclaredFeatures.end())
                {
                    for (const std::string& Target : DefIt->second)
                    {
                        if (const std::size_t Slash = Target.find('/'); Slash != std::string::npos)
                        {
                            if (OutDepActivations != nullptr)
                            {
                                OutDepActivations->emplace_back(Target.substr(0U, Slash), Target.substr(Slash + 1U));
                            }
                        }
                        else
                        {
                            INK_TRY(Enqueue(Target));
                        }
                    }
                }
            }

            for (const std::string& Req : RequestedNames)
            {
                INK_TRY(Enqueue(Req));
            }

            while (!Queue.empty())
            {
                const std::string Cur = Queue.front();
                Queue.pop();
                if (const auto It = DeclaredFeatures.find(Cur); It != DeclaredFeatures.end())
                {
                    for (const std::string& Target : It->second)
                    {
                        if (const std::size_t Slash = Target.find('/'); Slash != std::string::npos)
                        {
                            if (OutDepActivations != nullptr)
                            {
                                OutDepActivations->emplace_back(Target.substr(0U, Slash), Target.substr(Slash + 1U));
                            }
                        }
                        else
                        {
                            INK_TRY(Enqueue(Target));
                        }
                    }
                }
            }

            std::unordered_map<std::string, bool> Frozen;
            for (const auto& [Name, Targets] : DeclaredFeatures)
            {
                (void)Targets;
                if (Name == "default")
                {
                    continue;
                }
                Frozen.emplace(Name, Active.contains(Name));
            }
            return Frozen;
        }

        std::expected<WorkspaceGraph, core::Diagnostic> resolveScopeGraph(const ScopeSolveInput& In, std::vector<LockedPackageEntry>& OutLockedEntries)
        {
            const std::string TargetKey = LockfileManager::formatTargetKey(In.EffectiveTarget.Target);
            const bool StrictlyLocked = In.Options.Locked || In.Options.Frozen;

            // Validate CLI extra & required-disabled feature spellings via normalizeWorkspaceKey (INK-D0008 on invalid spelling).
            std::vector<std::string> NormExtraFeats;
            for (const std::string& Raw : In.Options.ExtraFeatures)
            {
                auto Norm = normalizeWorkspaceKey(Raw, false);
                INK_RETURN_UNEXPECTED_IF(!Norm, core::makeDiagnostic<core::DiagnosticKind::DriverInvalidConfigOverride>({}, "--features", "invalid feature name '" + Raw + "': " + Norm.error()));
                NormExtraFeats.push_back(std::move(*Norm));
            }
            std::vector<std::string> NormDisabledFeats;
            for (const std::string& Raw : In.Options.RequiredDisabledFeatures)
            {
                auto Norm = normalizeWorkspaceKey(Raw, false);
                INK_RETURN_UNEXPECTED_IF(!Norm, core::makeDiagnostic<core::DiagnosticKind::DriverInvalidConfigOverride>({}, "--required-disabled-features", "invalid feature name '" + Raw + "': " + Norm.error()));
                NormDisabledFeats.push_back(std::move(*Norm));
            }

            // Validate CLI config override keys (INK-D0008 on invalid spelling).
            std::unordered_map<std::string, ConfigValue> NormConfigOverrides;
            for (const auto& [RawKey, Val] : In.Options.ConfigOverrides)
            {
                auto Norm = normalizeWorkspaceKey(RawKey, true);
                INK_RETURN_UNEXPECTED_IF(!Norm, core::makeDiagnostic<core::DiagnosticKind::DriverInvalidConfigOverride>({}, "--config", "invalid config key '" + RawKey + "': " + Norm.error()));
                NormConfigOverrides.insert_or_assign(std::move(*Norm), Val);
            }

            // Cache of loaded index candidates per (pkgName, indexLocation).
            std::map<std::pair<std::string, std::string>, std::vector<IndexVersionManifest>> IndexCache;

            const auto GetIndexCandidates = [&](std::string_view PkgName, std::string_view IndexLoc) -> std::expected<const std::vector<IndexVersionManifest>*, core::Diagnostic>
            {
                const std::pair<std::string, std::string> Key{std::string(PkgName), std::string(IndexLoc)};
                if (const auto It = IndexCache.find(Key); It != IndexCache.end())
                {
                    return &It->second;
                }
                INK_TRY_ASSIGN(auto Loaded, loadIndexCandidates(PkgName, IndexLoc, In.Options));
                auto [It, Inserted] = IndexCache.emplace(Key, std::move(Loaded));
                return &It->second;
            };

            const auto ResolveRegistryIndexUrl = [&](const DependencyDecl& Decl) -> std::expected<std::string, core::Diagnostic>
            {
                std::string RegName = Decl.RegistryName.value_or(In.RootSpec.DefaultRegistry.value_or("default"));
                std::string BaseUrl;
                if (const auto It = In.Options.RegistryUrls.find(RegName); It != In.Options.RegistryUrls.end())
                {
                    BaseUrl = It->second;
                }
                else if (const auto RootRegIt = In.RootSpec.Registries.find(RegName); RootRegIt != In.RootSpec.Registries.end())
                {
                    BaseUrl = RootRegIt->second;
                }
                else if (In.Options.RegistryUrls.size() == 1U && !Decl.RegistryName.has_value())
                {
                    BaseUrl = In.Options.RegistryUrls.begin()->second;
                }
                else if (In.RootSpec.Registries.size() == 1U && !Decl.RegistryName.has_value())
                {
                    BaseUrl = In.RootSpec.Registries.begin()->second;
                }
                if (BaseUrl.empty())
                {
                    return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::WorkspaceDependencyResolutionFailed>({}, Decl.Name, "no registry URL configured for registry '" + RegName + "'"));
                }
                return joinRegistryBaseUrl(BaseUrl, "/v1/packages/" + Decl.Name + "/index.json");
            };

            // Recursive backtracking solver state.
            struct SolverState
            {
                    std::map<std::string, ResolvedDepState, std::less<>> Resolved;
                    std::map<std::string, std::string, std::less<>> OriginByPkg;
                    std::map<std::string, std::vector<VersionRequirement>, std::less<>> Constraints;
                    std::map<std::string, std::array<std::uint8_t, 16>, std::less<>> RequiredUuidByPkg;
                    std::map<std::string, std::vector<DependencyDecl>, std::less<>> IncomingDecls;
            };

            SolverState InitialState;

            // Seed with selected roots (and check workspace member language versions).
            for (const std::string& RootName : In.SelectedMemberNames)
            {
                const auto& Manifest = In.MemberByName.at(RootName);
                if (!supportsLanguageVersion(Manifest.RequiredInkVersion, In.SupportedLangVersions))
                {
                    return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::WorkspaceDependencyResolutionFailed>({}, RootName, "package requires ink-version >= " + Manifest.RequiredInkVersion->toString() + ", supported versions: " + formatVersionList(In.SupportedLangVersions)));
                }
                ResolvedDepState St;
                St.Name = RootName;
                St.Origin = PackageOriginKind::LocalPath;
                St.SourceLocator = LockfileManager::formatRelativeLocator(Manifest.RootDir, In.RootSpec.WorkspaceRootDir);
                St.Version = Manifest.Version;
                St.Manifest = Manifest;
                St.ActiveDeps = Manifest.Dependencies;
                if (In.IncludeDevDepsForOwner && In.Scope.has_value() && In.Scope->OwnerPackageName == RootName)
                {
                    for (const auto& DevDep : Manifest.DevDependencies)
                    {
                        St.ActiveDeps.push_back(DevDep);
                    }
                }
                InitialState.OriginByPkg.emplace(RootName, "path:" + Manifest.RootDir);
                for (const auto& Dep : St.ActiveDeps)
                {
                    InitialState.IncomingDecls[Dep.Name].push_back(Dep);
                    if (!Dep.VersionReq.empty())
                    {
                        auto Parsed = VersionRequirement::parse(Dep.VersionReq);
                        INK_RETURN_UNEXPECTED_IF(!Parsed, core::makeDiagnostic<core::DiagnosticKind::WorkspaceManifestParseFailed>({}, Dep.DeclaringManifest, Parsed.error()));
                        InitialState.Constraints[Dep.Name].push_back(*Parsed);
                    }
                }
                InitialState.Resolved.emplace(RootName, std::move(St));
            }

            // Verify CLI ExtraFeatures exist on at least one selected root.
            if (!NormExtraFeats.empty())
            {
                for (const std::string& ReqFeat : NormExtraFeats)
                {
                    bool FoundAny = false;
                    for (const std::string& RootName : In.SelectedMemberNames)
                    {
                        if (In.MemberByName.at(RootName).Features.contains(ReqFeat))
                        {
                            FoundAny = true;
                            break;
                        }
                    }
                    if (!FoundAny)
                    {
                        const std::string PkgLabel = In.SelectedMemberNames.empty() ? std::string("<workspace>") : In.SelectedMemberNames.front();
                        return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::WorkspaceUnknownFeatureOrProfile>({}, ReqFeat, PkgLabel));
                    }
                }
            }

            // Compute whether any incoming edge requests feature re-selection for a prebuilt package,
            // plus the exact set of requested features and default-features flag for any package.
            const auto ComputeFeatureRequestsFor = [&](const SolverState& State, std::string_view PkgName, std::unordered_set<std::string>& OutNamed, bool& OutDefault, bool& OutAnySelectionRequest) -> std::expected<void, core::Diagnostic>
            {
                OutNamed.clear();
                OutDefault = false;
                OutAnySelectionRequest = false;

                // Evaluate already-resolved consumer packages' local features to discover `dep_pkg/feat` activations.
                std::unordered_map<std::string, std::unordered_set<std::string>> NamedByPkg;
                std::unordered_map<std::string, bool> DefaultByPkg;
                std::unordered_map<std::string, bool> ExplicitSelByPkg;

                for (const std::string& RootName : In.SelectedMemberNames)
                {
                    const auto& Manifest = In.MemberByName.at(RootName);
                    if (!In.Options.NoDefaultFeatures)
                    {
                        DefaultByPkg[RootName] = true;
                    }
                    if (In.Options.AllFeatures)
                    {
                        for (const auto& [FName, Targets] : Manifest.Features)
                        {
                            (void)Targets;
                            if (FName != "default")
                            {
                                NamedByPkg[RootName].insert(FName);
                            }
                        }
                    }
                    for (const std::string& F : NormExtraFeats)
                    {
                        if (Manifest.Features.contains(F))
                        {
                            NamedByPkg[RootName].insert(F);
                        }
                    }
                }

                for (const auto& [ConsumerName, ConsumerState] : State.Resolved)
                {
                    for (const auto& Edge : ConsumerState.ActiveDeps)
                    {
                        if (!Edge.Features.empty())
                        {
                            ExplicitSelByPkg[Edge.Name] = true;
                            for (const auto& F : Edge.Features)
                            {
                                NamedByPkg[Edge.Name].insert(F);
                            }
                            if (!Edge.DefaultFeatures.has_value() || *Edge.DefaultFeatures)
                            {
                                DefaultByPkg[Edge.Name] = true;
                            }
                        }
                        if (Edge.DefaultFeatures.has_value())
                        {
                            ExplicitSelByPkg[Edge.Name] = true;
                            if (*Edge.DefaultFeatures)
                            {
                                DefaultByPkg[Edge.Name] = true;
                            }
                        }
                        else if (Edge.Features.empty())
                        {
                            // For source packages, omitted default-features requests default.
                            // For prebuilt packages, omitted default-features with no named features does NOT trigger re-selection.
                            const auto TargetIt = State.Resolved.find(Edge.Name);
                            const bool IsPrebuiltTarget = (Edge.Origin == PackageOriginKind::PrebuiltMetadata || Edge.Origin == PackageOriginKind::PrebuiltIndex || Edge.Origin == PackageOriginKind::Sysroot || (TargetIt != State.Resolved.end() && TargetIt->second.PrebuiltInkMetaPath.has_value()));
                            if (!IsPrebuiltTarget)
                            {
                                DefaultByPkg[Edge.Name] = true;
                            }
                        }
                    }
                }

                // Propagate `dep_pkg/feat` fixpoint across currently resolved packages.
                bool Changed = true;
                while (Changed)
                {
                    Changed = false;
                    for (const auto& [PName, PState] : State.Resolved)
                    {
                        if (PState.Manifest.Features.empty())
                        {
                            continue;
                        }
                        std::vector<std::pair<std::string, std::string>> CrossActivations;
                        const auto& ReqSet = NamedByPkg[PName];
                        const bool ReqDef = DefaultByPkg[PName];
                        auto Eval = evaluateFeaturesForPackage(PName, PState.Manifest.Features, ReqSet, ReqDef, &CrossActivations);
                        if (!Eval)
                        {
                            return std::unexpected(std::move(Eval.error()));
                        }
                        for (const auto& [TargetDep, TargetFeat] : CrossActivations)
                        {
                            if (!ExplicitSelByPkg[TargetDep])
                            {
                                ExplicitSelByPkg[TargetDep] = true;
                                Changed = true;
                            }
                            if (NamedByPkg[TargetDep].insert(TargetFeat).second)
                            {
                                Changed = true;
                            }
                            // If the edge from PName to TargetDep had omitted default-features, a transitive named request along that edge also requests default.
                            for (const auto& Edge : PState.ActiveDeps)
                            {
                                if (Edge.Name == TargetDep && !Edge.DefaultFeatures.has_value() && !DefaultByPkg[TargetDep])
                                {
                                    DefaultByPkg[TargetDep] = true;
                                    Changed = true;
                                }
                            }
                        }
                    }
                }

                OutNamed = std::move(NamedByPkg[std::string(PkgName)]);
                OutDefault = DefaultByPkg[std::string(PkgName)];
                OutAnySelectionRequest = ExplicitSelByPkg[std::string(PkgName)];
                return {};
            };

            auto MatchesAllConstraints = [](const SolverState& State, std::string_view PkgName, const core::Version& Ver) -> bool
            {
                const auto It = State.Constraints.find(std::string(PkgName));
                if (It == State.Constraints.end())
                {
                    return true;
                }
                for (const auto& Req : It->second)
                {
                    if (!Req.matches(Ver))
                    {
                        return false;
                    }
                }
                return true;
            };

            auto CheckAlreadyResolved = [&](const SolverState& State) -> std::expected<void, core::Diagnostic>
            {
                for (const auto& [PkgName, Res] : State.Resolved)
                {
                    if (!MatchesAllConstraints(State, PkgName, Res.Version))
                    {
                        return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::WorkspaceDependencyResolutionFailed>({}, PkgName, "version " + Res.Version.toString() + " does not satisfy all constraints"));
                    }
                    if (const auto UIt = State.RequiredUuidByPkg.find(PkgName); UIt != State.RequiredUuidByPkg.end())
                    {
                        if (!Res.PrebuiltBuildUuid.has_value() || *Res.PrebuiltBuildUuid != UIt->second)
                        {
                            return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::WorkspaceDependencyResolutionFailed>({}, PkgName, "conflicting required build generation for '" + PkgName + "'"));
                        }
                    }
                }
                return {};
            };

            // Backtracking solver function.
            std::optional<core::Diagnostic> HardFailure;

            const auto Solve = [&](const auto& Self, SolverState State) -> std::expected<SolverState, core::Diagnostic>
            {
                // Find next undecided dependency in canonical UTF-8 package name order.
                std::optional<std::string> NextPkg;
                for (const auto& [DepName, Decls] : State.IncomingDecls)
                {
                    (void)Decls;
                    if (!State.Resolved.contains(DepName))
                    {
                        NextPkg = DepName;
                        break;
                    }
                }
                if (!NextPkg.has_value())
                {
                    INK_TRY(CheckAlreadyResolved(State));
                    return State;
                }

                const std::string PkgName = *NextPkg;
                const auto& Decls = State.IncomingDecls.at(PkgName);
                INK_RETURN_UNEXPECTED_IF(Decls.empty(), core::makeDiagnostic<core::DiagnosticKind::WorkspaceDependencyResolutionFailed>({}, PkgName, "internal: empty incoming declarations"));

                // Verify consistent source origin across all edges naming PkgName (INK-W0006 on conflict).
                const DependencyDecl& Primary = Decls.front();
                const std::string PrimaryOriginId = canonicalOriginIdentity(Primary);
                std::optional<std::string> MergedResourceRoot = Primary.ExplicitResourceRoot;
                for (std::size_t I = 1U; I < Decls.size(); ++I)
                {
                    const std::string OtherId = canonicalOriginIdentity(Decls[I]);
                    if (OtherId != PrimaryOriginId)
                    {
                        return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::WorkspaceDuplicatePackageName>({}, PkgName, "conflicting dependency origins '" + PrimaryOriginId + "' and '" + OtherId + "'"));
                    }
                    if (Decls[I].ExplicitResourceRoot.has_value())
                    {
                        if (MergedResourceRoot.has_value() && *MergedResourceRoot != *Decls[I].ExplicitResourceRoot)
                        {
                            return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::WorkspaceDuplicatePackageName>({}, PkgName, "conflicting resource-root paths for '" + PkgName + "'"));
                        }
                        MergedResourceRoot = Decls[I].ExplicitResourceRoot;
                    }
                }

                const LockedPackageEntry* Locked = findLockedEntry(In.ExistingLock, In.Scope, PkgName);
                const bool ForceUpdate = In.Options.ForceUpdateAll || std::ranges::contains(In.Options.ForceUpdatePackages, PkgName);

                // ---- Case 1: Sysroot standard library package ----
                if (Primary.Origin == PackageOriginKind::Sysroot)
                {
                    if (!In.Sysroot.has_value() || !In.Sysroot->Exists)
                    {
                        return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverSysrootNotFound>({}, PkgName, "sysroot not found while resolving standard library dependency '" + PkgName + "'"));
                    }
                    std::optional<fs::path> FoundMeta;
                    for (const auto& [StdName, MetaPath] : In.Sysroot->StdPackages)
                    {
                        if (StdName == PkgName)
                        {
                            FoundMeta = MetaPath;
                            break;
                        }
                    }
                    if (!FoundMeta.has_value())
                    {
                        return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverSysrootNotFound>({}, utf8Path(In.Sysroot->TargetLibDir / "meta" / (PkgName + ".inkmeta")), "required standard library package '" + PkgName + "' not found in target sysroot"));
                    }
                    const std::string MetaPathUtf8 = utf8Path(*FoundMeta);
                    INK_TRY_ASSIGN(const auto Lite, inspectInkMetaHeader(MetaPathUtf8, PkgName));
                    if (!manifestTargetMatches(Lite, In.EffectiveTarget.Target))
                    {
                        return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::InkMetaIncompatibleDependency>({}, PkgName, "sysroot package '" + PkgName + "' target does not match active target"));
                    }
                    INK_TRY_ASSIGN(const auto FileSha, LockfileManager::computeFileSha256(MetaPathUtf8));

                    ResolvedDepState St;
                    St.Name = PkgName;
                    St.Origin = PackageOriginKind::Sysroot;
                    St.SourceLocator = PkgName;
                    St.Version = core::Version::parse(Lite.PackageSemVer).value_or(core::Version(0U, 0U, 1U));
                    St.Manifest.Name = PkgName;
                    St.Manifest.Version = St.Version;
                    St.Manifest.RootDir = utf8Path(FoundMeta->parent_path());
                    St.Manifest.ComptimeFileRequest = {Lite.AllowComptimeAbsIo, Lite.AllowComptimeOutsideIo};
                    St.PrebuiltInkMetaPath = MetaPathUtf8;
                    St.PrebuiltBuildUuid = Lite.BuildUuid;
                    St.PrebuiltContentSha256 = FileSha;
                    St.PrebuiltArtifactLocator = LockfileManager::formatRelativeLocator(MetaPathUtf8, utf8Path(In.Sysroot->TargetLibDir));
                    St.PrebuiltEffectiveFeatures = Lite.EffectiveFeatures;
                    St.PrebuiltSelectedWithoutRequest = true;
                    St.ExplicitResourceRoot = MergedResourceRoot;

                    for (const auto& Art : Lite.Artifacts)
                    {
                        St.PrebuiltCompanionPaths.push_back(utf8Path(FoundMeta->parent_path() / fromUtf8Path(Art.RelativePath)));
                    }
                    for (const auto& SubDep : Lite.Dependencies)
                    {
                        St.PrebuiltRequiredDepBuilds.emplace_back(SubDep.PackageName, SubDep.BuildUuid);
                        if (SubDep.PackageName == core::BuiltinModulePath || SubDep.PackageName == core::CoreModulePath)
                        {
                            continue;
                        }
                        if (isValidStdPackageName(SubDep.PackageName))
                        {
                            DependencyDecl SubDecl;
                            SubDecl.Name = SubDep.PackageName;
                            SubDecl.Origin = PackageOriginKind::Sysroot;
                            SubDecl.DeclaringManifest = MetaPathUtf8;
                            St.ActiveDeps.push_back(SubDecl);
                            State.IncomingDecls[SubDecl.Name].push_back(SubDecl);
                            if (const auto UIt = State.RequiredUuidByPkg.find(SubDep.PackageName); UIt != State.RequiredUuidByPkg.end() && UIt->second != SubDep.BuildUuid)
                            {
                                return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::InkMetaIncompatibleDependency>({}, PkgName, "conflicting sysroot dependency build UUID for '" + SubDep.PackageName + "'"));
                            }
                            State.RequiredUuidByPkg[SubDep.PackageName] = SubDep.BuildUuid;
                        }
                    }
                    if (const auto UIt = State.RequiredUuidByPkg.find(PkgName); UIt != State.RequiredUuidByPkg.end() && UIt->second != Lite.BuildUuid)
                    {
                        return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::InkMetaIncompatibleDependency>({}, PkgName, "sysroot package '" + PkgName + "' build UUID does not match required generation"));
                    }
                    State.Resolved.emplace(PkgName, std::move(St));
                    return Self(Self, std::move(State));
                }

                // ---- Case 2: Local path package ----
                if (Primary.Origin == PackageOriginKind::LocalPath)
                {
                    const std::string DepDir = Primary.LocalPath.value_or("");
                    const std::string DepManifestPath = utf8Path(fromUtf8Path(DepDir) / "ink.toml");
                    std::error_code Ec;
                    if (!fs::is_regular_file(fromUtf8Path(DepManifestPath), Ec) || Ec)
                    {
                        return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::WorkspaceDependencyResolutionFailed>({}, PkgName, "local path dependency manifest not found at '" + DepManifestPath + "'"));
                    }
                    PackageManifestSpec DepSpec;
                    if (const auto MIt = In.MemberByName.find(PkgName); MIt != In.MemberByName.end() && utf8Path(fromUtf8Path(MIt->second.RootDir)) == utf8Path(fromUtf8Path(DepDir)))
                    {
                        DepSpec = MIt->second;
                    }
                    else
                    {
                        // Check if this manifest belongs to the workspace root's members.
                        const std::string RelToWs = LockfileManager::formatRelativeLocator(DepDir, In.RootSpec.WorkspaceRootDir);
                        const bool IsWsMember = std::ranges::contains(In.RootSpec.MemberRelativeDirs, RelToWs);
                        INK_TRY_ASSIGN(DepSpec, ManifestLoader::loadPackageManifest(DepManifestPath, IsWsMember ? &In.RootSpec : nullptr));
                        INK_TRY_ASSIGN(const auto ManHash, LockfileManager::computeFileSha256(DepSpec.ManifestPath));
                        In.ManifestRevisions[DepSpec.ManifestPath] = ManHash;
                    }
                    if (DepSpec.Name != PkgName)
                    {
                        return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::WorkspaceDuplicatePackageName>({}, PkgName, "path dependency at '" + DepDir + "' declares package name '" + DepSpec.Name + "'"));
                    }
                    if (!supportsLanguageVersion(DepSpec.RequiredInkVersion, In.SupportedLangVersions))
                    {
                        return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::WorkspaceDependencyResolutionFailed>({}, PkgName, "dependency '" + PkgName + "' requires ink-version >= " + DepSpec.RequiredInkVersion->toString() + ", supported versions: " + formatVersionList(In.SupportedLangVersions)));
                    }
                    if (!MatchesAllConstraints(State, PkgName, DepSpec.Version))
                    {
                        return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::WorkspaceDependencyResolutionFailed>({}, PkgName, "local path dependency '" + PkgName + "' version " + DepSpec.Version.toString() + " does not satisfy version constraint"));
                    }
                    if (const auto UIt = State.RequiredUuidByPkg.find(PkgName); UIt != State.RequiredUuidByPkg.end())
                    {
                        return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::WorkspaceDependencyResolutionFailed>({}, PkgName, "prebuilt dependency requires a specific prebuilt generation of '" + PkgName + "', but path source was given"));
                    }

                    ResolvedDepState St;
                    St.Name = PkgName;
                    St.Origin = PackageOriginKind::LocalPath;
                    St.SourceLocator = LockfileManager::formatRelativeLocator(DepSpec.RootDir, In.RootSpec.WorkspaceRootDir);
                    St.Version = DepSpec.Version;
                    St.Manifest = DepSpec;
                    St.ActiveDeps = DepSpec.Dependencies;
                    St.ExplicitResourceRoot = MergedResourceRoot;
                    for (const auto& Sub : St.ActiveDeps)
                    {
                        State.IncomingDecls[Sub.Name].push_back(Sub);
                        if (!Sub.VersionReq.empty())
                        {
                            auto Parsed = VersionRequirement::parse(Sub.VersionReq);
                            INK_RETURN_UNEXPECTED_IF(!Parsed, core::makeDiagnostic<core::DiagnosticKind::WorkspaceManifestParseFailed>({}, Sub.DeclaringManifest, Parsed.error()));
                            State.Constraints[Sub.Name].push_back(*Parsed);
                        }
                    }
                    State.Resolved.emplace(PkgName, std::move(St));
                    return Self(Self, std::move(State));
                }

                // ---- Case 3: Fixed prebuilt .inkmeta ----
                if (Primary.Origin == PackageOriginKind::PrebuiltMetadata)
                {
                    const std::string MetaPath = Primary.PrebuiltInkMetaPath.value_or("");
                    INK_TRY_ASSIGN(const auto Lite, inspectInkMetaHeader(MetaPath, PkgName));
                    const auto Ver = core::Version::parse(Lite.PackageSemVer);
                    INK_RETURN_UNEXPECTED_IF(!Ver.has_value(), core::makeDiagnostic<core::DiagnosticKind::InkMetaInvalidRecordPayload>({}, PkgName, "invalid PackageSemVer in '" + MetaPath + "'"));
                    if (!MatchesAllConstraints(State, PkgName, *Ver))
                    {
                        return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::InkMetaIncompatibleDependency>({}, PkgName, "fixed prebuilt '" + MetaPath + "' version " + Ver->toString() + " does not satisfy version constraint"));
                    }
                    if (!manifestTargetMatches(Lite, In.EffectiveTarget.Target))
                    {
                        return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::InkMetaIncompatibleDependency>({}, PkgName, "fixed prebuilt '" + MetaPath + "' target layout/ABI does not match active target"));
                    }
                    if (const auto UIt = State.RequiredUuidByPkg.find(PkgName); UIt != State.RequiredUuidByPkg.end() && UIt->second != Lite.BuildUuid)
                    {
                        return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::InkMetaIncompatibleDependency>({}, PkgName, "fixed prebuilt '" + MetaPath + "' build UUID does not match required dependency generation"));
                    }

                    // Check feature selection against the fixed manifest's EffectiveFeatures.
                    std::unordered_set<std::string> ReqNamed;
                    bool ReqDefault = false;
                    bool AnySelReq = false;
                    INK_TRY(ComputeFeatureRequestsFor(State, PkgName, ReqNamed, ReqDefault, AnySelReq));
                    if (AnySelReq)
                    {
                        std::unordered_map<std::string, bool> LiteFeats(Lite.EffectiveFeatures.begin(), Lite.EffectiveFeatures.end());
                        // Fixed .inkmeta has no separate [features] graph: validate requested named features are enabled,
                        // and if default-features = false with no named features, require all features in EffectiveFeatures to be false.
                        for (const std::string& F : ReqNamed)
                        {
                            const auto FIt = LiteFeats.find(F);
                            if (FIt == LiteFeats.end() || !FIt->second)
                            {
                                return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::InkMetaIncompatibleDependency>({}, PkgName, "fixed prebuilt '" + MetaPath + "' does not enable requested feature '" + F + "'"));
                            }
                        }
                        if (!ReqDefault && ReqNamed.empty())
                        {
                            for (const auto& [FName, Enabled] : Lite.EffectiveFeatures)
                            {
                                if (Enabled)
                                {
                                    return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::InkMetaIncompatibleDependency>({}, PkgName, "fixed prebuilt '" + MetaPath + "' enables feature '" + FName + "', contradicting default-features = false"));
                                }
                            }
                        }
                        else if (ReqDefault && ReqNamed.empty())
                        {
                            // Explicit default-features = true without feature declaration table cannot verify default set if empty/missing;
                            // if EffectiveFeatures has entries, accept as matching default unless contradicted.
                        }
                    }

                    INK_TRY_ASSIGN(const auto FileSha, LockfileManager::computeFileSha256(MetaPath));

                    ResolvedDepState St;
                    St.Name = PkgName;
                    St.Origin = PackageOriginKind::PrebuiltMetadata;
                    St.SourceLocator = LockfileManager::formatRelativeLocator(MetaPath, In.RootSpec.WorkspaceRootDir);
                    St.Version = *Ver;
                    St.Manifest.Name = PkgName;
                    St.Manifest.Version = *Ver;
                    St.Manifest.RootDir = utf8Path(fromUtf8Path(MetaPath).parent_path());
                    St.Manifest.ComptimeFileRequest = {Lite.AllowComptimeAbsIo, Lite.AllowComptimeOutsideIo};
                    St.PrebuiltInkMetaPath = MetaPath;
                    St.PrebuiltBuildUuid = Lite.BuildUuid;
                    St.PrebuiltContentSha256 = FileSha;
                    St.PrebuiltArtifactLocator = St.SourceLocator;
                    St.PrebuiltEffectiveFeatures = Lite.EffectiveFeatures;
                    St.PrebuiltSelectedWithoutRequest = !AnySelReq;
                    St.ExplicitResourceRoot = MergedResourceRoot;

                    const fs::path MetaParent = fromUtf8Path(MetaPath).parent_path();
                    for (const auto& Art : Lite.Artifacts)
                    {
                        St.PrebuiltCompanionPaths.push_back(utf8Path(MetaParent / fromUtf8Path(Art.RelativePath)));
                    }
                    for (const auto& SubDep : Lite.Dependencies)
                    {
                        St.PrebuiltRequiredDepBuilds.emplace_back(SubDep.PackageName, SubDep.BuildUuid);
                        if (SubDep.PackageName == core::BuiltinModulePath || SubDep.PackageName == core::CoreModulePath)
                        {
                            continue;
                        }
                        if (const auto UIt = State.RequiredUuidByPkg.find(SubDep.PackageName); UIt != State.RequiredUuidByPkg.end() && UIt->second != SubDep.BuildUuid)
                        {
                            return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::InkMetaIncompatibleDependency>({}, PkgName, "conflicting required build UUID for transitive dependency '" + SubDep.PackageName + "'"));
                        }
                        State.RequiredUuidByPkg[SubDep.PackageName] = SubDep.BuildUuid;
                        if (isValidStdPackageName(SubDep.PackageName))
                        {
                            DependencyDecl SubDecl;
                            SubDecl.Name = SubDep.PackageName;
                            SubDecl.Origin = PackageOriginKind::Sysroot;
                            SubDecl.DeclaringManifest = MetaPath;
                            St.ActiveDeps.push_back(SubDecl);
                            State.IncomingDecls[SubDecl.Name].push_back(SubDecl);
                        }
                        else if (!State.IncomingDecls.contains(SubDep.PackageName))
                        {
                            // Look for sibling <Dep>.inkmeta in same directory as fixed prebuilt.
                            const fs::path SiblingMeta = MetaParent / (SubDep.PackageName + ".inkmeta");
                            std::error_code SibEc;
                            if (fs::is_regular_file(SiblingMeta, SibEc) && !SibEc)
                            {
                                DependencyDecl SubDecl;
                                SubDecl.Name = SubDep.PackageName;
                                SubDecl.Origin = PackageOriginKind::PrebuiltMetadata;
                                SubDecl.PrebuiltInkMetaPath = utf8Path(SiblingMeta);
                                SubDecl.DeclaringManifest = MetaPath;
                                St.ActiveDeps.push_back(SubDecl);
                                State.IncomingDecls[SubDecl.Name].push_back(SubDecl);
                            }
                        }
                    }

                    State.Resolved.emplace(PkgName, std::move(St));
                    return Self(Self, std::move(State));
                }

                // ---- Case 4: PrebuiltIndex or RegistryPackage (joint backtracking solver!) ----
                if (Primary.Origin == PackageOriginKind::PrebuiltIndex || Primary.Origin == PackageOriginKind::RegistryPackage)
                {
                    std::string IndexLocation;
                    if (Primary.Origin == PackageOriginKind::PrebuiltIndex)
                    {
                        IndexLocation = Primary.PrebuiltIndexLocation.value_or("");
                    }
                    else
                    {
                        // Check vendor directory first if configured.
                        if (In.Options.VendorDir.has_value())
                        {
                            const fs::path VendoredPkg = fromUtf8Path(*In.Options.VendorDir) / PkgName;
                            const fs::path VendoredToml = VendoredPkg / "ink.toml";
                            std::error_code VEc;
                            if (fs::is_regular_file(VendoredToml, VEc) && !VEc)
                            {
                                INK_TRY_ASSIGN(auto DepSpec, ManifestLoader::loadPackageManifest(utf8Path(VendoredToml), nullptr));
                                if (!supportsLanguageVersion(DepSpec.RequiredInkVersion, In.SupportedLangVersions))
                                {
                                    return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::WorkspaceDependencyResolutionFailed>({}, PkgName, "vendored dependency requires ink-version >= " + DepSpec.RequiredInkVersion->toString()));
                                }
                                if (!MatchesAllConstraints(State, PkgName, DepSpec.Version))
                                {
                                    return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::WorkspaceDependencyResolutionFailed>({}, PkgName, "vendored dependency version " + DepSpec.Version.toString() + " does not satisfy constraint"));
                                }
                                ResolvedDepState St;
                                St.Name = PkgName;
                                St.Origin = PackageOriginKind::LocalPath;
                                St.SourceLocator = LockfileManager::formatRelativeLocator(DepSpec.RootDir, In.RootSpec.WorkspaceRootDir);
                                St.Version = DepSpec.Version;
                                St.Manifest = DepSpec;
                                St.ActiveDeps = DepSpec.Dependencies;
                                for (const auto& Sub : St.ActiveDeps)
                                {
                                    State.IncomingDecls[Sub.Name].push_back(Sub);
                                    if (!Sub.VersionReq.empty())
                                    {
                                        auto Parsed = VersionRequirement::parse(Sub.VersionReq);
                                        INK_RETURN_UNEXPECTED_IF(!Parsed, core::makeDiagnostic<core::DiagnosticKind::WorkspaceManifestParseFailed>({}, Sub.DeclaringManifest, Parsed.error()));
                                        State.Constraints[Sub.Name].push_back(*Parsed);
                                    }
                                }
                                State.Resolved.emplace(PkgName, std::move(St));
                                return Self(Self, std::move(State));
                            }
                        }
                        INK_TRY_ASSIGN(IndexLocation, ResolveRegistryIndexUrl(Primary));
                    }

                    // Offline/locked fast path from lockfile if remote index cannot be contacted.
                    const bool IsRemoteIndex = isHttpUrl(IndexLocation);
                    if (IsRemoteIndex && (In.Options.Offline || In.Options.Frozen))
                    {
                        if (Locked == nullptr)
                        {
                            return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::WorkspaceDependencyResolutionFailed>({}, PkgName, "offline mode: no locked entry for '" + PkgName + "'"));
                        }
                        if (!MatchesAllConstraints(State, PkgName, Locked->Version))
                        {
                            return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::WorkspaceLockfileMismatch>({}, utf8Path(fromUtf8Path(In.RootSpec.WorkspaceRootDir) / "ink.lock"), "locked version " + Locked->Version.toString() + " of '" + PkgName + "' does not satisfy manifest constraint"));
                        }
                        std::unordered_set<std::string> ReqNamed;
                        bool ReqDefault = false;
                        bool AnySelReq = false;
                        INK_TRY(ComputeFeatureRequestsFor(State, PkgName, ReqNamed, ReqDefault, AnySelReq));

                        const LockedVariant* ChosenVar = nullptr;
                        for (const auto& LV : Locked->Variants)
                        {
                            if (LV.TargetKey != TargetKey)
                            {
                                continue;
                            }
                            if (!AnySelReq)
                            {
                                if (LV.SelectedWithoutRequest)
                                {
                                    ChosenVar = &LV;
                                    break;
                                }
                            }
                            else
                            {
                                bool AllMatch = true;
                                for (const auto& F : ReqNamed)
                                {
                                    const auto FIt = std::ranges::find(LV.EffectiveFeatures, F, &std::pair<std::string, bool>::first);
                                    if (FIt == LV.EffectiveFeatures.end() || !FIt->second)
                                    {
                                        AllMatch = false;
                                        break;
                                    }
                                }
                                if (!ReqDefault && ReqNamed.empty())
                                {
                                    for (const auto& [FN, En] : LV.EffectiveFeatures)
                                    {
                                        if (En)
                                        {
                                            AllMatch = false;
                                            break;
                                        }
                                    }
                                }
                                if (AllMatch)
                                {
                                    ChosenVar = &LV;
                                    break;
                                }
                            }
                        }
                        if (ChosenVar == nullptr)
                        {
                            return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::WorkspaceLockfileMismatch>({}, utf8Path(fromUtf8Path(In.RootSpec.WorkspaceRootDir) / "ink.lock"), "locked package '" + PkgName + "' has no matching variant for current target/features"));
                        }
                        const std::string MetaPath = isHttpUrl(ChosenVar->ArtifactLocator) ? "" : utf8Path(fromUtf8Path(In.RootSpec.WorkspaceRootDir) / fromUtf8Path(ChosenVar->ArtifactLocator));
                        std::string CachedMeta;
                        if (isHttpUrl(ChosenVar->ArtifactLocator))
                        {
                            INK_TRY_ASSIGN(CachedMeta, materializeArtifactToCache(PkgName, ChosenVar->ArtifactLocator, ChosenVar->ContentSha256, PkgName + ".inkmeta", In.Options, In.RootSpec.WorkspaceRootDir));
                        }
                        else
                        {
                            std::error_code ExistsEc;
                            if (!fs::is_regular_file(fromUtf8Path(MetaPath), ExistsEc) || ExistsEc)
                            {
                                return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::WorkspaceDependencyResolutionFailed>({}, PkgName, "offline mode: missing cached prebuilt file '" + MetaPath + "'"));
                            }
                            INK_TRY_ASSIGN(CachedMeta, materializeArtifactToCache(PkgName, MetaPath, ChosenVar->ContentSha256, PkgName + ".inkmeta", In.Options, In.RootSpec.WorkspaceRootDir));
                        }
                        INK_TRY_ASSIGN(const auto Lite, inspectInkMetaHeader(CachedMeta, PkgName));
                        if (Lite.BuildUuid != ChosenVar->BuildUuid)
                        {
                            return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::WorkspaceLockfileMismatch>({}, utf8Path(fromUtf8Path(In.RootSpec.WorkspaceRootDir) / "ink.lock"), "locked build UUID mismatch for '" + PkgName + "'"));
                        }
                        ResolvedDepState St;
                        St.Name = PkgName;
                        St.Origin = Primary.Origin;
                        St.SourceLocator = Locked->SourceLocator;
                        St.Version = Locked->Version;
                        St.Manifest.Name = PkgName;
                        St.Manifest.Version = Locked->Version;
                        St.Manifest.RootDir = utf8Path(fromUtf8Path(CachedMeta).parent_path());
                        St.Manifest.ComptimeFileRequest = {Lite.AllowComptimeAbsIo, Lite.AllowComptimeOutsideIo};
                        St.PrebuiltInkMetaPath = CachedMeta;
                        St.PrebuiltBuildUuid = Lite.BuildUuid;
                        St.PrebuiltContentSha256 = ChosenVar->ContentSha256;
                        St.PrebuiltArtifactLocator = ChosenVar->ArtifactLocator;
                        St.PrebuiltRequiredDepBuilds = ChosenVar->RequiredDependencyBuilds;
                        St.PrebuiltEffectiveFeatures = Lite.EffectiveFeatures;
                        St.PrebuiltSelectedWithoutRequest = !AnySelReq;
                        St.ExplicitResourceRoot = MergedResourceRoot;
                        for (const auto& [DName, DUuid] : ChosenVar->RequiredDependencyBuilds)
                        {
                            State.RequiredUuidByPkg[DName] = DUuid;
                        }
                        State.Resolved.emplace(PkgName, std::move(St));
                        return Self(Self, std::move(State));
                    }

                    INK_TRY_ASSIGN(const auto* Candidates, GetIndexCandidates(PkgName, IndexLocation));
                    std::vector<const IndexVersionManifest*> Ordered;
                    Ordered.reserve(Candidates->size());
                    // If locked and not force-updating, prioritize locked version first (and in --locked mode ONLY allow locked version).
                    if (Locked != nullptr && !ForceUpdate)
                    {
                        for (const auto& Cand : *Candidates)
                        {
                            if (Cand.Version == Locked->Version)
                            {
                                Ordered.push_back(&Cand);
                            }
                        }
                        if (StrictlyLocked)
                        {
                            if (Ordered.empty())
                            {
                                return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::WorkspaceLockfileMismatch>({}, utf8Path(fromUtf8Path(In.RootSpec.WorkspaceRootDir) / "ink.lock"), "locked version " + Locked->Version.toString() + " of '" + PkgName + "' not found in index"));
                            }
                        }
                        else
                        {
                            for (const auto& Cand : *Candidates)
                            {
                                if (Cand.Version != Locked->Version)
                                {
                                    Ordered.push_back(&Cand);
                                }
                            }
                        }
                    }
                    else
                    {
                        if (StrictlyLocked)
                        {
                            return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::WorkspaceLockfileMismatch>({}, utf8Path(fromUtf8Path(In.RootSpec.WorkspaceRootDir) / "ink.lock"), "missing lockfile entry for '" + PkgName + "' in --locked mode"));
                        }
                        for (const auto& Cand : *Candidates)
                        {
                            Ordered.push_back(&Cand);
                        }
                    }

                    std::unordered_set<std::string> ReqNamed;
                    bool ReqDefault = false;
                    bool AnySelReq = false;
                    INK_TRY(ComputeFeatureRequestsFor(State, PkgName, ReqNamed, ReqDefault, AnySelReq));

                    std::optional<core::Diagnostic> LastErr;
                    for (const IndexVersionManifest* Cand : Ordered)
                    {
                        if (!MatchesAllConstraints(State, PkgName, Cand->Version))
                        {
                            LastErr = core::makeDiagnostic<core::DiagnosticKind::WorkspaceDependencyResolutionFailed>({}, PkgName, "candidate version " + Cand->Version.toString() + " does not satisfy version constraint");
                            continue;
                        }
                        if (!supportsLanguageVersion(Cand->RequiredInkVersion, In.SupportedLangVersions))
                        {
                            LastErr = core::makeDiagnostic<core::DiagnosticKind::WorkspaceDependencyResolutionFailed>({}, PkgName, "candidate version " + Cand->Version.toString() + " requires ink-version >= " + Cand->RequiredInkVersion->toString() + ", supported: " + formatVersionList(In.SupportedLangVersions));
                            continue;
                        }

                        // Prebuilt variants available?
                        if (!Cand->Variants.empty() || Primary.Origin == PackageOriginKind::PrebuiltIndex)
                        {
                            std::vector<const IndexVariantRecord*> MatchingVariants;
                            if (!AnySelReq)
                            {
                                // Check if lock has SelectedWithoutRequest for this target.
                                std::optional<std::vector<std::pair<std::string, bool>>> LockedFeatures;
                                std::optional<std::array<std::uint8_t, 16>> LockedUuid;
                                if (Locked != nullptr && Locked->Version == Cand->Version)
                                {
                                    for (const auto& LV : Locked->Variants)
                                    {
                                        if (LV.TargetKey == TargetKey && LV.SelectedWithoutRequest)
                                        {
                                            LockedFeatures = LV.EffectiveFeatures;
                                            LockedUuid = LV.BuildUuid;
                                            break;
                                        }
                                    }
                                }

                                for (const auto& V : Cand->Variants)
                                {
                                    if (!V.TargetKey.empty() && V.TargetKey != TargetKey)
                                    {
                                        continue;
                                    }
                                    if (LockedUuid.has_value() && V.BuildUuid.has_value() && *V.BuildUuid == *LockedUuid)
                                    {
                                        MatchingVariants.clear();
                                        MatchingVariants.push_back(&V);
                                        break;
                                    }
                                    if (V.IsDefault)
                                    {
                                        MatchingVariants.push_back(&V);
                                    }
                                }
                                if (MatchingVariants.empty())
                                {
                                    // If only one variant exists for this target and none marked is_default, accept if unique.
                                    for (const auto& V : Cand->Variants)
                                    {
                                        if (V.TargetKey.empty() || V.TargetKey == TargetKey)
                                        {
                                            MatchingVariants.push_back(&V);
                                        }
                                    }
                                }
                                if (MatchingVariants.size() > 1U)
                                {
                                    return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::InkMetaIncompatibleDependency>({}, PkgName, "ambiguous default prebuilt variant for '" + PkgName + "' version " + Cand->Version.toString()));
                                }
                            }
                            else
                            {
                                // Explicit feature selection requested: MUST have feature declarations in manifest!
                                if (!Cand->HasFeatureDecls)
                                {
                                    return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::InkMetaIncompatibleDependency>({}, PkgName, "index manifest for '" + PkgName + "' version " + Cand->Version.toString() + " lacks feature declarations required for feature selection"));
                                }
                                std::vector<std::pair<std::string, std::string>> DepActs;
                                auto FrozenFeatsRes = evaluateFeaturesForPackage(PkgName, Cand->Features, ReqNamed, ReqDefault, &DepActs);
                                if (!FrozenFeatsRes)
                                {
                                    LastErr = std::move(FrozenFeatsRes.error());
                                    continue;
                                }
                                std::vector<std::pair<std::string, bool>> DesiredFeats(FrozenFeatsRes->begin(), FrozenFeatsRes->end());
                                std::ranges::sort(DesiredFeats, {}, &std::pair<std::string, bool>::first);

                                for (const auto& V : Cand->Variants)
                                {
                                    if (!V.TargetKey.empty() && V.TargetKey != TargetKey)
                                    {
                                        continue;
                                    }
                                    if (V.EffectiveFeatures == DesiredFeats)
                                    {
                                        MatchingVariants.push_back(&V);
                                    }
                                }
                                if (MatchingVariants.size() > 1U)
                                {
                                    return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::InkMetaIncompatibleDependency>({}, PkgName, "ambiguous prebuilt variants with identical effective features for '" + PkgName + "'"));
                                }
                            }

                            if (MatchingVariants.empty())
                            {
                                LastErr = core::makeDiagnostic<core::DiagnosticKind::InkMetaIncompatibleDependency>({}, PkgName, "no prebuilt variant matches target and features for '" + PkgName + "' version " + Cand->Version.toString());
                                continue;
                            }

                            const IndexVariantRecord* Chosen = MatchingVariants.front();
                            // Check required UUID constraint on PkgName before downloading/loading.
                            if (const auto UIt = State.RequiredUuidByPkg.find(PkgName); UIt != State.RequiredUuidByPkg.end() && Chosen->BuildUuid.has_value() && *Chosen->BuildUuid != UIt->second)
                            {
                                LastErr = core::makeDiagnostic<core::DiagnosticKind::WorkspaceDependencyResolutionFailed>({}, PkgName, "variant build UUID does not match required generation for '" + PkgName + "'");
                                continue;
                            }

                            // Check required_dependency_builds against already-resolved packages and existing UUID requirements.
                            bool DepGenConflict = false;
                            for (const auto& [DepName, ReqUuid] : Chosen->RequiredDependencyBuilds)
                            {
                                if (const auto UIt = State.RequiredUuidByPkg.find(DepName); UIt != State.RequiredUuidByPkg.end() && UIt->second != ReqUuid)
                                {
                                    DepGenConflict = true;
                                    break;
                                }
                                if (const auto RIt = State.Resolved.find(DepName); RIt != State.Resolved.end())
                                {
                                    if (!RIt->second.PrebuiltBuildUuid.has_value() || *RIt->second.PrebuiltBuildUuid != ReqUuid)
                                    {
                                        DepGenConflict = true;
                                        break;
                                    }
                                }
                            }
                            if (DepGenConflict)
                            {
                                LastErr = core::makeDiagnostic<core::DiagnosticKind::WorkspaceDependencyResolutionFailed>({}, PkgName, "candidate version " + Cand->Version.toString() + " requires conflicting dependency build generation");
                                continue;
                            }

                            // Materialize and verify the selected .inkmeta file! Note: corrupt/missing artifact is a hard error, NOT a backtrack!
                            INK_TRY_ASSIGN(const std::string MetaLocalPath, materializeArtifactToCache(PkgName, Chosen->MetaLocation, Chosen->ContentSha256, PkgName + ".inkmeta", In.Options, In.RootSpec.WorkspaceRootDir));
                            INK_TRY_ASSIGN(const auto Lite, inspectInkMetaHeader(MetaLocalPath, PkgName));
                            if (!manifestTargetMatches(Lite, In.EffectiveTarget.Target))
                            {
                                return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::InkMetaIncompatibleDependency>({}, PkgName, "prebuilt '" + MetaLocalPath + "' target layout/ABI does not match active target"));
                            }
                            if (Chosen->BuildUuid.has_value() && Lite.BuildUuid != *Chosen->BuildUuid)
                            {
                                return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::InkMetaIncompatibleDependency>({}, PkgName, "prebuilt '" + MetaLocalPath + "' build UUID does not match index record"));
                            }
                            if (const auto UIt = State.RequiredUuidByPkg.find(PkgName); UIt != State.RequiredUuidByPkg.end() && Lite.BuildUuid != UIt->second)
                            {
                                LastErr = core::makeDiagnostic<core::DiagnosticKind::WorkspaceDependencyResolutionFailed>({}, PkgName, "prebuilt build UUID does not match required dependency generation");
                                continue;
                            }
                            INK_TRY_ASSIGN(const auto ActualMetaSha, LockfileManager::computeFileSha256(MetaLocalPath));

                            // Materialize companion artifacts (e.g. .a / .lib / .obj) into the same directory as CachedMeta if remote!
                            std::vector<std::string> CompanionLocalPaths;
                            const fs::path MetaDir = fromUtf8Path(MetaLocalPath).parent_path();
                            for (std::size_t CI = 0U; CI < Lite.Artifacts.size(); ++CI)
                            {
                                const auto& ArtDesc = Lite.Artifacts[CI];
                                const fs::path ExpectedLocal = MetaDir / fromUtf8Path(ArtDesc.RelativePath);
                                std::error_code ExistEc;
                                if (fs::is_regular_file(ExpectedLocal, ExistEc) && !ExistEc)
                                {
                                    CompanionLocalPaths.push_back(utf8Path(ExpectedLocal));
                                }
                                else if (CI < Chosen->CompanionLocations.size())
                                {
                                    INK_TRY_ASSIGN(const std::string MatPath, materializeArtifactToCache(PkgName, Chosen->CompanionLocations[CI], ArtDesc.Sha256, ArtDesc.RelativePath, In.Options, In.RootSpec.WorkspaceRootDir));
                                    if (fromUtf8Path(MatPath) != ExpectedLocal)
                                    {
                                        std::error_code CopyEc;
                                        fs::create_directories(ExpectedLocal.parent_path(), CopyEc);
                                        fs::copy_file(fromUtf8Path(MatPath), ExpectedLocal, fs::copy_options::overwrite_existing, CopyEc);
                                    }
                                    CompanionLocalPaths.push_back(utf8Path(ExpectedLocal));
                                }
                                else if (!Chosen->ArtifactLocation.empty() && CI == 0U)
                                {
                                    INK_TRY_ASSIGN(const std::string MatPath, materializeArtifactToCache(PkgName, Chosen->ArtifactLocation, ArtDesc.Sha256, ArtDesc.RelativePath, In.Options, In.RootSpec.WorkspaceRootDir));
                                    if (fromUtf8Path(MatPath) != ExpectedLocal)
                                    {
                                        std::error_code CopyEc;
                                        fs::create_directories(ExpectedLocal.parent_path(), CopyEc);
                                        fs::copy_file(fromUtf8Path(MatPath), ExpectedLocal, fs::copy_options::overwrite_existing, CopyEc);
                                    }
                                    CompanionLocalPaths.push_back(utf8Path(ExpectedLocal));
                                }
                            }

                            SolverState NextState = State;
                            ResolvedDepState St;
                            St.Name = PkgName;
                            St.Origin = Primary.Origin;
                            St.SourceLocator = isHttpUrl(IndexLocation) ? IndexLocation : LockfileManager::formatRelativeLocator(IndexLocation, In.RootSpec.WorkspaceRootDir);
                            St.Version = Cand->Version;
                            St.Manifest.Name = PkgName;
                            St.Manifest.Version = Cand->Version;
                            St.Manifest.RootDir = utf8Path(MetaDir);
                            St.Manifest.Features = Cand->Features;
                            St.Manifest.ComptimeFileRequest = {Lite.AllowComptimeAbsIo, Lite.AllowComptimeOutsideIo};
                            St.ActiveDeps = Cand->Dependencies;
                            St.PrebuiltInkMetaPath = MetaLocalPath;
                            St.PrebuiltBuildUuid = Lite.BuildUuid;
                            St.PrebuiltCompanionPaths = std::move(CompanionLocalPaths);
                            St.PrebuiltContentSha256 = ActualMetaSha;
                            St.PrebuiltArtifactLocator = isHttpUrl(Chosen->MetaLocation) ? Chosen->MetaLocation : LockfileManager::formatRelativeLocator(MetaLocalPath, In.RootSpec.WorkspaceRootDir);
                            St.PrebuiltHasFeatureDecls = Cand->HasFeatureDecls;
                            St.PrebuiltEffectiveFeatures = Lite.EffectiveFeatures;
                            St.PrebuiltSelectedWithoutRequest = !AnySelReq;
                            St.ExplicitResourceRoot = MergedResourceRoot;

                            // Merge RequiredDependencyBuilds from both index record and .inkmeta header.
                            std::map<std::string, std::array<std::uint8_t, 16>> ReqBuilds;
                            for (const auto& [DN, DU] : Chosen->RequiredDependencyBuilds)
                            {
                                ReqBuilds[DN] = DU;
                            }
                            for (const auto& SubDep : Lite.Dependencies)
                            {
                                if (SubDep.PackageName == core::BuiltinModulePath || SubDep.PackageName == core::CoreModulePath)
                                {
                                    continue;
                                }
                                ReqBuilds[SubDep.PackageName] = SubDep.BuildUuid;
                            }
                            bool TransitiveConflict = false;
                            for (const auto& [DN, DU] : ReqBuilds)
                            {
                                St.PrebuiltRequiredDepBuilds.emplace_back(DN, DU);
                                if (const auto UIt = NextState.RequiredUuidByPkg.find(DN); UIt != NextState.RequiredUuidByPkg.end() && UIt->second != DU)
                                {
                                    TransitiveConflict = true;
                                    break;
                                }
                                NextState.RequiredUuidByPkg[DN] = DU;
                            }
                            if (TransitiveConflict)
                            {
                                LastErr = core::makeDiagnostic<core::DiagnosticKind::WorkspaceDependencyResolutionFailed>({}, PkgName, "transitive build UUID conflict for '" + PkgName + "'");
                                continue;
                            }
                            for (const auto& Sub : St.ActiveDeps)
                            {
                                NextState.IncomingDecls[Sub.Name].push_back(Sub);
                                if (!Sub.VersionReq.empty())
                                {
                                    auto Parsed = VersionRequirement::parse(Sub.VersionReq);
                                    INK_RETURN_UNEXPECTED_IF(!Parsed, core::makeDiagnostic<core::DiagnosticKind::WorkspaceManifestParseFailed>({}, Sub.DeclaringManifest, Parsed.error()));
                                    NextState.Constraints[Sub.Name].push_back(*Parsed);
                                }
                            }
                            NextState.Resolved.emplace(PkgName, std::move(St));
                            auto Rec = Self(Self, std::move(NextState));
                            if (Rec)
                            {
                                return Rec;
                            }
                            LastErr = std::move(Rec.error());
                            continue;
                        }

                        // Source package in registry/index (local_dir or archive).
                        if (Cand->LocalSourceDir.has_value())
                        {
                            const std::string DepManifestPath = utf8Path(fromUtf8Path(*Cand->LocalSourceDir) / "ink.toml");
                            INK_TRY_ASSIGN(auto DepSpec, ManifestLoader::loadPackageManifest(DepManifestPath, nullptr));
                            SolverState NextState = State;
                            ResolvedDepState St;
                            St.Name = PkgName;
                            St.Origin = Primary.Origin;
                            St.SourceLocator = isHttpUrl(IndexLocation) ? IndexLocation : LockfileManager::formatRelativeLocator(IndexLocation, In.RootSpec.WorkspaceRootDir);
                            St.Version = Cand->Version;
                            St.Manifest = DepSpec;
                            St.ActiveDeps = DepSpec.Dependencies;
                            St.ExplicitResourceRoot = MergedResourceRoot;
                            for (const auto& Sub : St.ActiveDeps)
                            {
                                NextState.IncomingDecls[Sub.Name].push_back(Sub);
                                if (!Sub.VersionReq.empty())
                                {
                                    auto Parsed = VersionRequirement::parse(Sub.VersionReq);
                                    INK_RETURN_UNEXPECTED_IF(!Parsed, core::makeDiagnostic<core::DiagnosticKind::WorkspaceManifestParseFailed>({}, Sub.DeclaringManifest, Parsed.error()));
                                    NextState.Constraints[Sub.Name].push_back(*Parsed);
                                }
                            }
                            NextState.Resolved.emplace(PkgName, std::move(St));
                            auto Rec = Self(Self, std::move(NextState));
                            if (Rec)
                            {
                                return Rec;
                            }
                            LastErr = std::move(Rec.error());
                            continue;
                        }
                    }

                    if (LastErr.has_value())
                    {
                        return std::unexpected(std::move(*LastErr));
                    }
                    return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::WorkspaceDependencyResolutionFailed>({}, PkgName, "no matching version found for '" + PkgName + "'"));
                }

                return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::WorkspaceDependencyResolutionFailed>({}, PkgName, "unsupported dependency origin for '" + PkgName + "'"));
            };

            INK_TRY_ASSIGN(auto Solved, Solve(Solve, std::move(InitialState)));

            // ---- Final Workspace-Wide Feature Unification ----
            std::unordered_map<std::string, std::unordered_set<std::string>> ActiveFeaturesByPkg;
            std::unordered_map<std::string, bool> RequestDefaultByPkg;
            std::unordered_map<std::string, bool> HasPrebuiltSelectionReq;

            for (const std::string& RootName : In.SelectedMemberNames)
            {
                const auto& Manifest = Solved.Resolved.at(RootName).Manifest;
                if (!In.Options.NoDefaultFeatures)
                {
                    RequestDefaultByPkg[RootName] = true;
                }
                if (In.Options.AllFeatures)
                {
                    for (const auto& [FName, Targets] : Manifest.Features)
                    {
                        (void)Targets;
                        if (FName != "default")
                        {
                            ActiveFeaturesByPkg[RootName].insert(FName);
                        }
                    }
                }
                for (const std::string& F : NormExtraFeats)
                {
                    if (Manifest.Features.contains(F))
                    {
                        ActiveFeaturesByPkg[RootName].insert(F);
                    }
                }
            }

            for (const auto& [PName, PState] : Solved.Resolved)
            {
                (void)PName;
                for (const auto& Edge : PState.ActiveDeps)
                {
                    const auto TargetIt = Solved.Resolved.find(Edge.Name);
                    if (TargetIt == Solved.Resolved.end())
                    {
                        continue;
                    }
                    const bool IsPrebuilt = TargetIt->second.PrebuiltInkMetaPath.has_value();
                    if (!Edge.Features.empty())
                    {
                        HasPrebuiltSelectionReq[Edge.Name] = true;
                        for (const auto& F : Edge.Features)
                        {
                            ActiveFeaturesByPkg[Edge.Name].insert(F);
                        }
                        if (!Edge.DefaultFeatures.has_value() || *Edge.DefaultFeatures)
                        {
                            RequestDefaultByPkg[Edge.Name] = true;
                        }
                    }
                    if (Edge.DefaultFeatures.has_value())
                    {
                        HasPrebuiltSelectionReq[Edge.Name] = true;
                        if (*Edge.DefaultFeatures)
                        {
                            RequestDefaultByPkg[Edge.Name] = true;
                        }
                    }
                    else if (!IsPrebuilt)
                    {
                        RequestDefaultByPkg[Edge.Name] = true;
                    }
                }
            }

            std::unordered_map<std::string, std::unordered_map<std::string, bool>> FrozenFeaturesByPkg;
            bool FeatsChanged = true;
            while (FeatsChanged)
            {
                FeatsChanged = false;
                for (const auto& [PName, PState] : Solved.Resolved)
                {
                    if (PState.PrebuiltInkMetaPath.has_value() && !HasPrebuiltSelectionReq[PName])
                    {
                        std::unordered_map<std::string, bool> FixedMap(PState.PrebuiltEffectiveFeatures.begin(), PState.PrebuiltEffectiveFeatures.end());
                        FrozenFeaturesByPkg[PName] = std::move(FixedMap);
                        continue;
                    }
                    if (PState.PrebuiltInkMetaPath.has_value() && !PState.PrebuiltHasFeatureDecls)
                    {
                        std::unordered_map<std::string, bool> FixedMap(PState.PrebuiltEffectiveFeatures.begin(), PState.PrebuiltEffectiveFeatures.end());
                        FrozenFeaturesByPkg[PName] = std::move(FixedMap);
                        continue;
                    }
                    std::vector<std::pair<std::string, std::string>> CrossActs;
                    INK_TRY_ASSIGN(auto Frozen, evaluateFeaturesForPackage(PName, PState.Manifest.Features, ActiveFeaturesByPkg[PName], RequestDefaultByPkg[PName], &CrossActs));
                    FrozenFeaturesByPkg[PName] = std::move(Frozen);
                    for (const auto& [DepName, DepFeat] : CrossActs)
                    {
                        if (!HasPrebuiltSelectionReq[DepName])
                        {
                            HasPrebuiltSelectionReq[DepName] = true;
                            FeatsChanged = true;
                        }
                        if (ActiveFeaturesByPkg[DepName].insert(DepFeat).second)
                        {
                            FeatsChanged = true;
                        }
                        for (const auto& Edge : PState.ActiveDeps)
                        {
                            if (Edge.Name == DepName && !Edge.DefaultFeatures.has_value() && !RequestDefaultByPkg[DepName])
                            {
                                RequestDefaultByPkg[DepName] = true;
                                FeatsChanged = true;
                            }
                        }
                    }
                }
            }

            // Enforce RequiredDisabledFeatures on selected roots after full unification.
            for (const std::string& Disabled : NormDisabledFeats)
            {
                for (const std::string& RootName : In.SelectedMemberNames)
                {
                    const auto& Frozen = FrozenFeaturesByPkg[RootName];
                    if (const auto FeatIt = Frozen.find(Disabled); FeatIt != Frozen.end() && FeatIt->second)
                    {
                        return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::WorkspaceManifestParseFailed>({}, In.MemberByName.at(RootName).ManifestPath, "required-disabled feature '" + Disabled + "' on package '" + RootName + "' was activated by workspace feature unification"));
                    }
                }
            }

            // ---- Assemble Nodes, Detect Cycles, Compute Topological Order ----
            WorkspaceGraph Graph;
            Graph.RootSpec = In.RootSpec;
            Graph.EffectiveProfile = In.EffectiveProfile;
            Graph.EffectiveTarget = In.EffectiveTarget;
            Graph.Sysroot = In.Sysroot;

            Graph.Nodes.reserve(Solved.Resolved.size());
            std::uint32_t NextIdx = 0U;
            for (auto& [PName, PState] : Solved.Resolved)
            {
                PackageNode Node;
                Node.NodeIndex = NextIdx++;
                Node.Manifest = PState.Manifest;
                Node.Origin = PState.Origin;
                Node.SourceLocator = PState.SourceLocator;
                Node.BootstrapMode = PState.Manifest.NoCore ? driver::DriverBootstrapMode::NoCore : driver::DriverBootstrapMode::Normal;
                Node.IsSelectedRoot = std::ranges::contains(In.SelectedMemberNames, PName);
                Node.IsUnitTestBuild = In.UnitTestTargetName.has_value() && *In.UnitTestTargetName == PName;
                Node.PrebuiltInkMetaPath = PState.PrebuiltInkMetaPath;
                Node.PrebuiltBuildUuid = PState.PrebuiltBuildUuid;
                Node.PrebuiltCompanionPaths = PState.PrebuiltCompanionPaths;
                Node.ExplicitResourceRoot = PState.ExplicitResourceRoot;
                Node.FeatureInputs = FrozenFeaturesByPkg[PName];
                Node.EffectiveConfig = PState.Manifest.ConfigDefaults;
                for (const auto& [K, V] : NormConfigOverrides)
                {
                    Node.EffectiveConfig.insert_or_assign(K, V);
                }

                // Synthesize per-package comptime file access = intersection of manifest request & build approval.
                PackageFileGrant EffectiveGrant;
                if (const auto GIt = In.Options.FileAccessGrants.find(PName); GIt != In.Options.FileAccessGrants.end())
                {
                    EffectiveGrant.AllowComptimeAbsIo = Node.Manifest.ComptimeFileRequest.AllowComptimeAbsIo && GIt->second.AllowComptimeAbsIo;
                    EffectiveGrant.AllowComptimeOutsideIo = Node.Manifest.ComptimeFileRequest.AllowComptimeOutsideIo && GIt->second.AllowComptimeOutsideIo;
                }
                Graph.BuildFileAccess.emplace(PName, EffectiveGrant);

                Graph.NameToNode.emplace(PName, Node.NodeIndex);
                Graph.Nodes.push_back(std::move(Node));
            }

            const std::size_t NodeCount = Graph.Nodes.size();
            std::vector<std::vector<std::size_t>> Adj(NodeCount);
            for (std::size_t I = 0U; I < NodeCount; ++I)
            {
                auto& Node = Graph.Nodes[I];
                const auto& PState = Solved.Resolved.at(Node.Manifest.Name);
                std::unordered_set<std::uint32_t> Seen;
                for (const auto& Dep : PState.ActiveDeps)
                {
                    const auto DepIt = Graph.NameToNode.find(Dep.Name);
                    if (DepIt == Graph.NameToNode.end())
                    {
                        continue;
                    }
                    const std::uint32_t DepIdx = DepIt->second;
                    if (DepIdx == Node.NodeIndex)
                    {
                        return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::WorkspacePackageCycle>({}, Node.Manifest.Name + " -> " + Node.Manifest.Name));
                    }
                    if (Seen.insert(DepIdx).second)
                    {
                        Node.DirectDepIndices.push_back(DepIdx);
                        Adj[DepIdx].push_back(I);
                    }
                }
                std::ranges::sort(Node.DirectDepIndices, [&](std::uint32_t A, std::uint32_t B)
                                  {
                                      return Graph.Nodes[A].Manifest.Name < Graph.Nodes[B].Manifest.Name;
                                  });
                if (Node.IsSelectedRoot)
                {
                    Graph.SelectedRootIndices.push_back(Node.NodeIndex);
                }
            }

            const core::CondensationGraph Condensation = core::computeCondensationGraph(NodeCount, Adj);
            for (const auto& Comp : Condensation.Components)
            {
                if (Comp.size() > 1U)
                {
                    const auto Less = [&](std::size_t A, std::size_t B)
                    {
                        return Graph.Nodes[A].Manifest.Name < Graph.Nodes[B].Manifest.Name;
                    };
                    const auto Start = *std::min_element(Comp.begin(), Comp.end(), Less);
                    const std::unordered_set<std::size_t> Members(Comp.begin(), Comp.end());
                    std::vector<std::size_t> Parent(NodeCount, NodeCount);
                    std::vector<std::size_t> Queue{Start};
                    for (std::size_t Head = 0U; Head < Queue.size() && Parent[Start] == NodeCount; ++Head)
                    {
                        const auto Cur = Queue[Head];
                        auto Next = Graph.Nodes[Cur].DirectDepIndices;
                        std::ranges::sort(Next, Less);
                        for (const auto Dep : Next)
                        {
                            if (Members.contains(Dep) && Parent[Dep] == NodeCount)
                            {
                                Parent[Dep] = Cur;
                                Queue.push_back(Dep);
                            }
                        }
                    }
                    std::vector<std::size_t> Path{Start};
                    for (auto Cur = Parent[Start]; Cur != Start; Cur = Parent[Cur])
                    {
                        Path.push_back(Cur);
                    }
                    std::string CycleDesc = Graph.Nodes[Start].Manifest.Name;
                    for (auto It = Path.rbegin(); It != Path.rend(); ++It)
                    {
                        CycleDesc.append(" -> ").append(Graph.Nodes[*It].Manifest.Name);
                    }
                    return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::WorkspacePackageCycle>({}, CycleDesc));
                }
            }

            const std::vector<std::size_t> TopoComp = core::topologicalOrderCondensation(Condensation, [&](std::size_t Left, std::size_t Right)
                                                                                         {
                                                                                             return Graph.Nodes[Condensation.Components[Left].front()].Manifest.Name < Graph.Nodes[Condensation.Components[Right].front()].Manifest.Name;
                                                                                         });
            Graph.TopologicalOrder.reserve(TopoComp.size());
            for (const std::size_t Cid : TopoComp)
            {
                Graph.TopologicalOrder.push_back(static_cast<std::uint32_t>(Condensation.Components[Cid].front()));
            }

            // ---- Discover Sources, Validate Limits, Check Cross-Package Physical Identity, Compute Fingerprints & Lock Entries ----
            std::vector<PhysicalSourceEntry> AllPhysicalEntries;
            std::unordered_map<std::uint32_t, std::string> FingerprintsByNode;

            for (const std::uint32_t NodeIdx : Graph.TopologicalOrder)
            {
                auto& Node = Graph.Nodes[NodeIdx];
                // Resolve and validate per-package semantic limits (manifest vs env vs CLI errors reported with exact source!).
                auto ResolvedLimits = core::resolveRequestConfig(In.Options.Environment, Node.Manifest.LimitOverrides.rawOverrides(), In.Options.LimitOverrides.rawOverrides(), Node.Manifest.ManifestPath);
                if (!ResolvedLimits)
                {
                    return std::unexpected(ResolvedLimits.error().toDiagnostic());
                }

                if (!Node.isPrebuilt())
                {
                    const bool WantInt = In.DiscoverIntegration && Node.IsSelectedRoot;
                    const bool WantUi = In.DiscoverUi && Node.IsSelectedRoot;
                    INK_TRY_ASSIGN(auto Disc, PackageSourceDiscovery::discoverAllForPackage(Node.Manifest, Node.IsUnitTestBuild, WantInt, WantUi));
                    Node.SourceFiles = std::move(Disc.SourceFiles);
                    Node.IntegrationRootDir = std::move(Disc.IntegrationRootDir);
                    Node.IntegrationSourceFiles = std::move(Disc.IntegrationSourceFiles);
                    Node.UiRootDir = std::move(Disc.UiRootDir);
                    Node.UiSourceFiles = std::move(Disc.UiSourceFiles);
                    Node.UiGroups = std::move(Disc.UiGroups);

                    // Verify UI group names don't conflict with dependency package names (INK-W0006).
                    for (const auto& Grp : Node.UiGroups)
                    {
                        if (Graph.NameToNode.contains(Grp.PackageName))
                        {
                            return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::WorkspaceDuplicatePackageName>({}, Grp.PackageName, "UI test group name '" + Grp.PackageName + "' conflicts with dependency package in workspace"));
                        }
                    }

                    const fs::path SrcRoot = (Node.Manifest.SourceRootRelPath == ".") ? fromUtf8Path(Node.Manifest.RootDir) : (fromUtf8Path(Node.Manifest.RootDir) / fromUtf8Path(Node.Manifest.SourceRootRelPath));
                    for (const std::string& File : Node.SourceFiles)
                    {
                        const fs::path Rel = fromUtf8Path(File).lexically_relative(SrcRoot);
                        std::string ModPath = Node.Manifest.Name;
                        const bool IsDirMod = utf8Path(Rel.filename()) == core::DirectoryModuleFile;
                        fs::path CompBase = Rel.parent_path();
                        if (!IsDirMod)
                        {
                            CompBase /= Rel.stem();
                        }
                        for (const auto& Part : CompBase)
                        {
                            const std::string Seg = utf8Path(Part);
                            if (!Seg.empty() && Seg != ".")
                            {
                                ModPath.push_back('.');
                                ModPath.append(Seg);
                            }
                        }
                        AllPhysicalEntries.push_back({Node.Manifest.Name, std::move(ModPath), File});
                    }
                    if (Node.IntegrationRootDir.has_value())
                    {
                        const fs::path IntRoot = fromUtf8Path(*Node.IntegrationRootDir);
                        for (const std::string& File : Node.IntegrationSourceFiles)
                        {
                            const std::string Rel = utf8Path(fromUtf8Path(File).lexically_relative(IntRoot));
                            AllPhysicalEntries.push_back({Node.Manifest.Name + "::integration", Node.Manifest.Name + "::integration::" + Rel, File});
                        }
                    }
                    for (const auto& Grp : Node.UiGroups)
                    {
                        for (const std::string& File : Grp.SourceFiles)
                        {
                            AllPhysicalEntries.push_back({Node.Manifest.Name + "::ui::" + Grp.PackageName, Node.Manifest.Name + "::ui::" + Grp.PackageName + ":" + File, File});
                        }
                    }
                }

                std::vector<std::pair<std::string, std::string>> DepFps;
                DepFps.reserve(Node.DirectDepIndices.size());
                for (const std::uint32_t DepIdx : Node.DirectDepIndices)
                {
                    DepFps.emplace_back(Graph.Nodes[DepIdx].Manifest.Name, FingerprintsByNode[DepIdx]);
                }
                const bool IsExecRoot = Node.IsSelectedRoot && !Node.IsUnitTestBuild && Node.Manifest.Kind == driver::CrateType::Bin;
                Node.FingerprintHex = computePackageFingerprint(Node, IsExecRoot, Graph.EffectiveProfile, Graph.EffectiveTarget, ResolvedLimits->Sema, Graph.BuildFileAccess[Node.Manifest.Name], In.Options, DepFps);
                FingerprintsByNode.emplace(NodeIdx, Node.FingerprintHex);

                // Build lockfile entry for this package in this scope.
                LockedPackageEntry LockEntry;
                LockEntry.Scope = In.Scope;
                LockEntry.Name = Node.Manifest.Name;
                LockEntry.Version = Node.Manifest.Version;
                LockEntry.Origin = Node.Origin;
                LockEntry.SourceLocator = Node.SourceLocator;
                for (const auto& D : Node.Manifest.Dependencies)
                {
                    LockEntry.DirectDependencyNames.push_back(D.Name);
                }
                if (In.IncludeDevDepsForOwner && In.Scope.has_value() && In.Scope->OwnerPackageName == Node.Manifest.Name)
                {
                    for (const auto& D : Node.Manifest.DevDependencies)
                    {
                        LockEntry.DevDependencyNames.push_back(D.Name);
                    }
                }
                if (!Node.isPrebuilt())
                {
                    std::vector<std::string> RelInputs;
                    RelInputs.push_back("ink.toml");
                    const fs::path PkgRoot = fromUtf8Path(Node.Manifest.RootDir);
                    for (const std::string& Src : Node.SourceFiles)
                    {
                        RelInputs.push_back(utf8Path(fromUtf8Path(Src).lexically_relative(PkgRoot)));
                    }
                    if (In.Scope.has_value() && In.Scope->OwnerPackageName == Node.Manifest.Name)
                    {
                        if (In.Scope->Kind == TestGraphKind::Integration)
                        {
                            for (const std::string& IntFile : Node.IntegrationSourceFiles)
                            {
                                RelInputs.push_back(utf8Path(fromUtf8Path(IntFile).lexically_relative(PkgRoot)));
                            }
                        }
                        else if (In.Scope->Kind == TestGraphKind::CompileFailUi)
                        {
                            for (const std::string& UiFile : Node.UiSourceFiles)
                            {
                                RelInputs.push_back(utf8Path(fromUtf8Path(UiFile).lexically_relative(PkgRoot)));
                            }
                        }
                    }
                    for (const std::string& Declared : Node.Manifest.DeclaredInputFiles)
                    {
                        RelInputs.push_back(Declared);
                    }
                    INK_TRY_ASSIGN(LockEntry.SourceSha256, LockfileManager::computePathSourceSha256(Node.Manifest.RootDir, RelInputs));
                }
                else
                {
                    const auto& PState = Solved.Resolved.at(Node.Manifest.Name);
                    // Preserve existing unrelated variants from ExistingLock for this package if same version/origin.
                    if (const auto* OldEntry = findLockedEntry(In.ExistingLock, In.Scope, Node.Manifest.Name))
                    {
                        if (OldEntry->Version == LockEntry.Version && OldEntry->Origin == LockEntry.Origin)
                        {
                            LockEntry.Variants = OldEntry->Variants;
                        }
                    }
                    LockedVariant Var;
                    Var.TargetKey = TargetKey;
                    Var.EffectiveFeatures.assign(Node.FeatureInputs.begin(), Node.FeatureInputs.end());
                    std::ranges::sort(Var.EffectiveFeatures, {}, &std::pair<std::string, bool>::first);
                    Var.ArtifactLocator = PState.PrebuiltArtifactLocator.value_or(Node.SourceLocator);
                    Var.ContentSha256 = PState.PrebuiltContentSha256.value_or(std::array<std::uint8_t, 32>{});
                    Var.BuildUuid = Node.PrebuiltBuildUuid.value_or(std::array<std::uint8_t, 16>{});
                    Var.RequiredDependencyBuilds = PState.PrebuiltRequiredDepBuilds;
                    Var.SelectedWithoutRequest = PState.PrebuiltSelectedWithoutRequest;

                    bool UpdatedExisting = false;
                    for (auto& ExistingVar : LockEntry.Variants)
                    {
                        if (ExistingVar.TargetKey == Var.TargetKey && ExistingVar.EffectiveFeatures == Var.EffectiveFeatures)
                        {
                            const bool KeepNoReq = ExistingVar.SelectedWithoutRequest || Var.SelectedWithoutRequest;
                            ExistingVar = Var;
                            ExistingVar.SelectedWithoutRequest = KeepNoReq;
                            UpdatedExisting = true;
                            break;
                        }
                    }
                    if (!UpdatedExisting)
                    {
                        LockEntry.Variants.push_back(std::move(Var));
                    }
                }
                OutLockedEntries.push_back(std::move(LockEntry));
            }

            INK_TRY(PackageSourceDiscovery::verifyCrossPackagePhysicalIdentity(AllPhysicalEntries));
            return Graph;
        }
    } // namespace

    std::span<const core::Version> WorkspaceResolver::supportedLanguageVersions() noexcept
    {
        return BuiltinSupportedLanguageVersions;
    }

    std::expected<WorkspaceGraph, core::Diagnostic> WorkspaceResolver::resolve(std::string_view StartDir, const BuildPlanOptions& Options)
    {
        if (Options.AllWorkspaceMembers && !Options.SelectedPackages.empty())
        {
            return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverInvalidArgument>({}, "--workspace", "cannot combine --workspace with explicit -p/--package selection"));
        }

        const std::span<const core::Version> SupportedLang = Options.SupportedLanguageVersionsOverride.has_value() ? std::span<const core::Version>(*Options.SupportedLanguageVersionsOverride) : supportedLanguageVersions();

        for (int Retry = 0; Retry < 4; ++Retry)
        {
            std::string RootManifestPath;
            if (Options.ExplicitManifestPath.has_value() && !Options.ExplicitManifestPath->empty())
            {
                RootManifestPath = utf8Path(fromUtf8Path(*Options.ExplicitManifestPath));
            }
            else
            {
                INK_TRY_ASSIGN(const std::string RootDir, ManifestLoader::discoverWorkspaceRoot(StartDir));
                RootManifestPath = utf8Path(fromUtf8Path(RootDir) / "ink.toml");
            }

            INK_TRY_ASSIGN(auto RootSpec, ManifestLoader::loadWorkspaceManifest(RootManifestPath));

            LockfileBaseline Baseline;
            INK_TRY_ASSIGN(Baseline.ManifestRevisions[RootSpec.ManifestPath], LockfileManager::computeFileSha256(RootSpec.ManifestPath));

            // Profile selection.
            const std::string ProfileName = Options.ProfileName.empty() ? std::string("debug") : Options.ProfileName;
            const auto ProfIt = RootSpec.Profiles.find(ProfileName);
            if (ProfIt == RootSpec.Profiles.end())
            {
                const std::string PkgLabel = RootSpec.RootPackage.has_value() ? RootSpec.RootPackage->Name : std::string("<workspace>");
                return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::WorkspaceUnknownFeatureOrProfile>({}, ProfileName, PkgLabel));
            }
            const ProfileSpec EffectiveProfile = applyProfileOverrides(ProfIt->second, Options.ProfileOptions);

            // Target & optional sysroot resolution.
            INK_TRY_ASSIGN(const auto EffectiveTarget, driver::TargetSpecResolver::resolve(Options.TargetSpec));
            std::optional<driver::ResolvedSysroot> Sysroot;
            {
                driver::SysrootLocateOptions SysOpts;
                if (!Options.ExplicitSysroot.empty())
                {
                    SysOpts.ExplicitSysroot = fromUtf8Path(Options.ExplicitSysroot);
                }
                SysOpts.EnvInkSysroot = Options.EnvInkSysroot.has_value() ? Options.EnvInkSysroot : driver::readSysrootEnvironment();
                SysOpts.ExecutablePath = Options.ExecutablePath;
                SysOpts.NormalizedTriple = EffectiveTarget.NormalizedTriple;
                SysOpts.RequireTargetLibDir = false;
                SysOpts.RequireRuntimeLib = false;
                auto Loc = driver::SysrootLocator::locate(SysOpts);
                if (Loc && Loc->Exists)
                {
                    Sysroot = std::move(*Loc);
                }
                else if (!Options.ExplicitSysroot.empty())
                {
                    return std::unexpected(std::move(Loc.error()));
                }
            }

            // Load all effective workspace members.
            std::unordered_map<std::string, PackageManifestSpec> MemberByName;
            std::unordered_map<std::string, std::string> DirToMemberName;
            for (const std::string& RelDir : RootSpec.MemberRelativeDirs)
            {
                PackageManifestSpec Pkg;
                if (RelDir == "." && RootSpec.RootPackage.has_value())
                {
                    Pkg = *RootSpec.RootPackage;
                }
                else
                {
                    const std::string MemberManifest = utf8Path(fromUtf8Path(RootSpec.WorkspaceRootDir) / fromUtf8Path(RelDir) / "ink.toml");
                    INK_TRY_ASSIGN(Pkg, ManifestLoader::loadPackageManifest(MemberManifest, &RootSpec));
                    INK_TRY_ASSIGN(Baseline.ManifestRevisions[Pkg.ManifestPath], LockfileManager::computeFileSha256(Pkg.ManifestPath));
                }
                if (MemberByName.contains(Pkg.Name))
                {
                    return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::WorkspaceDuplicatePackageName>({}, Pkg.Name, "duplicate member package name '" + Pkg.Name + "' in workspace"));
                }
                DirToMemberName.emplace(RelDir, Pkg.Name);
                MemberByName.emplace(Pkg.Name, std::move(Pkg));
            }

            // Determine selected root member names.
            std::vector<std::string> SelectedMemberNames;
            if (Options.AllWorkspaceMembers)
            {
                for (const std::string& RelDir : RootSpec.MemberRelativeDirs)
                {
                    SelectedMemberNames.push_back(DirToMemberName.at(RelDir));
                }
            }
            else if (!Options.SelectedPackages.empty())
            {
                std::unordered_set<std::string> SeenSel;
                for (const std::string& Wanted : Options.SelectedPackages)
                {
                    if (!MemberByName.contains(Wanted))
                    {
                        return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::WorkspaceDependencyResolutionFailed>({}, Wanted, "selected package '" + Wanted + "' is not an effective workspace member"));
                    }
                    if (SeenSel.insert(Wanted).second)
                    {
                        SelectedMemberNames.push_back(Wanted);
                    }
                }
            }
            else
            {
                for (const std::string& RelDir : RootSpec.DefaultMemberRelativeDirs)
                {
                    SelectedMemberNames.push_back(DirToMemberName.at(RelDir));
                }
            }
            std::ranges::sort(SelectedMemberNames);

            // Load existing ink.lock if present.
            const std::string LockfilePath = utf8Path(fromUtf8Path(RootSpec.WorkspaceRootDir) / "ink.lock");
            std::optional<LockfileDocument> ExistingLock;
            {
                std::error_code Ec;
                if (fs::is_regular_file(fromUtf8Path(LockfilePath), Ec) && !Ec)
                {
                    INK_TRY_ASSIGN(auto LoadedLock, LockfileManager::readFile(LockfilePath));
                    ExistingLock = std::move(LoadedLock);
                }
                else if (Options.Locked || Options.Frozen)
                {
                    return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::WorkspaceLockfileMismatch>({}, LockfilePath, "lockfile does not exist in --locked/--frozen mode"));
                }
            }
            Baseline.Lockfile = ExistingLock;

            // Solve normal workspace graph.
            std::vector<std::optional<TestScope>> ReadScopes;
            ReadScopes.push_back(std::nullopt);
            std::vector<LockedPackageEntry> ProposedEntries;

            ScopeSolveInput NormalIn{
                RootSpec,
                MemberByName,
                SelectedMemberNames,
                EffectiveProfile,
                EffectiveTarget,
                Sysroot,
                ExistingLock,
                Baseline.ManifestRevisions,
                Options,
                SupportedLang,
                std::nullopt,
                std::nullopt,
                false,
                Options.DiscoverIntegrationTests,
                Options.DiscoverUiTests,
            };
            INK_TRY_ASSIGN(auto MainGraph, resolveScopeGraph(NormalIn, ProposedEntries));

            // Solve requested test graphs for each selected root.
            for (const std::string& OwnerName : SelectedMemberNames)
            {
                const std::vector<std::string> SingleOwner{OwnerName};

                if (Options.BuildUnitTests)
                {
                    const TestScope Scope{OwnerName, TestGraphKind::Unit};
                    ReadScopes.push_back(Scope);
                    ScopeSolveInput UnitIn{
                        RootSpec,
                        MemberByName,
                        SingleOwner,
                        EffectiveProfile,
                        EffectiveTarget,
                        Sysroot,
                        ExistingLock,
                        Baseline.ManifestRevisions,
                        Options,
                        SupportedLang,
                        Scope,
                        OwnerName,
                        true,
                        false,
                        false,
                    };
                    INK_TRY_ASSIGN(auto UnitGraph, resolveScopeGraph(UnitIn, ProposedEntries));
                    TestGraphSpec Spec;
                    Spec.OwnerPackageName = OwnerName;
                    Spec.Kind = TestGraphKind::Unit;
                    const auto OwnerIdx = UnitGraph.findNode(OwnerName);
                    if (OwnerIdx.has_value())
                    {
                        Spec.DirectDepIndices = UnitGraph.Nodes[*OwnerIdx].DirectDepIndices;
                    }
                    Spec.Graph = std::make_shared<WorkspaceGraph>(std::move(UnitGraph));
                    MainGraph.TestGraphs.push_back(std::move(Spec));
                }

                const auto BuildDownstreamTestGraph = [&](TestGraphKind Kind, bool DiscInt, bool DiscUi) -> std::expected<void, core::Diagnostic>
                {
                    const TestScope Scope{OwnerName, Kind};
                    ReadScopes.push_back(Scope);
                    // Downstream test package directly depends on normal OwnerName AND OwnerName's dev-dependencies.
                    // Resolve OwnerName + DevDependencies as normal libraries (not IsUnitTestBuild!).
                    ScopeSolveInput TestIn{
                        RootSpec,
                        MemberByName,
                        SingleOwner,
                        EffectiveProfile,
                        EffectiveTarget,
                        Sysroot,
                        ExistingLock,
                        Baseline.ManifestRevisions,
                        Options,
                        SupportedLang,
                        Scope,
                        std::nullopt,
                        true,
                        DiscInt,
                        DiscUi,
                    };
                    INK_TRY_ASSIGN(auto SubGraph, resolveScopeGraph(TestIn, ProposedEntries));
                    // Direct dependencies of the downstream test harness: OwnerName itself + OwnerName's DevDependencies!
                    std::vector<std::uint32_t> HarnessDirectDeps;
                    if (const auto OwnerIdx = SubGraph.findNode(OwnerName))
                    {
                        HarnessDirectDeps.push_back(*OwnerIdx);
                    }
                    const auto& OwnerManifest = MemberByName.at(OwnerName);
                    for (const auto& DevDep : OwnerManifest.DevDependencies)
                    {
                        if (const auto DepIdx = SubGraph.findNode(DevDep.Name))
                        {
                            if (!std::ranges::contains(HarnessDirectDeps, *DepIdx))
                            {
                                HarnessDirectDeps.push_back(*DepIdx);
                            }
                        }
                    }
                    // Also remove DevDependencies from OwnerName's own DirectDepIndices inside the downstream test graph
                    // so that compiling normal OwnerName never sees its own DevDependencies!
                    if (const auto OwnerIdx = SubGraph.findNode(OwnerName))
                    {
                        std::unordered_set<std::string> NormalDepNames;
                        for (const auto& NormalDep : OwnerManifest.Dependencies)
                        {
                            NormalDepNames.insert(NormalDep.Name);
                        }
                        auto& OwnerDeps = SubGraph.Nodes[*OwnerIdx].DirectDepIndices;
                        std::erase_if(OwnerDeps, [&](std::uint32_t Idx)
                                      {
                                          return !NormalDepNames.contains(SubGraph.Nodes[Idx].Manifest.Name);
                                      });
                    }

                    TestGraphSpec Spec;
                    Spec.OwnerPackageName = OwnerName;
                    Spec.Kind = Kind;
                    Spec.DirectDepIndices = std::move(HarnessDirectDeps);
                    Spec.Graph = std::make_shared<WorkspaceGraph>(std::move(SubGraph));
                    MainGraph.TestGraphs.push_back(std::move(Spec));
                    return {};
                };

                if (Options.DiscoverIntegrationTests)
                {
                    INK_TRY(BuildDownstreamTestGraph(TestGraphKind::Integration, true, false));
                }
                if (Options.BuildDocTests)
                {
                    INK_TRY(BuildDownstreamTestGraph(TestGraphKind::DocTest, false, false));
                }
                if (Options.DiscoverUiTests)
                {
                    INK_TRY(BuildDownstreamTestGraph(TestGraphKind::CompileFailUi, false, true));
                }
            }

            // Build complete proposed LockfileDocument (preserving untouched scopes from ExistingLock).
            LockfileDocument ProposedLock;
            ProposedLock.FormatVersion = LockfileDocument::CurrentFormatVersion;
            if (ExistingLock.has_value())
            {
                for (const auto& Pkg : ExistingLock->Packages)
                {
                    if (!std::ranges::contains(ReadScopes, Pkg.Scope))
                    {
                        ProposedLock.Packages.push_back(Pkg);
                    }
                }
            }
            for (auto& Entry : ProposedEntries)
            {
                ProposedLock.Packages.push_back(std::move(Entry));
            }
            LockfileManager::canonicalize(ProposedLock);

            // In --locked / --frozen mode, verify ProposedLock matches ExistingLock for all ReadScopes!
            if (Options.Locked || Options.Frozen)
            {
                if (!ExistingLock.has_value())
                {
                    return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::WorkspaceLockfileMismatch>({}, LockfilePath, "lockfile missing in --locked/--frozen mode"));
                }
                for (const auto& Scope : ReadScopes)
                {
                    std::vector<LockedPackageEntry> Expected;
                    std::vector<LockedPackageEntry> Actual;
                    for (const auto& P : ProposedLock.Packages)
                    {
                        if (P.Scope == Scope)
                        {
                            Expected.push_back(P);
                        }
                    }
                    for (const auto& P : ExistingLock->Packages)
                    {
                        if (P.Scope == Scope)
                        {
                            Actual.push_back(P);
                        }
                    }
                    if (Expected != Actual)
                    {
                        return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::WorkspaceLockfileMismatch>({}, LockfilePath, "lockfile is out of date with workspace manifests or source digests under --locked/--frozen"));
                    }
                }
            }
            else if (Options.WriteLockfile)
            {
                const bool NeedsWrite = !ExistingLock.has_value() || (*ExistingLock != ProposedLock);
                if (NeedsWrite)
                {
                    INK_TRY_ASSIGN(const auto CommitStatus, LockfileManager::commit(LockfilePath, Baseline, ProposedLock, ReadScopes));
                    if (CommitStatus == LockfileCommit::ResolveAgain)
                    {
                        continue;
                    }
                }
            }

            MainGraph.Lockfile = std::move(ProposedLock);
            MainGraph.Baseline = std::move(Baseline);
            return MainGraph;
        }

        return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::WorkspaceLockfileMismatch>({}, "ink.lock", "concurrent manifest/lockfile modifications prevented lockfile commit after retries"));
    }
} // namespace ink::toolchain::workspace
