#include "ink/toolchain/workspace/artifact_cache.h"
#include "ink/toolchain/workspace/workspace_path.h"

#include "ink/core/diagnostic/diagnostic_builder.h"
#include "ink/core/support/hex.h"
#include "ink/core/support/macro_utils.h"
#include "ink/core/support/native_path.h"
#include "ink/inkmeta/container_reader.h"
#include "ink/inkmeta/manifest_lite.h"
#include "ink/inkmeta/meta_format.h"
#include "ink/inkmeta/package_metadata_store.h"

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <unordered_set>

namespace ink::toolchain::workspace
{
    namespace
    {
        namespace fs = std::filesystem;

        bool is32LowerHex(std::string_view Text) noexcept
        {
            return core::parseFixedHex<16U>(Text, false).has_value();
        }

        // Extracts 32-hex UUID token from a generational companion filename: "<stem>.<32hex><ext>".
        std::optional<std::string> extractCompanionUuidHex(std::string_view FileName, std::string_view ExpectedStem)
        {
            const std::string Prefix = std::string(ExpectedStem) + ".";
            if (!FileName.starts_with(Prefix))
            {
                return std::nullopt;
            }
            const std::string_view Rest = FileName.substr(Prefix.size());
            if (Rest.size() < 32U)
            {
                return std::nullopt;
            }
            const std::string_view Candidate = Rest.substr(0U, 32U);
            if (!is32LowerHex(Candidate))
            {
                return std::nullopt;
            }
            if (Rest.size() > 32U && Rest[32U] != '.')
            {
                return std::nullopt;
            }
            return std::string(Candidate);
        }

        std::optional<std::string> readLiveManifestUuidHex(const fs::path& InkMetaPath)
        {
            const std::string Utf8 = utf8Path(InkMetaPath);
            auto Reader = inkmeta::InkMetaContainerReader::openFile(Utf8);
            if (!Reader)
            {
                return std::nullopt;
            }
            auto Lite = inkmeta::readPackageManifestLite(**Reader, Utf8);
            if (!Lite)
            {
                return std::nullopt;
            }
            return core::toLowerHex(Lite->BuildUuid);
        }

        std::expected<bool, core::Diagnostic> removeDirectoryRespectingLeases(const fs::path& DirPath)
        {
            std::error_code Ec;
            if (!fs::exists(DirPath, Ec) || Ec)
            {
                return true;
            }
            if (!fs::is_directory(DirPath, Ec) || Ec)
            {
                fs::remove(DirPath, Ec);
                INK_RETURN_UNEXPECTED_IF(Ec, core::makeDiagnostic<core::DiagnosticKind::WorkspaceCacheIoFailed>({}, utf8Path(DirPath), "failed to remove cache file: " + Ec.message()));
                return true;
            }

            const auto ActiveLeases = inkmeta::GenerationLease::collectActiveLeasedUuids(DirPath);
            bool FullyCleared = true;
            std::vector<fs::path> Children;
            for (const auto& Entry : fs::directory_iterator(DirPath, Ec))
            {
                INK_RETURN_UNEXPECTED_IF(Ec, core::makeDiagnostic<core::DiagnosticKind::WorkspaceCacheIoFailed>({}, utf8Path(DirPath), "failed to enumerate cache directory: " + Ec.message()));
                Children.push_back(Entry.path());
            }
            for (const fs::path& Child : Children)
            {
                const std::string Name = utf8Path(Child.filename());
                if (Name == inkmeta::GenerationLease::LeaseDirName && !ActiveLeases.empty())
                {
                    FullyCleared = false;
                    continue;
                }
                Ec.clear();
                if (fs::is_directory(Child, Ec) && !Ec)
                {
                    INK_TRY_ASSIGN(const bool SubCleared, removeDirectoryRespectingLeases(Child));
                    if (!SubCleared)
                    {
                        FullyCleared = false;
                    }
                    continue;
                }
                // Check if this file belongs to an actively leased generation.
                bool IsLeased = false;
                for (const std::string& Uuid : ActiveLeases)
                {
                    if (Name.find(Uuid) != std::string::npos)
                    {
                        IsLeased = true;
                        break;
                    }
                }
                if (IsLeased)
                {
                    FullyCleared = false;
                    continue;
                }
                fs::remove(Child, Ec);
                if (Ec)
                {
                    if (!ActiveLeases.empty())
                    {
                        FullyCleared = false;
                        continue;
                    }
                    return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::WorkspaceCacheIoFailed>({}, utf8Path(Child), "failed to remove cache artifact: " + Ec.message()));
                }
            }
            if (FullyCleared)
            {
                Ec.clear();
                fs::remove(DirPath, Ec);
            }
            return FullyCleared;
        }
    } // namespace

    ArtifactCacheStore::ArtifactCacheStore(std::string CacheRootDir)
        : CacheRootDir(toForwardSlashes(std::move(CacheRootDir)))
    {
    }

    std::string ArtifactCacheStore::packageDir(const PackageNode& Node, std::string_view CanonicalTriple, std::string_view Profile, bool IsExecutableRoot) const
    {
        const std::string ShortFp = Node.FingerprintHex.size() >= 16U ? Node.FingerprintHex.substr(0U, 16U) : Node.FingerprintHex;
        std::string DirName = Node.Manifest.Name + "-" + (ShortFp.empty() ? std::string("0") : ShortFp);
        if (IsExecutableRoot)
        {
            DirName.append("-bin");
        }
        else if (Node.IsUnitTestBuild)
        {
            DirName.append("-unit");
        }
        const fs::path Dir = core::validatedPath(CacheRootDir) / core::validatedPath(CanonicalTriple) / core::validatedPath(Profile) / "pkgs" / core::validatedPath(DirName);
        return utf8Path(Dir);
    }

    std::string ArtifactCacheStore::packageInkMetaPath(const PackageNode& Node, std::string_view CanonicalTriple, std::string_view Profile, bool IsExecutableRoot) const
    {
        const fs::path Dir = core::validatedPath(packageDir(Node, CanonicalTriple, Profile, IsExecutableRoot));
        return utf8Path(Dir / core::validatedPath(Node.Manifest.Name + ".inkmeta"));
    }

    std::string ArtifactCacheStore::packageObjectPath(const PackageNode& Node, std::string_view CanonicalTriple, std::string_view Profile, std::string_view ObjectExtension, bool IsExecutableRoot) const
    {
        const fs::path Dir = core::validatedPath(packageDir(Node, CanonicalTriple, Profile, IsExecutableRoot));
        const std::string Ext = ObjectExtension.empty() ? std::string(".obj") : std::string(ObjectExtension);
        return utf8Path(Dir / core::validatedPath(Node.Manifest.Name + Ext));
    }

    std::string ArtifactCacheStore::finalArtifactPath(const PackageNode& Node, std::string_view CanonicalTriple, std::string_view Profile, const driver::ResolvedTargetSpec& Target) const
    {
        const fs::path Base = core::validatedPath(CacheRootDir) / core::validatedPath(CanonicalTriple) / core::validatedPath(Profile);
        std::string FileName;
        const bool IsWindows = Target.Target.os() == target::TargetOS::Windows;
        switch (Node.Manifest.Kind)
        {
        case driver::CrateType::Bin:
            FileName = Node.Manifest.Name + Target.ExecutableExtension;
            break;
        case driver::CrateType::StaticLib:
            FileName = (IsWindows ? "" : "lib") + Node.Manifest.Name + Target.StaticLibExtension;
            break;
        case driver::CrateType::Dylib:
            FileName = (IsWindows ? "" : "lib") + Node.Manifest.Name + Target.DynamicLibExtension;
            break;
        case driver::CrateType::Lib:
        case driver::CrateType::Obj:
            return packageInkMetaPath(Node, CanonicalTriple, Profile, false);
        }
        return utf8Path(Base / core::validatedPath(FileName));
    }

    std::string ArtifactCacheStore::finalArtifactPath(const PackageNode& Node, std::string_view CanonicalTriple, std::string_view Profile) const
    {
        driver::TargetSpecInput Input;
        Input.Triple = std::string(CanonicalTriple);
        auto Resolved = driver::TargetSpecResolver::resolve(Input);
        if (Resolved)
        {
            return finalArtifactPath(Node, CanonicalTriple, Profile, *Resolved);
        }
        const fs::path Base = core::validatedPath(CacheRootDir) / core::validatedPath(CanonicalTriple) / core::validatedPath(Profile);
        return utf8Path(Base / core::validatedPath(Node.Manifest.Name));
    }

    std::expected<void, core::Diagnostic> ArtifactCacheStore::clean(std::optional<std::string_view> OnlyPackage, std::optional<std::string_view> OnlyTriple)
    {
        INK_TRY_ASSIGN(const auto Root, workspacePath<core::DiagnosticKind::WorkspaceCacheIoFailed>(CacheRootDir));
        std::error_code Ec;
        if (!fs::exists(Root, Ec) || Ec)
        {
            return {};
        }

        if (!OnlyPackage.has_value() && !OnlyTriple.has_value())
        {
            INK_TRY(removeDirectoryRespectingLeases(Root));
            return {};
        }

        std::vector<fs::path> TripleDirs;
        if (OnlyTriple.has_value())
        {
            INK_TRY_ASSIGN(const auto Triple, workspacePath<core::DiagnosticKind::WorkspaceCacheIoFailed>(*OnlyTriple));
            const fs::path TDir = Root / Triple;
            if (fs::is_directory(TDir, Ec) && !Ec)
            {
                TripleDirs.push_back(TDir);
            }
        }
        else
        {
            for (const auto& Entry : fs::directory_iterator(Root, Ec))
            {
                INK_RETURN_UNEXPECTED_IF(Ec, core::makeDiagnostic<core::DiagnosticKind::WorkspaceCacheIoFailed>({}, utf8Path(Root), "failed to list cache root: " + Ec.message()));
                if (Entry.is_directory(Ec) && !Ec)
                {
                    TripleDirs.push_back(Entry.path());
                }
            }
        }

        for (const fs::path& TDir : TripleDirs)
        {
            if (!OnlyPackage.has_value())
            {
                INK_TRY(removeDirectoryRespectingLeases(TDir));
                continue;
            }
            const std::string PkgPrefix = std::string(*OnlyPackage) + "-";
            for (const auto& ProfEntry : fs::directory_iterator(TDir, Ec))
            {
                if (Ec || !ProfEntry.is_directory(Ec))
                {
                    Ec.clear();
                    continue;
                }
                const fs::path PkgsDir = ProfEntry.path() / "pkgs";
                if (fs::is_directory(PkgsDir, Ec) && !Ec)
                {
                    for (const auto& PkgEntry : fs::directory_iterator(PkgsDir, Ec))
                    {
                        if (Ec)
                        {
                            break;
                        }
                        const std::string DirName = utf8Path(PkgEntry.path().filename());
                        if (DirName.starts_with(PkgPrefix))
                        {
                            INK_TRY(removeDirectoryRespectingLeases(PkgEntry.path()));
                        }
                    }
                }
                // Remove matching final binaries/libs under profile root.
                for (const auto& FileEntry : fs::directory_iterator(ProfEntry.path(), Ec))
                {
                    if (Ec || !FileEntry.is_regular_file(Ec))
                    {
                        Ec.clear();
                        continue;
                    }
                    const std::string Stem = utf8Path(FileEntry.path().stem());
                    if (Stem == *OnlyPackage || Stem == ("lib" + std::string(*OnlyPackage)))
                    {
                        fs::remove(FileEntry.path(), Ec);
                        INK_RETURN_UNEXPECTED_IF(Ec, core::makeDiagnostic<core::DiagnosticKind::WorkspaceCacheIoFailed>({}, utf8Path(FileEntry.path()), "failed to remove final artifact: " + Ec.message()));
                    }
                }
            }
        }
        return {};
    }

    std::expected<std::size_t, core::Diagnostic> ArtifactCacheStore::gcUnreferencedGenerations()
    {
        INK_TRY_ASSIGN(const auto Root, workspacePath<core::DiagnosticKind::WorkspaceCacheIoFailed>(CacheRootDir));
        std::error_code Ec;
        if (!fs::exists(Root, Ec) || Ec)
        {
            return 0U;
        }

        std::vector<fs::path> InkMetaFiles;
        for (const auto& Entry : fs::recursive_directory_iterator(Root, Ec))
        {
            INK_RETURN_UNEXPECTED_IF(Ec, core::makeDiagnostic<core::DiagnosticKind::WorkspaceCacheIoFailed>({}, utf8Path(Root), "failed to traverse artifact cache during GC: " + Ec.message()));
            if (Entry.is_regular_file(Ec) && !Ec && Entry.path().extension() == ".inkmeta")
            {
                InkMetaFiles.push_back(Entry.path());
            }
            Ec.clear();
        }

        std::size_t Reclaimed = 0U;
        for (const fs::path& MetaFile : InkMetaFiles)
        {
            const fs::path Dir = MetaFile.parent_path();
            const std::string Stem = utf8Path(MetaFile.stem());
            const auto LiveUuid = readLiveManifestUuidHex(MetaFile);
            const auto ActiveLeases = inkmeta::GenerationLease::collectActiveLeasedUuids(Dir);

            std::vector<fs::path> Candidates;
            for (const auto& Entry : fs::directory_iterator(Dir, Ec))
            {
                INK_RETURN_UNEXPECTED_IF(Ec, core::makeDiagnostic<core::DiagnosticKind::WorkspaceCacheIoFailed>({}, utf8Path(Dir), "failed to list package cache directory during GC: " + Ec.message()));
                if (!Entry.is_regular_file(Ec) || Ec)
                {
                    Ec.clear();
                    continue;
                }
                const std::string FileName = utf8Path(Entry.path().filename());
                if (const auto CompanionUuid = extractCompanionUuidHex(FileName, Stem))
                {
                    if (LiveUuid.has_value() && *CompanionUuid == *LiveUuid)
                    {
                        continue;
                    }
                    if (ActiveLeases.contains(*CompanionUuid))
                    {
                        continue;
                    }
                    Candidates.push_back(Entry.path());
                }
            }

            for (const fs::path& Obsolete : Candidates)
            {
                fs::remove(Obsolete, Ec);
                if (!Ec)
                {
                    ++Reclaimed;
                }
                else
                {
                    Ec.clear();
                }
            }
        }
        return Reclaimed;
    }
} // namespace ink::toolchain::workspace
