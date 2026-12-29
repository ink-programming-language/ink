#include "ink/toolchain/workspace/source_discovery.h"

#include "ink/core/diagnostic/diagnostic_builder.h"
#include "ink/core/name/module_names.h"
#include "ink/core/support/macro_utils.h"
#include "ink/core/support/native_path.h"
#include "ink/toolchain/driver/driver_options.h"

#include <algorithm>
#include <filesystem>
#include <map>
#include <set>
#include <unordered_map>
#include <unordered_set>

namespace ink::toolchain::workspace
{
    namespace
    {
        namespace fs = std::filesystem;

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

        std::vector<std::string> splitSegments(std::string_view RelPath)
        {
            std::vector<std::string> Parts;
            std::string Clean = toForwardSlashes(std::string(RelPath));
            std::size_t Start = 0U;
            while (Start < Clean.size())
            {
                const std::size_t Slash = Clean.find('/', Start);
                const std::string_view Seg = (Slash == std::string::npos) ? std::string_view(Clean).substr(Start) : std::string_view(Clean).substr(Start, Slash - Start);
                if (!Seg.empty() && Seg != ".")
                {
                    Parts.emplace_back(Seg);
                }
                if (Slash == std::string::npos)
                {
                    break;
                }
                Start = Slash + 1U;
            }
            return Parts;
        }

        bool isSubtreeBySegments(std::span<const std::string> Candidate, std::span<const std::string> SubtreeRoot) noexcept
        {
            if (SubtreeRoot.size() > Candidate.size())
            {
                return false;
            }
            for (std::size_t I = 0U; I < SubtreeRoot.size(); ++I)
            {
                if (Candidate[I] != SubtreeRoot[I])
                {
                    return false;
                }
            }
            return true;
        }

        bool isStrictSubtreeBySegments(std::span<const std::string> Candidate, std::span<const std::string> Parent) noexcept
        {
            return Candidate.size() > Parent.size() && isSubtreeBySegments(Candidate, Parent);
        }

        core::Diagnostic discoveryError(std::string_view Path, std::string Reason)
        {
            return core::makeDiagnostic<core::DiagnosticKind::WorkspaceSourceDiscoveryFailed>({}, std::string(Path), std::move(Reason));
        }

        std::expected<std::vector<std::string>, core::Diagnostic> scanInkFilesRecursive(const fs::path& PackageRoot, const fs::path& ScanRoot, const std::vector<std::vector<std::string>>& ExcludedRelSubtrees, bool RequireDirExists)
        {
            std::error_code Ec;
            if (!fs::exists(ScanRoot, Ec) || Ec)
            {
                if (!RequireDirExists)
                {
                    return std::vector<std::string>{};
                }
                return std::unexpected(discoveryError(utf8Path(ScanRoot), "source directory does not exist"));
            }
            if (!fs::is_directory(ScanRoot, Ec) || Ec)
            {
                return std::unexpected(discoveryError(utf8Path(ScanRoot), "source root is not a directory"));
            }

            const fs::path CanonicalPkgRoot = fs::weakly_canonical(PackageRoot, Ec);
            const fs::path EffectivePkgRoot = Ec ? PackageRoot.lexically_normal() : CanonicalPkgRoot;
            Ec.clear();
            const fs::path CanonicalScanRoot = fs::canonical(ScanRoot, Ec);
            INK_RETURN_UNEXPECTED_IF(Ec, discoveryError(utf8Path(ScanRoot), "failed to canonicalize source root: " + Ec.message()));

            std::vector<std::pair<std::string, std::string>> Found; // (rel_utf8, full_utf8)
            std::set<std::string> ActiveCanonicalDirs;
            ActiveCanonicalDirs.insert(utf8Path(CanonicalScanRoot));

            const auto Walk = [&](const auto& Self, const fs::path& LogicalDir) -> std::expected<void, core::Diagnostic>
            {
                std::error_code IterEc;
                fs::directory_iterator It(LogicalDir, IterEc);
                INK_RETURN_UNEXPECTED_IF(IterEc, discoveryError(utf8Path(LogicalDir), "failed to list directory: " + IterEc.message()));
                std::vector<fs::directory_entry> Entries;
                for (; It != fs::directory_iterator{}; It.increment(IterEc))
                {
                    INK_RETURN_UNEXPECTED_IF(IterEc, discoveryError(utf8Path(LogicalDir), "directory iteration error: " + IterEc.message()));
                    Entries.push_back(*It);
                }
                // Deterministic traversal order.
                std::ranges::sort(Entries, [](const fs::directory_entry& A, const fs::directory_entry& B)
                                  {
                                      return utf8Path(A.path().filename()) < utf8Path(B.path().filename());
                                  });

                for (const auto& Entry : Entries)
                {
                    const fs::path EntryPath = Entry.path();
                    auto EntryNameRes = core::pathToUtf8(EntryPath.filename());
                    INK_RETURN_UNEXPECTED_IF(!EntryNameRes, discoveryError(utf8Path(EntryPath), "file name is not valid UTF-8"));
                    const fs::path RelToPkg = EntryPath.lexically_relative(EffectivePkgRoot);
                    const auto RelSegs = splitSegments(utf8Path(RelToPkg));

                    bool Excluded = false;
                    for (const auto& Excl : ExcludedRelSubtrees)
                    {
                        if (isSubtreeBySegments(RelSegs, Excl))
                        {
                            Excluded = true;
                            break;
                        }
                    }
                    if (Excluded)
                    {
                        continue;
                    }

                    std::error_code SymEc;
                    const bool IsSymlink = Entry.is_symlink(SymEc);
                    if (SymEc)
                    {
                        return std::unexpected(discoveryError(utf8Path(EntryPath), "failed to inspect entry: " + SymEc.message()));
                    }
                    std::error_code StatEc;
                    const bool IsDir = fs::is_directory(EntryPath, StatEc);
                    if (StatEc)
                    {
                        if (IsSymlink)
                        {
                            return std::unexpected(discoveryError(utf8Path(EntryPath), "broken or cyclic symbolic link: " + StatEc.message()));
                        }
                        return std::unexpected(discoveryError(utf8Path(EntryPath), "failed to stat entry: " + StatEc.message()));
                    }

                    if (IsDir)
                    {
                        std::error_code CanEc;
                        const fs::path TargetCanon = fs::canonical(EntryPath, CanEc);
                        if (CanEc)
                        {
                            return std::unexpected(discoveryError(utf8Path(EntryPath), "failed to resolve directory target (possible symlink cycle): " + CanEc.message()));
                        }
                        const std::string TargetKey = utf8Path(TargetCanon);
                        if (ActiveCanonicalDirs.contains(TargetKey))
                        {
                            return std::unexpected(discoveryError(utf8Path(EntryPath), "symbolic link cycle detected while enumerating sources"));
                        }
                        if (IsSymlink)
                        {
                            // Reject symlink directory escaping package root if it creates a cycle or leaves package root unexpectedly?
                            // Per spec: "拒绝穿越包根的符号链接环". ActiveCanonicalDirs already catches any cycle even through parent dirs.
                        }
                        ActiveCanonicalDirs.insert(TargetKey);
                        auto SubStatus = Self(Self, EntryPath);
                        ActiveCanonicalDirs.erase(TargetKey);
                        INK_TRY(std::move(SubStatus));
                    }
                    else if (fs::is_regular_file(EntryPath, StatEc) && !StatEc)
                    {
                        if (EntryNameRes->ends_with(".ink"))
                        {
                            const fs::path RelToScan = EntryPath.lexically_relative(ScanRoot);
                            Found.emplace_back(utf8Path(RelToScan), utf8Path(EntryPath));
                        }
                    }
                }
                return {};
            };

            INK_TRY(Walk(Walk, ScanRoot));
            std::ranges::sort(Found, [](const auto& A, const auto& B)
                              {
                                  return A.first < B.first;
                              });
            std::vector<std::string> Out;
            Out.reserve(Found.size());
            for (auto& [Rel, Full] : Found)
            {
                (void)Rel;
                Out.push_back(std::move(Full));
            }
            return Out;
        }
    } // namespace

    std::expected<std::vector<std::string>, core::Diagnostic> ManifestLoader::discoverPackageSources(const PackageManifestSpec& Package, bool IsUnitTestBuild)
    {
        const fs::path PkgRoot = fromUtf8Path(Package.RootDir);
        const fs::path SrcRoot = (Package.SourceRootRelPath == ".") ? PkgRoot : (PkgRoot / fromUtf8Path(Package.SourceRootRelPath));
        const auto SrcSegs = splitSegments(Package.SourceRootRelPath);

        std::vector<std::vector<std::string>> Excluded;
        if (const auto* IntDir = std::get_if<std::string>(&Package.IntegrationTests))
        {
            Excluded.push_back(splitSegments(*IntDir));
        }
        if (const auto* UiDir = std::get_if<std::string>(&Package.UiTests))
        {
            Excluded.push_back(splitSegments(*UiDir));
        }

        if (Package.UnitTests.has_value())
        {
            const auto UnitSegs = splitSegments(*Package.UnitTests);
            if (!isStrictSubtreeBySegments(UnitSegs, SrcSegs))
            {
                return std::unexpected(discoveryError(*Package.UnitTests, "[package].unit-tests must be a strict subdirectory under [package].src-root '" + Package.SourceRootRelPath + "'"));
            }
            for (const auto& Excl : Excluded)
            {
                if (isSubtreeBySegments(UnitSegs, Excl) || isSubtreeBySegments(Excl, UnitSegs))
                {
                    return std::unexpected(discoveryError(*Package.UnitTests, "[package].unit-tests overlaps explicit integration or UI test directory"));
                }
            }
            if (!IsUnitTestBuild)
            {
                Excluded.push_back(UnitSegs);
            }
            else
            {
                const fs::path UnitPath = PkgRoot / fromUtf8Path(*Package.UnitTests);
                std::error_code Ec;
                if (!fs::exists(UnitPath, Ec) || Ec || !fs::is_directory(UnitPath, Ec) || Ec)
                {
                    return std::unexpected(discoveryError(utf8Path(UnitPath), "configured [package].unit-tests directory does not exist"));
                }
            }
        }

        return scanInkFilesRecursive(PkgRoot, SrcRoot, Excluded, true);
    }

    std::expected<std::vector<std::string>, core::Diagnostic> ManifestLoader::discoverIntegrationSources(const PackageManifestSpec& Package)
    {
        if (std::holds_alternative<DisabledTestRoot>(Package.IntegrationTests))
        {
            return std::vector<std::string>{};
        }
        const fs::path PkgRoot = fromUtf8Path(Package.RootDir);
        const bool IsExplicit = std::holds_alternative<std::string>(Package.IntegrationTests);
        const std::string RelDir = IsExplicit ? std::get<std::string>(Package.IntegrationTests) : std::string("tests");
        const fs::path IntRoot = (RelDir == ".") ? PkgRoot : (PkgRoot / fromUtf8Path(RelDir));
        return scanInkFilesRecursive(PkgRoot, IntRoot, {}, IsExplicit);
    }

    std::expected<std::vector<std::string>, core::Diagnostic> ManifestLoader::discoverUiSources(const PackageManifestSpec& Package)
    {
        if (std::holds_alternative<DisabledTestRoot>(Package.UiTests))
        {
            return std::vector<std::string>{};
        }
        const fs::path PkgRoot = fromUtf8Path(Package.RootDir);
        const bool IsExplicit = std::holds_alternative<std::string>(Package.UiTests);
        const std::string RelDir = IsExplicit ? std::get<std::string>(Package.UiTests) : std::string("ui");
        const fs::path UiRoot = (RelDir == ".") ? PkgRoot : (PkgRoot / fromUtf8Path(RelDir));
        return scanInkFilesRecursive(PkgRoot, UiRoot, {}, IsExplicit);
    }

    std::expected<std::vector<UiSourceGroup>, core::Diagnostic> PackageSourceDiscovery::groupUiSources(std::string_view OwnerPackageName, std::string_view UiRootDir, std::span<const std::string> UiSourceFiles)
    {
        (void)OwnerPackageName;
        const fs::path UiRoot = fromUtf8Path(UiRootDir);
        std::map<std::string, UiSourceGroup, std::less<>> GroupsByName;
        std::unordered_map<std::string, bool> GroupIsDir;

        for (const std::string& FilePath : UiSourceFiles)
        {
            const fs::path Full = fromUtf8Path(FilePath);
            const fs::path Rel = Full.lexically_relative(UiRoot);
            const auto Segs = splitSegments(utf8Path(Rel));
            INK_RETURN_UNEXPECTED_IF(Segs.empty(), discoveryError(FilePath, "UI source file is outside UI root directory"));

            const bool IsSingleTopLevelFile = (Segs.size() == 1U);
            std::string GroupName;
            std::string GroupRootDir;
            if (IsSingleTopLevelFile)
            {
                const std::string& FileName = Segs.front();
                INK_RETURN_UNEXPECTED_IF(!FileName.ends_with(".ink") || FileName.size() <= 4U, discoveryError(FilePath, "invalid UI source file name"));
                GroupName = FileName.substr(0U, FileName.size() - 4U);
                GroupRootDir = utf8Path(UiRoot);
            }
            else
            {
                GroupName = Segs.front();
                GroupRootDir = utf8Path(UiRoot / fromUtf8Path(GroupName));
            }

            if (isReservedStdPackageName(GroupName))
            {
                return std::unexpected(discoveryError(FilePath, "UI test group name '" + GroupName + "' uses reserved standard library prefix"));
            }
            auto Norm = normalizeWorkspaceKey(GroupName, false);
            if (!Norm || *Norm != GroupName || *Norm == core::DirectoryModuleName)
            {
                return std::unexpected(discoveryError(FilePath, "invalid UI test group name '" + GroupName + "': must be a canonical NFC identifier segment"));
            }

            auto It = GroupsByName.find(GroupName);
            if (It == GroupsByName.end())
            {
                UiSourceGroup Grp;
                Grp.PackageName = GroupName;
                Grp.RootDir = GroupRootDir;
                Grp.SourceFiles.push_back(FilePath);
                GroupsByName.emplace(GroupName, std::move(Grp));
                GroupIsDir.emplace(GroupName, !IsSingleTopLevelFile);
            }
            else
            {
                if (GroupIsDir[GroupName] != !IsSingleTopLevelFile || IsSingleTopLevelFile)
                {
                    return std::unexpected(discoveryError(FilePath, "duplicate UI test group name '" + GroupName + "' (conflict between file and directory group)"));
                }
                It->second.SourceFiles.push_back(FilePath);
            }
        }

        std::vector<UiSourceGroup> Out;
        Out.reserve(GroupsByName.size());
        for (auto& [Name, Grp] : GroupsByName)
        {
            (void)Name;
            std::ranges::sort(Grp.SourceFiles);
            Out.push_back(std::move(Grp));
        }
        return Out;
    }

    std::expected<PackageSourceDiscoveryResult, core::Diagnostic> PackageSourceDiscovery::discoverAllForPackage(const PackageManifestSpec& Package, bool IsUnitTestBuild, bool DiscoverIntegration, bool DiscoverUi)
    {
        PackageSourceDiscoveryResult Result;
        INK_TRY_ASSIGN(Result.SourceFiles, ManifestLoader::discoverPackageSources(Package, IsUnitTestBuild));

        const fs::path PkgRoot = fromUtf8Path(Package.RootDir);
        if (DiscoverIntegration && !std::holds_alternative<DisabledTestRoot>(Package.IntegrationTests))
        {
            const std::string RelDir = std::holds_alternative<std::string>(Package.IntegrationTests) ? std::get<std::string>(Package.IntegrationTests) : std::string("tests");
            INK_TRY_ASSIGN(Result.IntegrationSourceFiles, ManifestLoader::discoverIntegrationSources(Package));
            if (!Result.IntegrationSourceFiles.empty() || std::holds_alternative<std::string>(Package.IntegrationTests))
            {
                const fs::path IntRoot = (RelDir == ".") ? PkgRoot : (PkgRoot / fromUtf8Path(RelDir));
                Result.IntegrationRootDir = utf8Path(IntRoot);
            }
        }

        if (DiscoverUi && !std::holds_alternative<DisabledTestRoot>(Package.UiTests))
        {
            const std::string RelDir = std::holds_alternative<std::string>(Package.UiTests) ? std::get<std::string>(Package.UiTests) : std::string("ui");
            INK_TRY_ASSIGN(Result.UiSourceFiles, ManifestLoader::discoverUiSources(Package));
            if (!Result.UiSourceFiles.empty() || std::holds_alternative<std::string>(Package.UiTests))
            {
                const fs::path UiRoot = (RelDir == ".") ? PkgRoot : (PkgRoot / fromUtf8Path(RelDir));
                Result.UiRootDir = utf8Path(UiRoot);
                INK_TRY_ASSIGN(Result.UiGroups, groupUiSources(Package.Name, *Result.UiRootDir, Result.UiSourceFiles));
            }
        }

        // Check logical path overlap between SourceFiles, IntegrationSourceFiles, and UiSourceFiles.
        std::unordered_map<std::string, std::string> SeenPathToRoot;
        const auto RegisterSet = [&](std::span<const std::string> Files, std::string_view RootLabel) -> std::expected<void, core::Diagnostic>
        {
            for (const std::string& File : Files)
            {
                std::error_code Ec;
                const fs::path Norm = fs::weakly_canonical(fromUtf8Path(File), Ec);
                const std::string Key = Ec ? File : utf8Path(Norm);
                const auto [It, Inserted] = SeenPathToRoot.emplace(Key, std::string(RootLabel));
                if (!Inserted)
                {
                    return std::unexpected(discoveryError(File, "source file belongs to overlapping roots '" + It->second + "' and '" + std::string(RootLabel) + "'"));
                }
            }
            return {};
        };
        INK_TRY(RegisterSet(Result.SourceFiles, "package sources"));
        INK_TRY(RegisterSet(Result.IntegrationSourceFiles, "integration-tests"));
        INK_TRY(RegisterSet(Result.UiSourceFiles, "ui-tests"));

        return Result;
    }

    std::expected<void, core::Diagnostic> PackageSourceDiscovery::verifyCrossPackagePhysicalIdentity(std::span<const PhysicalSourceEntry> Entries)
    {
        std::vector<PhysicalSourceEntry> Sorted(Entries.begin(), Entries.end());
        std::ranges::sort(Sorted, [](const PhysicalSourceEntry& A, const PhysicalSourceEntry& B)
                          {
                              if (A.OwnerLabel != B.OwnerLabel)
                              {
                                  return A.OwnerLabel < B.OwnerLabel;
                              }
                              if (A.CanonicalModulePath != B.CanonicalModulePath)
                              {
                                  return A.CanonicalModulePath < B.CanonicalModulePath;
                              }
                              return A.PhysicalPath < B.PhysicalPath;
                          });

        core::PhysicalFileSet PhysicalSet;
        std::vector<const PhysicalSourceEntry*> Accepted;
        Accepted.reserve(Sorted.size());
        for (const auto& Entry : Sorted)
        {
            const fs::path Path = fromUtf8Path(Entry.PhysicalPath);
            auto Inserted = PhysicalSet.insert(Path);
            if (!Inserted)
            {
                return std::unexpected(discoveryError(Entry.PhysicalPath, "failed to query physical file identity: " + Inserted.error().message()));
            }
            if (!*Inserted)
            {
                std::string FirstOwner;
                std::error_code Ec;
                for (const auto* Prev : Accepted)
                {
                    Ec.clear();
                    if (fs::equivalent(fromUtf8Path(Prev->PhysicalPath), Path, Ec) && !Ec)
                    {
                        FirstOwner = Prev->CanonicalModulePath + " (" + Prev->PhysicalPath + ")";
                        break;
                    }
                }
                const std::string Detail = FirstOwner.empty() ? Entry.PhysicalPath : (Entry.PhysicalPath + " aliases " + FirstOwner);
                return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::SemaModulePhysicalFileAlias>({}, Entry.CanonicalModulePath, Detail));
            }
            Accepted.push_back(&Entry);
        }
        return {};
    }
} // namespace ink::toolchain::workspace
