#include "ink/toolchain/workspace/workspace_commands.h"

#include "ink/core/diagnostic/diagnostic_builder.h"
#include "ink/core/name/module_names.h"
#include "ink/core/support/env.h"
#include "ink/core/support/expected.h"
#include "ink/core/support/file_io.h"
#include "ink/core/support/file_update.h"
#include "ink/core/support/macro_utils.h"
#include "ink/core/support/native_path.h"
#include "ink/toolchain/formats/json_mini.h"
#include "ink/toolchain/formats/toml_codec.h"
#include "ink/toolchain/workspace/manifest.h"
#include "ink/toolchain/workspace/source_discovery.h"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <unordered_map>
#include <unordered_set>

namespace ink::toolchain::workspace
{
    namespace
    {
        namespace fs = std::filesystem;

        std::string utf8ForwardPath(const fs::path& Path)
        {
            return core::normalizeForwardSlashes(driver::pathToUtf8(Path));
        }

        bool isPathInside(const fs::path& Child, const fs::path& Parent)
        {
            const auto Rel = Child.lexically_relative(Parent);
            return !Rel.empty() && *Rel.begin() != "..";
        }
    } // namespace

    std::expected<NewPackageResult, core::Diagnostic> createPackageScaffold(const NewPackageOptions& Options)
    {
        const std::string_view DirText = Options.TargetDirArg.has_value() ? std::string_view(*Options.TargetDirArg) : std::string_view(Options.WorkingDirectory);
        const auto DirOpt = core::pathFromUtf8(DirText);
        if (!DirOpt || DirOpt->empty())
        {
            return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::WorkspaceCacheIoFailed>({}, std::string(DirText), "invalid UTF-8 package directory path"));
        }
        const fs::path& Dir = *DirOpt;
        std::error_code Ec;
        if (!Options.IsInit && fs::exists(Dir, Ec) && !Ec)
        {
            return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::WorkspaceCacheIoFailed>({}, utf8ForwardPath(Dir), "destination directory already exists (use 'ink init' for existing directories)"));
        }
        const std::string PkgName = Options.ExplicitName.value_or(utf8ForwardPath(fs::absolute(Dir, Ec).lexically_normal().filename()));
        const auto NormName = normalizeWorkspaceKey(PkgName, false);
        if (!NormName || *NormName != PkgName || isReservedStdPackageName(PkgName))
        {
            return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::WorkspaceManifestParseFailed>({}, utf8ForwardPath(Dir / core::ManifestFileName), "invalid package name '" + PkgName + "'"));
        }

        fs::create_directories(Dir / "src", Ec);
        if (Ec)
        {
            return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::WorkspaceCacheIoFailed>({}, utf8ForwardPath(Dir), "failed to create package directory: " + Ec.message()));
        }

        const fs::path ManifestPath = Dir / core::ManifestFileName;
        if (fs::exists(ManifestPath, Ec) && !Ec)
        {
            return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::WorkspaceCacheIoFailed>({}, utf8ForwardPath(ManifestPath), "ink.toml already exists"));
        }

        const auto WriteNew = [&](const fs::path& Path, std::string_view Content, bool KeepExisting) -> std::expected<void, core::Diagnostic>
        {
            if (KeepExisting && fs::exists(Path, Ec))
            {
                return {};
            }
            std::ofstream Out(Path, std::ios::binary | std::ios::noreplace);
            Out.write(Content.data(), static_cast<std::streamsize>(Content.size()));
            Out.close();
            if (!Out.good())
            {
                return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::WorkspaceCacheIoFailed>({}, utf8ForwardPath(Path), "could not create or finish writing package file"));
            }
            return {};
        };

        const std::string Mod = Options.IsBin ? "func main() -> i32 {\n    return 0;\n}\n" : "public func answer() -> i32 {\n    return 42;\n}\n";
        std::ostringstream Manifest;
        Manifest << "[package]\nname = " << formats::formatCanonicalTomlString(PkgName) << "\nversion = " << formats::formatCanonicalTomlString(core::DefaultPackageSemVer) << "\nkind = \"" << (Options.IsBin ? "bin" : "lib") << "\"\n";
        if (Options.NoCore)
        {
            Manifest << "no-core = true\n";
        }
        INK_TRY(WriteNew(Dir / "src" / core::DirectoryModuleFile, Mod, true));
        if (Options.Vcs == "git")
        {
            INK_TRY(WriteNew(Dir / ".gitignore", "/target/\n", true));
        }
        INK_TRY(WriteNew(ManifestPath, Manifest.str(), false));
        return NewPackageResult{PkgName, utf8ForwardPath(Dir), Options.IsBin};
    }

    std::expected<std::string, core::Diagnostic> formatDependencyTree(const WorkspaceGraph& Graph, const DepTreeOptions& Options)
    {
        std::vector<std::size_t> IncomingCounts(Graph.Nodes.size(), 0U);
        std::unordered_map<std::string, std::size_t> NameCounts;
        for (const auto& Node : Graph.Nodes)
        {
            ++NameCounts[Node.Manifest.Name];
            for (const std::uint32_t DepIdx : Node.DirectDepIndices)
            {
                if (DepIdx < IncomingCounts.size())
                {
                    ++IncomingCounts[DepIdx];
                }
            }
        }
        auto IsDuplicateOrShared = [&](std::uint32_t Idx) -> bool
        {
            const auto& N = Graph.Nodes[Idx];
            const auto NameIt = NameCounts.find(N.Manifest.Name);
            const bool MultiVersion = (NameIt != NameCounts.end() && NameIt->second > 1U);
            return MultiVersion || IncomingCounts[Idx] > 1U;
        };

        if (Options.JsonFormat)
        {
            formats::JsonArray Packages;
            for (std::size_t I = 0U; I < Graph.Nodes.size(); ++I)
            {
                if (Options.Duplicates && !IsDuplicateOrShared(static_cast<std::uint32_t>(I)))
                {
                    continue;
                }
                const auto& N = Graph.Nodes[I];
                formats::JsonArray Deps;
                Deps.reserve(N.DirectDepIndices.size());
                for (const std::uint32_t DepIdx : N.DirectDepIndices)
                {
                    Deps.push_back(formats::JsonValue{Graph.Nodes[DepIdx].Manifest.Name});
                }
                formats::JsonObject Entry;
                Entry.emplace("name", formats::JsonValue{N.Manifest.Name});
                Entry.emplace("version", formats::JsonValue{N.Manifest.Version.toString()});
                Entry.emplace("deps", formats::JsonValue{std::move(Deps)});
                Packages.push_back(formats::JsonValue{std::move(Entry)});
            }
            formats::JsonObject Root;
            Root.emplace("packages", formats::JsonValue{std::move(Packages)});
            return formats::serializeJson(formats::JsonValue{std::move(Root)}, false);
        }

        std::ostringstream Os;
        auto PrintRev = [&](const auto& Self, std::uint32_t Idx, std::size_t Depth) -> void
        {
            Os << std::string(Depth * 2U, ' ') << Graph.Nodes[Idx].Manifest.Name << " " << Graph.Nodes[Idx].Manifest.Version.toString() << "\n";
            if (Options.MaxDepth.has_value() && Depth >= *Options.MaxDepth)
            {
                return;
            }
            for (const auto& Candidate : Graph.Nodes)
            {
                if (std::ranges::contains(Candidate.DirectDepIndices, Idx))
                {
                    Self(Self, Candidate.NodeIndex, Depth + 1U);
                }
            }
        };

        if (Options.InvertPackage.has_value())
        {
            const auto StartOpt = Graph.findNode(*Options.InvertPackage);
            if (!StartOpt.has_value())
            {
                return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::WorkspaceDependencyResolutionFailed>({}, *Options.InvertPackage, "package not found in workspace graph"));
            }
            PrintRev(PrintRev, *StartOpt, 0U);
        }
        else if (Options.Duplicates)
        {
            for (std::size_t I = 0U; I < Graph.Nodes.size(); ++I)
            {
                if (IsDuplicateOrShared(static_cast<std::uint32_t>(I)))
                {
                    PrintRev(PrintRev, static_cast<std::uint32_t>(I), 0U);
                }
            }
        }
        else
        {
            auto PrintFwd = [&](const auto& Self, std::uint32_t Idx, std::size_t Depth) -> void
            {
                const auto& N = Graph.Nodes[Idx];
                Os << std::string(Depth * 2U, ' ') << N.Manifest.Name << " " << N.Manifest.Version.toString();
                if (N.isPrebuilt())
                {
                    Os << " (prebuilt)";
                }
                Os << "\n";
                if (Options.MaxDepth.has_value() && Depth >= *Options.MaxDepth)
                {
                    return;
                }
                for (const std::uint32_t DepIdx : N.DirectDepIndices)
                {
                    Self(Self, DepIdx, Depth + 1U);
                }
            };
            for (const std::uint32_t RootIdx : Graph.SelectedRootIndices)
            {
                PrintFwd(PrintFwd, RootIdx, 0U);
            }
        }

        std::string Text = std::move(Os).str();
        if (!Text.empty() && Text.back() == '\n')
        {
            Text.pop_back();
        }
        return Text;
    }

    std::expected<ManifestDepEditResult, core::Diagnostic> editManifestDependency(const ManifestDepEditOptions& Options)
    {
        std::string ManifestPath;
        if (Options.ExplicitManifestPath.has_value())
        {
            ManifestPath = *Options.ExplicitManifestPath;
        }
        else
        {
            INK_TRY_ASSIGN(const auto RootDir, ManifestLoader::discoverWorkspaceRoot(Options.WorkingDirectory));
            const auto RootPath = core::pathFromUtf8(RootDir);
            if (!RootPath || RootPath->empty())
            {
                return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::WorkspaceManifestParseFailed>({}, RootDir, "invalid UTF-8 workspace directory path"));
            }
            ManifestPath = utf8ForwardPath(*RootPath / core::ManifestFileName);
        }

        const auto NativeManifestOpt = core::pathFromUtf8(ManifestPath);
        if (!NativeManifestOpt || NativeManifestOpt->empty())
        {
            return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::WorkspaceManifestParseFailed>({}, ManifestPath, "invalid UTF-8 manifest path"));
        }
        const fs::path& NativeManifest = *NativeManifestOpt;
        auto OriginalRes = core::readFileText(NativeManifest);
        if (!OriginalRes)
        {
            return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::WorkspaceManifestParseFailed>({}, ManifestPath, "unable to open manifest"));
        }
        const std::string& Original = *OriginalRes;
        auto ParsedDoc = formats::parseToml(Original);
        if (!ParsedDoc)
        {
            return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::WorkspaceManifestParseFailed>({}, ManifestPath, ParsedDoc.error().Message));
        }
        formats::TomlTable& Root = *ParsedDoc;
        const std::string SectionKey = Options.IsDev ? "dev-dependencies" : "dependencies";
        const std::string SectionHeader = "[" + SectionKey + "]";

        if (!Options.IsRemove)
        {
            formats::TomlTable SpecTable;
            auto PutString = [&](std::string_view Key, std::string_view Val)
            {
                formats::TomlValue V;
                V.Storage = std::string(Val);
                SpecTable.insert_or_assign(std::string(Key), std::move(V));
            };
            auto PutBool = [&](std::string_view Key, bool Val)
            {
                formats::TomlValue V;
                V.Storage = Val;
                SpecTable.insert_or_assign(std::string(Key), std::move(V));
            };
            if (Options.LocalPath.has_value())
            {
                PutString("path", *Options.LocalPath);
            }
            else if (Options.GitUrl.has_value())
            {
                PutString("git", *Options.GitUrl);
                if (Options.GitRev.has_value())
                {
                    PutString("rev", *Options.GitRev);
                }
            }
            else if (Options.MetaPath.has_value())
            {
                PutString("meta", *Options.MetaPath);
            }
            else if (Options.IndexPath.has_value())
            {
                PutString("index", *Options.IndexPath);
            }
            else if (Options.Sysroot)
            {
                PutBool("sysroot", true);
            }
            if (Options.VersionReq.has_value())
            {
                PutString("version", *Options.VersionReq);
            }
            if (Options.NoDefaultFeatures)
            {
                PutBool("default-features", false);
            }
            if (!Options.Features.empty())
            {
                formats::TomlArray Arr;
                Arr.reserve(Options.Features.size());
                for (const std::string& Feat : Options.Features)
                {
                    formats::TomlValue FVal;
                    FVal.Storage = Feat;
                    Arr.push_back(std::move(FVal));
                }
                formats::TomlValue V;
                V.Storage = std::move(Arr);
                SpecTable.insert_or_assign("features", std::move(V));
            }

            auto SecIt = Root.find(SectionKey);
            if (SecIt == Root.end())
            {
                formats::TomlValue SecVal;
                SecVal.Storage = formats::TomlTable{};
                SecIt = Root.emplace(SectionKey, std::move(SecVal)).first;
            }
            if (!SecIt->second.isTable())
            {
                return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::WorkspaceManifestParseFailed>({}, ManifestPath, SectionHeader + " must be a TOML table"));
            }
            formats::TomlValue EntryVal;
            EntryVal.Storage = std::move(SpecTable);
            EntryVal.IsInlineTable = true;
            SecIt->second.asTableMut()->insert_or_assign(Options.PackageName, std::move(EntryVal));
        }
        else
        {
            auto SecIt = Root.find(SectionKey);
            if (SecIt == Root.end() || !SecIt->second.isTable() || SecIt->second.asTableMut()->erase(Options.PackageName) == 0U)
            {
                return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::WorkspaceDependencyResolutionFailed>({}, Options.PackageName, "dependency not found in " + SectionHeader));
            }
        }

        const std::string Updated = formats::serializeToml(Root);

        std::error_code CanonEc;
        const fs::path CanonicalManifest = fs::weakly_canonical(NativeManifest, CanonEc);
        const std::string CanonicalManifestKey = CanonEc ? utf8ForwardPath(NativeManifest.lexically_normal()) : utf8ForwardPath(CanonicalManifest);

        BuildPlanOptions Plan;
        Plan.ExplicitManifestPath = ManifestPath;
        Plan.ExecutablePath = Options.ExecutablePath;
        Plan.ManifestContentOverrides.emplace(CanonicalManifestKey, Updated);
        if (Options.DryRun)
        {
            Plan.WriteLockfile = false;
            Plan.CommitManifestOverrides = false;
        }
        auto Resolved = WorkspaceResolver::resolve(Options.WorkingDirectory, Plan);
        if (!Resolved)
        {
            return std::unexpected(std::move(Resolved.error()));
        }
        return ManifestDepEditResult{std::move(ManifestPath), Options.DryRun};
    }

    std::expected<VendorResult, core::Diagnostic> vendorWorkspacePackages(const WorkspaceGraph& Graph, const VendorOptions& Options)
    {
        const auto FailVendor = [&](const std::string& Message) -> std::expected<VendorResult, core::Diagnostic>
        {
            return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::WorkspaceCacheIoFailed>({}, Options.VendorDir, Message));
        };

        std::error_code Ec;
        const auto Requested = core::pathFromUtf8(Options.VendorDir);
        if (!Requested || Requested->empty() || fs::is_symlink(*Requested, Ec))
        {
            return FailVendor("expected a vendor directory, not a symbolic link");
        }
        const auto OutDir = fs::weakly_canonical(fs::absolute(*Requested, Ec), Ec);
        if (Ec || OutDir.empty() || OutDir == OutDir.root_path())
        {
            return FailVendor("unable to select vendor directory");
        }
        const auto Root = fs::weakly_canonical(core::validatedPath(Graph.RootSpec.WorkspaceRootDir), Ec);
        if (Ec || isPathInside(Root, OutDir))
        {
            return FailVendor("destination overlaps workspace root");
        }
        const bool Exists = fs::exists(OutDir, Ec);
        if (Ec || (Exists && (!fs::is_directory(OutDir, Ec) || Ec)))
        {
            return FailVendor("cannot inspect destination directory");
        }
        constexpr const char* Marker = ".ink-vendor";
        if (Exists && !Options.NoDelete && !fs::is_empty(OutDir, Ec))
        {
            std::ifstream Owner(OutDir / Marker, std::ios::binary);
            std::string OwnerPath;
            if (!std::getline(Owner, OwnerPath) || OwnerPath != utf8ForwardPath(Root))
            {
                return FailVendor("existing directory is not managed by this workspace");
            }
        }
        fs::create_directories(OutDir.parent_path(), Ec);
        if (Ec)
        {
            return FailVendor(Ec.message());
        }
        auto Stage = core::createSiblingStage(OutDir);
        if (!Stage)
        {
            return FailVendor(Stage.error().message());
        }
        const fs::path Next = *Stage / "next";
        const auto Discard = [&](const std::string& Reason) -> std::expected<VendorResult, core::Diagnostic>
        {
            std::error_code Ignored;
            fs::remove_all(*Stage, Ignored);
            return FailVendor(Reason);
        };
        fs::create_directory(Next, Ec);
        if (!Ec && Exists && Options.NoDelete)
        {
            fs::copy(OutDir, Next, fs::copy_options::recursive | fs::copy_options::copy_symlinks, Ec);
        }
        if (Ec)
        {
            return Discard(Ec.message());
        }
        std::unordered_set<std::string> WorkspaceMemberDirs;
        {
            const auto AddMemberDir = [&](const fs::path& P)
            {
                std::error_code MemEc;
                const fs::path Canon = fs::weakly_canonical(P, MemEc);
                WorkspaceMemberDirs.insert(utf8ForwardPath(MemEc ? P.lexically_normal() : Canon));
            };
            if (Graph.RootSpec.RootPackage.has_value())
            {
                AddMemberDir(core::validatedPath(Graph.RootSpec.RootPackage->RootDir));
            }
            for (const std::string& RelMember : Graph.RootSpec.MemberRelativeDirs)
            {
                if (auto Parsed = core::pathFromUtf8(RelMember); Parsed && !Parsed->empty())
                {
                    AddMemberDir(Root / *Parsed);
                }
            }
        }
        std::size_t Count = 0U;
        for (const auto& Node : Graph.Nodes)
        {
            if (Node.IsSelectedRoot || Node.Origin == PackageOriginKind::Sysroot)
            {
                continue;
            }
            if (!Node.isPrebuilt())
            {
                std::error_code NodeEc;
                const fs::path NodeCanon = fs::weakly_canonical(core::validatedPath(Node.Manifest.RootDir), NodeEc);
                if (WorkspaceMemberDirs.contains(utf8ForwardPath(NodeEc ? core::validatedPath(Node.Manifest.RootDir).lexically_normal() : NodeCanon)))
                {
                    continue;
                }
            }
            const fs::path Dest = Next / core::validatedPath(Node.Manifest.Name);
            const auto Input = core::pathFromUtf8(Node.PrebuiltInkMetaPath.value_or(Node.Manifest.RootDir));
            if (!Input || Input->empty())
            {
                return Discard("invalid dependency path");
            }
            const auto Source = fs::weakly_canonical(*Input, Ec);
            if (Ec || Source.empty() || isPathInside(OutDir, Source) || isPathInside(Source, OutDir) || Dest.parent_path() != Next)
            {
                return Discard("overlapping or invalid vendor inputs");
            }
            const bool Merge = Exists && Options.NoDelete && fs::exists(Dest, Ec);
            if (Ec)
            {
                return Discard(Ec.message());
            }
            if (Merge)
            {
                if (fs::is_symlink(Dest, Ec) || Ec || !fs::is_directory(Dest, Ec))
                {
                    return Discard("cannot merge a non-directory package");
                }
                fs::remove_all(Dest, Ec);
                if (Ec)
                {
                    return Discard(Ec.message());
                }
            }
            fs::create_directory(Dest, Ec);
            if (!Ec && !Node.isPrebuilt())
            {
                fs::copy(Source, Dest, fs::copy_options::recursive | fs::copy_options::copy_symlinks, Ec);
            }
            else if (!Ec)
            {
                fs::copy_file(Source, Dest / Source.filename(), Ec);
                for (const auto& Companion : Node.PrebuiltCompanionPaths)
                {
                    if (Ec)
                    {
                        break;
                    }
                    const auto Path = core::pathFromUtf8(Companion);
                    if (!Path || Path->empty())
                    {
                        return Discard("invalid companion path");
                    }
                    fs::copy_file(*Path, Dest / Path->filename(), Ec);
                }
            }
            if (Ec)
            {
                return Discard(Ec.message());
            }
            if (Merge)
            {
                const auto Old = OutDir / Dest.filename();
                fs::recursive_directory_iterator It(Old, Ec);
                const fs::recursive_directory_iterator End;
                while (!Ec && It != End)
                {
                    const auto Target = Dest / It->path().lexically_relative(Old);
                    const auto Status = fs::symlink_status(Target, Ec);
                    if (Status.type() == fs::file_type::not_found)
                    {
                        Ec.clear();
                        fs::copy(It->path(), Target, fs::copy_options::recursive | fs::copy_options::copy_symlinks, Ec);
                        It.disable_recursion_pending();
                    }
                    else if (fs::is_symlink(Status) || !fs::is_directory(Status))
                    {
                        It.disable_recursion_pending();
                    }
                    if (!Ec)
                    {
                        It.increment(Ec);
                    }
                }
                if (Ec)
                {
                    return Discard(Ec.message());
                }
            }
            ++Count;
        }
        if (!Options.NoDelete || !Exists)
        {
            std::ofstream Owner(Next / Marker, std::ios::binary | std::ios::noreplace);
            Owner << utf8ForwardPath(Root) << "\n";
            Owner.close();
            if (!Owner.good())
            {
                return Discard("failed to record vendor directory owner");
            }
        }
        if (auto Published = core::publishStagedDirectory(*Stage, OutDir, Exists); !Published)
        {
            return FailVendor(Published.error());
        }
        const std::string OutUtf8 = utf8ForwardPath(OutDir);
        const std::string RelVendor = LockfileManager::formatRelativeLocator(OutUtf8, utf8ForwardPath(Root));
        const std::string Snippet = "# Offline vendor configuration:\n# Pass --vendor-dir " + formats::formatCanonicalTomlString(RelVendor) + " --offline (or configure workspace vendor path):\n[workspace.vendor]\ndir = " + formats::formatCanonicalTomlString(RelVendor) + "\n";
        return VendorResult{Count, OutUtf8, Snippet};
    }

    std::expected<std::vector<std::string>, core::Diagnostic> collectWorkspaceFormatFiles(std::string_view WorkingDirectory, std::span<const std::string> SelectedPackages)
    {
        std::vector<std::string> Files;
        auto RootDir = ManifestLoader::discoverWorkspaceRoot(WorkingDirectory);
        if (!RootDir.has_value())
        {
            return Files;
        }
        auto WsSpec = ManifestLoader::loadWorkspaceManifest(utf8ForwardPath(core::validatedPath(*RootDir) / core::ManifestFileName));
        if (!WsSpec.has_value())
        {
            return Files;
        }
        std::vector<std::string> MemberRoots;
        if (!WsSpec->MemberRelativeDirs.empty())
        {
            for (const auto& MemberRel : WsSpec->MemberRelativeDirs)
            {
                const auto Relative = core::pathFromUtf8(MemberRel);
                if (!Relative)
                {
                    return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverInvalidArgument>({}, "--workspace", "invalid member path"));
                }
                MemberRoots.push_back(utf8ForwardPath((core::validatedPath(*RootDir) / *Relative).lexically_normal()));
            }
        }
        else if (WsSpec->RootPackage.has_value())
        {
            MemberRoots.push_back(*RootDir);
        }

        for (const auto& MemberDir : MemberRoots)
        {
            auto PkgRes = ManifestLoader::loadPackageManifest(utf8ForwardPath(core::validatedPath(MemberDir) / core::ManifestFileName), &*WsSpec);
            if (!PkgRes)
            {
                continue;
            }
            if (!SelectedPackages.empty() && !std::ranges::contains(SelectedPackages, PkgRes->Name))
            {
                continue;
            }
            auto Disc = PackageSourceDiscovery::discoverAllForPackage(*PkgRes, true, true, false);
            if (!Disc)
            {
                continue;
            }
            for (const auto& Src : Disc->SourceFiles)
            {
                Files.push_back(Src);
            }
            for (const auto& TestFile : Disc->IntegrationSourceFiles)
            {
                Files.push_back(TestFile);
            }
        }
        return Files;
    }
} // namespace ink::toolchain::workspace
