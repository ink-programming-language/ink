#include "ink/toolchain/workspace/manifest.h"

#include "ink/core/diagnostic/diagnostic_builder.h"
#include "ink/core/name/module_names.h"
#include "ink/core/support/macro_utils.h"
#include "ink/core/support/native_path.h"
#include "ink/core/support/unicode.h"
#include "toml_codec.h"

#include <utf8proc.h>

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <set>
#include <sstream>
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

        std::expected<std::string, core::Diagnostic> readManifestBytes(std::string_view PathText)
        {
            const fs::path Native = fromUtf8Path(PathText);
            std::error_code Ec;
            const auto Size = fs::file_size(Native, Ec);
            INK_RETURN_UNEXPECTED_IF(Ec, core::makeDiagnostic<core::DiagnosticKind::WorkspaceManifestParseFailed>({}, std::string(PathText), "unable to inspect manifest file: " + Ec.message()));
            std::ifstream In(Native, std::ios::binary);
            INK_RETURN_UNEXPECTED_IF(!In.is_open(), core::makeDiagnostic<core::DiagnosticKind::WorkspaceManifestParseFailed>({}, std::string(PathText), "unable to open manifest file"));
            std::string Content(static_cast<std::size_t>(Size), '\0');
            if (Size > 0U)
            {
                In.read(Content.data(), static_cast<std::streamsize>(Size));
                INK_RETURN_UNEXPECTED_IF(!In.good() || static_cast<std::uintmax_t>(In.gcount()) != Size, core::makeDiagnostic<core::DiagnosticKind::WorkspaceManifestParseFailed>({}, std::string(PathText), "incomplete manifest read"));
            }
            return Content;
        }

        core::Diagnostic manifestError(std::string_view ManifestPath, std::string Reason)
        {
            return core::makeDiagnostic<core::DiagnosticKind::WorkspaceManifestParseFailed>({}, std::string(ManifestPath), std::move(Reason));
        }

        std::expected<std::string, std::string> normalizeRelativeDirPath(std::string_view Raw)
        {
            if (Raw.empty())
            {
                return std::unexpected("directory path cannot be empty");
            }
            std::string Clean = toForwardSlashes(std::string(Raw));
            const fs::path P = fromUtf8Path(Clean).lexically_normal();
            if (P.is_absolute())
            {
                return std::unexpected("expected relative directory path, got '" + std::string(Raw) + "'");
            }
            std::string Norm = utf8Path(P);
            while (Norm.size() > 1U && Norm.back() == '/')
            {
                Norm.pop_back();
            }
            if (Norm.empty() || Norm == ".")
            {
                return std::string(".");
            }
            if (Norm == ".." || Norm.starts_with("../"))
            {
                return std::unexpected("relative directory path '" + std::string(Raw) + "' escapes parent root");
            }
            return Norm;
        }

        bool isHttpUrl(std::string_view Text) noexcept
        {
            return Text.starts_with("http://") || Text.starts_with("https://");
        }

        std::string resolveRelativeToDir(std::string_view BaseDir, std::string_view RelativeOrAbs)
        {
            if (RelativeOrAbs.empty() || isHttpUrl(RelativeOrAbs))
            {
                return std::string(RelativeOrAbs);
            }
            const fs::path P = fromUtf8Path(RelativeOrAbs);
            if (P.is_absolute())
            {
                std::error_code Ec;
                const fs::path Norm = fs::weakly_canonical(P, Ec);
                return Ec ? utf8Path(P.lexically_normal()) : utf8Path(Norm);
            }
            const fs::path Joined = fromUtf8Path(BaseDir) / P;
            std::error_code Ec;
            const fs::path Norm = fs::weakly_canonical(Joined, Ec);
            return Ec ? utf8Path(Joined.lexically_normal()) : utf8Path(Norm);
        }

        std::expected<void, core::Diagnostic> checkAllowedKeys(const detail::TomlTable& Table, std::initializer_list<std::string_view> Allowed, std::string_view ManifestPath, std::string_view SectionName)
        {
            for (const auto& [Key, Val] : Table)
            {
                (void)Val;
                const bool Found = std::ranges::any_of(Allowed, [&](std::string_view Item)
                                                       {
                                                           return Item == Key;
                                                       });
                if (!Found)
                {
                    return std::unexpected(manifestError(ManifestPath, "unknown key '" + Key + "' in section [" + std::string(SectionName) + "]"));
                }
            }
            return {};
        }

        struct RawProfileDecl
        {
                std::string Name;
                std::optional<std::string> Inherits;
                ProfileOverrides Overrides;
        };

        std::expected<RawProfileDecl, core::Diagnostic> parseRawProfile(std::string_view Name, const detail::TomlTable& Table, std::string_view ManifestPath)
        {
            INK_TRY(checkAllowedKeys(Table, {"inherits", "build-mode", "opt-level", "debug-info", "reloc-model", "code-model", "strip"}, ManifestPath, "profile." + std::string(Name)));
            RawProfileDecl Decl;
            Decl.Name = std::string(Name);
            if (const auto It = Table.find("inherits"); It != Table.end())
            {
                const auto* Str = It->second.asString();
                INK_RETURN_UNEXPECTED_IF(Str == nullptr || Str->empty(), manifestError(ManifestPath, "profile." + Decl.Name + ".inherits must be a non-empty string"));
                Decl.Inherits = *Str;
            }
            if (const auto It = Table.find("build-mode"); It != Table.end())
            {
                const auto* Str = It->second.asString();
                const auto Parsed = Str != nullptr ? driver::parseDriverBuildMode(*Str) : std::nullopt;
                INK_RETURN_UNEXPECTED_IF(!Parsed.has_value(), manifestError(ManifestPath, "invalid profile." + Decl.Name + ".build-mode (expected 'debug' or 'release')"));
                Decl.Overrides.BuildModeValue = *Parsed;
            }
            if (const auto It = Table.find("opt-level"); It != Table.end())
            {
                std::optional<codegen::CodeGenOptLevel> Parsed;
                if (const auto* Num = It->second.asInteger())
                {
                    if (*Num >= 0 && *Num <= 3)
                    {
                        Parsed = codegen::parseCodeGenOptLevel("O" + std::to_string(*Num));
                    }
                }
                else if (const auto* Str = It->second.asString())
                {
                    Parsed = codegen::parseCodeGenOptLevel(*Str);
                    if (!Parsed.has_value() && Str->size() == 1U && (*Str)[0] >= '0' && (*Str)[0] <= '3')
                    {
                        Parsed = codegen::parseCodeGenOptLevel("O" + *Str);
                    }
                }
                INK_RETURN_UNEXPECTED_IF(!Parsed.has_value(), manifestError(ManifestPath, "invalid profile." + Decl.Name + ".opt-level (expected 0..3 or 's'/'z')"));
                Decl.Overrides.OptLevel = *Parsed;
            }
            if (const auto It = Table.find("debug-info"); It != Table.end())
            {
                const auto* Str = It->second.asString();
                const auto Parsed = Str != nullptr ? codegen::parseDebugInfoLevel(*Str) : std::nullopt;
                INK_RETURN_UNEXPECTED_IF(!Parsed.has_value(), manifestError(ManifestPath, "invalid profile." + Decl.Name + ".debug-info (expected 'none', 'line-tables', or 'full')"));
                Decl.Overrides.DebugInfo = *Parsed;
            }
            if (const auto It = Table.find("reloc-model"); It != Table.end())
            {
                const auto* Str = It->second.asString();
                const auto Parsed = Str != nullptr ? codegen::parseRelocModelKind(*Str) : std::nullopt;
                INK_RETURN_UNEXPECTED_IF(!Parsed.has_value(), manifestError(ManifestPath, "invalid profile." + Decl.Name + ".reloc-model"));
                Decl.Overrides.RelocModel = *Parsed;
            }
            if (const auto It = Table.find("code-model"); It != Table.end())
            {
                const auto* Str = It->second.asString();
                const auto Parsed = Str != nullptr ? codegen::parseCodeModelKind(*Str) : std::nullopt;
                INK_RETURN_UNEXPECTED_IF(!Parsed.has_value(), manifestError(ManifestPath, "invalid profile." + Decl.Name + ".code-model"));
                Decl.Overrides.CodeModel = *Parsed;
            }
            if (const auto It = Table.find("strip"); It != Table.end())
            {
                const auto* Flag = It->second.asBool();
                INK_RETURN_UNEXPECTED_IF(Flag == nullptr, manifestError(ManifestPath, "profile." + Decl.Name + ".strip must be a boolean"));
                Decl.Overrides.StripSymbols = *Flag;
            }
            return Decl;
        }

        std::expected<std::unordered_map<std::string, ProfileSpec>, core::Diagnostic> resolveProfiles(const detail::TomlTable* ProfilesTable, std::string_view ManifestPath)
        {
            std::unordered_map<std::string, RawProfileDecl> RawDecls;
            if (ProfilesTable != nullptr)
            {
                for (const auto& [Name, Val] : *ProfilesTable)
                {
                    const auto* Tab = Val.asTable();
                    INK_RETURN_UNEXPECTED_IF(Tab == nullptr, manifestError(ManifestPath, "profile." + Name + " must be a table"));
                    INK_TRY_ASSIGN(auto Raw, parseRawProfile(Name, *Tab, ManifestPath));
                    RawDecls.emplace(Name, std::move(Raw));
                }
            }

            std::unordered_map<std::string, ProfileSpec> Resolved;
            std::unordered_set<std::string> Visiting;

            const auto ResolveOne = [&](const auto& Self, const std::string& Name) -> std::expected<ProfileSpec, core::Diagnostic>
            {
                if (const auto It = Resolved.find(Name); It != Resolved.end())
                {
                    return It->second;
                }
                if (!Visiting.insert(Name).second)
                {
                    return std::unexpected(manifestError(ManifestPath, "cyclic profile inheritance involving '" + Name + "'"));
                }

                ProfileSpec Spec;
                const auto RawIt = RawDecls.find(Name);
                if (Name == "debug" || Name == "release")
                {
                    Spec = (Name == "release") ? defaultReleaseProfile() : defaultDebugProfile();
                    if (RawIt != RawDecls.end())
                    {
                        if (RawIt->second.Inherits.has_value())
                        {
                            INK_TRY_ASSIGN(auto Parent, Self(Self, *RawIt->second.Inherits));
                            Spec = Parent;
                            Spec.Name = Name;
                        }
                        Spec = applyProfileOverrides(Spec, RawIt->second.Overrides);
                    }
                }
                else
                {
                    if (RawIt == RawDecls.end())
                    {
                        Visiting.erase(Name);
                        return std::unexpected(manifestError(ManifestPath, "profile inherits from unknown parent '" + Name + "'"));
                    }
                    const std::string ParentName = RawIt->second.Inherits.value_or("debug");
                    if (ParentName != "debug" && ParentName != "release" && !RawDecls.contains(ParentName))
                    {
                        Visiting.erase(Name);
                        return std::unexpected(manifestError(ManifestPath, "profile '" + Name + "' inherits from unknown parent '" + ParentName + "'"));
                    }
                    INK_TRY_ASSIGN(auto Parent, Self(Self, ParentName));
                    Spec = applyProfileOverrides(Parent, RawIt->second.Overrides);
                    Spec.Name = Name;
                }

                Visiting.erase(Name);
                Resolved.emplace(Name, Spec);
                return Spec;
            };

            INK_TRY(ResolveOne(ResolveOne, "debug"));
            INK_TRY(ResolveOne(ResolveOne, "release"));
            for (const auto& [Name, Raw] : RawDecls)
            {
                (void)Raw;
                INK_TRY(ResolveOne(ResolveOne, Name));
            }
            return Resolved;
        }

        std::expected<DependencyDecl, core::Diagnostic> parseDependencyEntry(std::string_view DepName, const detail::TomlValue& Value, std::string_view ManifestPath, std::string_view ManifestDir, const WorkspaceManifestSpec* Workspace, bool AllowWorkspaceInherit)
        {
            const bool IsStdDep = isValidStdPackageName(DepName);
            if (!IsStdDep)
            {
                if (isReservedStdPackageName(DepName))
                {
                    return std::unexpected(manifestError(ManifestPath, "invalid standard library dependency name '" + std::string(DepName) + "'"));
                }
                auto Norm = normalizeWorkspaceKey(DepName, false);
                if (!Norm || *Norm != DepName || *Norm == core::DirectoryModuleName)
                {
                    return std::unexpected(manifestError(ManifestPath, "invalid dependency package name '" + std::string(DepName) + "'"));
                }
            }

            DependencyDecl Decl;
            Decl.Name = std::string(DepName);
            Decl.DeclaringManifest = std::string(ManifestPath);

            if (const auto* Str = Value.asString())
            {
                INK_RETURN_UNEXPECTED_IF(IsStdDep, manifestError(ManifestPath, "standard library dependency '" + Decl.Name + "' must use '{ sysroot = true }'"));
                auto Parsed = VersionRequirement::parse(*Str);
                INK_RETURN_UNEXPECTED_IF(!Parsed, manifestError(ManifestPath, "invalid version constraint '" + *Str + "' for dependency '" + Decl.Name + "': " + Parsed.error()));
                Decl.Origin = PackageOriginKind::RegistryPackage;
                Decl.VersionReq = *Str;
                return Decl;
            }

            const auto* Tab = Value.asTable();
            INK_RETURN_UNEXPECTED_IF(Tab == nullptr, manifestError(ManifestPath, "dependency '" + Decl.Name + "' must be a version string or inline/section table"));
            INK_TRY(checkAllowedKeys(*Tab, {"version", "path", "git", "rev", "meta", "index", "sysroot", "workspace", "resource-root", "features", "default-features", "registry"}, ManifestPath, "dependencies." + Decl.Name));

            std::vector<std::string> ExtraFeatures;
            if (const auto It = Tab->find("features"); It != Tab->end())
            {
                const auto* Arr = It->second.asArray();
                INK_RETURN_UNEXPECTED_IF(Arr == nullptr, manifestError(ManifestPath, "dependency '" + Decl.Name + "' features must be an array of strings"));
                for (const auto& Elem : *Arr)
                {
                    const auto* Feat = Elem.asString();
                    INK_RETURN_UNEXPECTED_IF(Feat == nullptr, manifestError(ManifestPath, "dependency '" + Decl.Name + "' feature entry must be a string"));
                    auto Norm = normalizeWorkspaceKey(*Feat, false);
                    INK_RETURN_UNEXPECTED_IF(!Norm, manifestError(ManifestPath, "invalid feature name '" + *Feat + "' on dependency '" + Decl.Name + "': " + Norm.error()));
                    if (!std::ranges::contains(ExtraFeatures, *Norm))
                    {
                        ExtraFeatures.push_back(std::move(*Norm));
                    }
                }
            }

            if (const auto WsIt = Tab->find("workspace"); WsIt != Tab->end())
            {
                const auto* Flag = WsIt->second.asBool();
                INK_RETURN_UNEXPECTED_IF(Flag == nullptr || !*Flag, manifestError(ManifestPath, "dependency '" + Decl.Name + "' workspace field must be true"));
                INK_RETURN_UNEXPECTED_IF(!AllowWorkspaceInherit || Workspace == nullptr, manifestError(ManifestPath, "dependency '" + Decl.Name + "' uses workspace = true outside a workspace member"));
                for (const char* Forbidden : {"version", "path", "git", "rev", "meta", "index", "sysroot", "default-features", "resource-root", "registry"})
                {
                    INK_RETURN_UNEXPECTED_IF(Tab->contains(Forbidden), manifestError(ManifestPath, "dependency '" + Decl.Name + "' with workspace = true cannot also set '" + std::string(Forbidden) + "'"));
                }
                const auto SharedIt = Workspace->SharedDependencies.find(Decl.Name);
                INK_RETURN_UNEXPECTED_IF(SharedIt == Workspace->SharedDependencies.end(), manifestError(ManifestPath, "dependency '" + Decl.Name + "' references missing [workspace.dependencies] entry"));

                Decl = SharedIt->second;
                Decl.InheritedFromManifest = SharedIt->second.DeclaringManifest;
                Decl.DeclaringManifest = std::string(ManifestPath);
                Decl.WorkspaceInherited = true;
                for (const auto& F : ExtraFeatures)
                {
                    if (!std::ranges::contains(Decl.Features, F))
                    {
                        Decl.Features.push_back(F);
                    }
                }
                return Decl;
            }

            const bool HasPath = Tab->contains("path");
            const bool HasGit = Tab->contains("git");
            const bool HasRev = Tab->contains("rev");
            const bool HasMeta = Tab->contains("meta");
            const bool HasIndex = Tab->contains("index");
            const bool HasSysroot = Tab->contains("sysroot");
            const bool HasVersion = Tab->contains("version");
            const bool HasRegistry = Tab->contains("registry");

            if (HasRev && !HasGit)
            {
                return std::unexpected(manifestError(ManifestPath, "dependency '" + Decl.Name + "' specifies 'rev' without 'git'"));
            }

            const int OriginCount = static_cast<int>(HasPath) + static_cast<int>(HasGit) + static_cast<int>(HasMeta) + static_cast<int>(HasIndex) + static_cast<int>(HasSysroot);
            INK_RETURN_UNEXPECTED_IF(OriginCount > 1, manifestError(ManifestPath, "dependency '" + Decl.Name + "' specifies multiple conflicting source origins"));

            if (HasVersion)
            {
                const auto* VerStr = Tab->at("version").asString();
                INK_RETURN_UNEXPECTED_IF(VerStr == nullptr, manifestError(ManifestPath, "dependency '" + Decl.Name + "' version must be a string"));
                auto Parsed = VersionRequirement::parse(*VerStr);
                INK_RETURN_UNEXPECTED_IF(!Parsed, manifestError(ManifestPath, "invalid version constraint '" + *VerStr + "' for dependency '" + Decl.Name + "': " + Parsed.error()));
                Decl.VersionReq = *VerStr;
            }

            if (HasSysroot)
            {
                const auto* Flag = Tab->at("sysroot").asBool();
                INK_RETURN_UNEXPECTED_IF(Flag == nullptr || !*Flag, manifestError(ManifestPath, "dependency '" + Decl.Name + "' sysroot field must be true"));
                INK_RETURN_UNEXPECTED_IF(!IsStdDep, manifestError(ManifestPath, "sysroot = true is only valid for standard library packages ('std.<name>'), got '" + Decl.Name + "'"));
                INK_RETURN_UNEXPECTED_IF(HasVersion || HasRegistry, manifestError(ManifestPath, "sysroot dependency '" + Decl.Name + "' cannot specify version or registry"));
                Decl.Origin = PackageOriginKind::Sysroot;
            }
            else if (IsStdDep)
            {
                return std::unexpected(manifestError(ManifestPath, "standard library dependency '" + Decl.Name + "' must set sysroot = true"));
            }
            else if (HasPath)
            {
                const auto* PathStr = Tab->at("path").asString();
                INK_RETURN_UNEXPECTED_IF(PathStr == nullptr || PathStr->empty(), manifestError(ManifestPath, "dependency '" + Decl.Name + "' path must be a non-empty string"));
                Decl.Origin = PackageOriginKind::LocalPath;
                Decl.LocalPath = resolveRelativeToDir(ManifestDir, *PathStr);
            }
            else if (HasGit)
            {
                const auto* UrlStr = Tab->at("git").asString();
                INK_RETURN_UNEXPECTED_IF(UrlStr == nullptr || UrlStr->empty(), manifestError(ManifestPath, "dependency '" + Decl.Name + "' git must be a non-empty string"));
                Decl.Origin = PackageOriginKind::GitRepository;
                Decl.GitUrl = *UrlStr;
                if (HasRev)
                {
                    const auto* RevStr = Tab->at("rev").asString();
                    INK_RETURN_UNEXPECTED_IF(RevStr == nullptr || RevStr->empty(), manifestError(ManifestPath, "dependency '" + Decl.Name + "' rev must be a non-empty string"));
                    Decl.GitRev = *RevStr;
                }
            }
            else if (HasMeta)
            {
                const auto* MetaStr = Tab->at("meta").asString();
                INK_RETURN_UNEXPECTED_IF(MetaStr == nullptr || MetaStr->empty(), manifestError(ManifestPath, "dependency '" + Decl.Name + "' meta must be a non-empty string"));
                Decl.Origin = PackageOriginKind::PrebuiltMetadata;
                Decl.PrebuiltInkMetaPath = resolveRelativeToDir(ManifestDir, *MetaStr);
            }
            else if (HasIndex)
            {
                const auto* IndexStr = Tab->at("index").asString();
                INK_RETURN_UNEXPECTED_IF(IndexStr == nullptr || IndexStr->empty(), manifestError(ManifestPath, "dependency '" + Decl.Name + "' index must be a non-empty string"));
                Decl.Origin = PackageOriginKind::PrebuiltIndex;
                Decl.PrebuiltIndexLocation = isHttpUrl(*IndexStr) ? *IndexStr : resolveRelativeToDir(ManifestDir, *IndexStr);
            }
            else
            {
                INK_RETURN_UNEXPECTED_IF(!HasVersion, manifestError(ManifestPath, "dependency '" + Decl.Name + "' must specify version or a source origin (path/git/meta/index/sysroot)"));
                Decl.Origin = PackageOriginKind::RegistryPackage;
            }

            if (HasRegistry)
            {
                const auto* RegStr = Tab->at("registry").asString();
                INK_RETURN_UNEXPECTED_IF(RegStr == nullptr || RegStr->empty(), manifestError(ManifestPath, "dependency '" + Decl.Name + "' registry must be a non-empty string"));
                Decl.RegistryName = *RegStr;
            }
            if (const auto It = Tab->find("resource-root"); It != Tab->end())
            {
                const auto* RootStr = It->second.asString();
                INK_RETURN_UNEXPECTED_IF(RootStr == nullptr || RootStr->empty(), manifestError(ManifestPath, "dependency '" + Decl.Name + "' resource-root must be a non-empty string"));
                Decl.ExplicitResourceRoot = resolveRelativeToDir(ManifestDir, *RootStr);
            }
            if (const auto It = Tab->find("default-features"); It != Tab->end())
            {
                const auto* Flag = It->second.asBool();
                INK_RETURN_UNEXPECTED_IF(Flag == nullptr, manifestError(ManifestPath, "dependency '" + Decl.Name + "' default-features must be a boolean"));
                Decl.DefaultFeatures = *Flag;
            }
            Decl.Features = std::move(ExtraFeatures);
            return Decl;
        }

        std::expected<void, core::Diagnostic> flattenConfigTable(const detail::TomlTable& Table, const std::string& Prefix, std::unordered_map<std::string, ConfigValue>& Out, std::string_view ManifestPath)
        {
            for (const auto& [RawKey, Val] : Table)
            {
                const std::string FullRaw = Prefix.empty() ? RawKey : (Prefix + "." + RawKey);
                if (const auto* Sub = Val.asTable())
                {
                    INK_TRY(flattenConfigTable(*Sub, FullRaw, Out, ManifestPath));
                    continue;
                }
                auto Norm = normalizeWorkspaceKey(FullRaw, true);
                INK_RETURN_UNEXPECTED_IF(!Norm, manifestError(ManifestPath, "invalid [config] key '" + FullRaw + "': " + Norm.error()));
                ConfigValue Parsed;
                if (const auto* B = Val.asBool())
                {
                    Parsed = *B;
                }
                else if (const auto* I = Val.asInteger())
                {
                    Parsed = *I;
                }
                else if (const auto* S = Val.asString())
                {
                    Parsed = *S;
                }
                else
                {
                    return std::unexpected(manifestError(ManifestPath, "unsupported value type for [config] key '" + FullRaw + "' (expected bool, int, or string)"));
                }
                const auto [It, Inserted] = Out.emplace(*Norm, Parsed);
                if (!Inserted && It->second != Parsed)
                {
                    return std::unexpected(manifestError(ManifestPath, "conflicting values for canonical [config] key '" + *Norm + "'"));
                }
            }
            return {};
        }

        std::expected<PackageManifestSpec, core::Diagnostic> parsePackageFromDocument(const detail::TomlTable& Root, std::string_view ManifestPath, const WorkspaceManifestSpec* Workspace, bool IsWorkspaceRoot)
        {
            INK_TRY(checkAllowedKeys(Root, {"package", "workspace", "dependencies", "dev-dependencies", "features", "config", "comptime", "profile", "native", "test", "registries"}, ManifestPath, "root"));
            if (!IsWorkspaceRoot && Root.contains("profile"))
            {
                return std::unexpected(manifestError(ManifestPath, "[profile.*] sections are only permitted in the workspace root manifest"));
            }

            const auto PkgIt = Root.find("package");
            INK_RETURN_UNEXPECTED_IF(PkgIt == Root.end() || !PkgIt->second.isTable(), manifestError(ManifestPath, "missing required [package] table"));
            const auto& PkgTab = *PkgIt->second.asTable();
            INK_TRY(checkAllowedKeys(PkgTab, {"name", "version", "ink-version", "kind", "src-root", "unit-tests", "integration-tests", "ui-tests", "no-core", "inputs"}, ManifestPath, "package"));

            PackageManifestSpec Spec;
            const fs::path ManifestFs = fromUtf8Path(ManifestPath);
            std::error_code Ec;
            const fs::path CanonicalManifest = fs::weakly_canonical(ManifestFs, Ec);
            const fs::path EffectiveManifest = Ec ? ManifestFs.lexically_normal() : CanonicalManifest;
            Spec.ManifestPath = utf8Path(EffectiveManifest);
            Spec.RootDir = utf8Path(EffectiveManifest.parent_path());

            // [package].name
            {
                const auto It = PkgTab.find("name");
                INK_RETURN_UNEXPECTED_IF(It == PkgTab.end() || !It->second.isString(), manifestError(ManifestPath, "missing required string [package].name"));
                const std::string& RawName = *It->second.asString();
                if (isReservedStdPackageName(RawName))
                {
                    return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::WorkspaceDuplicatePackageName>({}, RawName, "package name '" + RawName + "' is reserved for the standard library"));
                }
                auto Norm = normalizeWorkspaceKey(RawName, false);
                INK_RETURN_UNEXPECTED_IF(!Norm || *Norm != RawName || *Norm == core::DirectoryModuleName, manifestError(ManifestPath, "invalid [package].name '" + RawName + "': must be a canonical NFC identifier segment"));
                Spec.Name = *Norm;
            }

            // [package].version
            {
                const auto It = PkgTab.find("version");
                INK_RETURN_UNEXPECTED_IF(It == PkgTab.end() || !It->second.isString(), manifestError(ManifestPath, "missing required string [package].version"));
                const auto Ver = core::Version::parse(*It->second.asString());
                INK_RETURN_UNEXPECTED_IF(!Ver.has_value(), manifestError(ManifestPath, "invalid [package].version '" + *It->second.asString() + "' (expected Major.Minor.Patch)"));
                Spec.Version = *Ver;
            }

            // [package].ink-version
            if (const auto It = PkgTab.find("ink-version"); It != PkgTab.end())
            {
                const auto* Str = It->second.asString();
                INK_RETURN_UNEXPECTED_IF(Str == nullptr, manifestError(ManifestPath, "[package].ink-version must be a string"));
                const auto Ver = core::Version::parse(*Str);
                INK_RETURN_UNEXPECTED_IF(!Ver.has_value(), manifestError(ManifestPath, "invalid [package].ink-version '" + *Str + "' (expected Major.Minor.Patch)"));
                Spec.RequiredInkVersion = *Ver;
            }

            // [package].kind
            if (const auto It = PkgTab.find("kind"); It != PkgTab.end())
            {
                const auto* Str = It->second.asString();
                const auto Kind = Str != nullptr ? driver::parseCrateType(*Str) : std::nullopt;
                INK_RETURN_UNEXPECTED_IF(!Kind.has_value() || *Kind == driver::CrateType::Obj, manifestError(ManifestPath, "invalid [package].kind (expected 'lib', 'bin', 'staticlib', or 'dylib')"));
                Spec.Kind = *Kind;
            }

            // [package].src-root
            if (const auto It = PkgTab.find("src-root"); It != PkgTab.end())
            {
                const auto* Str = It->second.asString();
                INK_RETURN_UNEXPECTED_IF(Str == nullptr, manifestError(ManifestPath, "[package].src-root must be a string"));
                auto Norm = normalizeRelativeDirPath(*Str);
                INK_RETURN_UNEXPECTED_IF(!Norm, manifestError(ManifestPath, "invalid [package].src-root: " + Norm.error()));
                Spec.SourceRootRelPath = std::move(*Norm);
            }

            // [package].unit-tests
            if (const auto It = PkgTab.find("unit-tests"); It != PkgTab.end())
            {
                const auto* Str = It->second.asString();
                INK_RETURN_UNEXPECTED_IF(Str == nullptr, manifestError(ManifestPath, "[package].unit-tests must be a relative directory string"));
                auto Norm = normalizeRelativeDirPath(*Str);
                INK_RETURN_UNEXPECTED_IF(!Norm, manifestError(ManifestPath, "invalid [package].unit-tests: " + Norm.error()));
                Spec.UnitTests = std::move(*Norm);
            }

            // [package].integration-tests
            if (const auto It = PkgTab.find("integration-tests"); It != PkgTab.end())
            {
                if (const auto* B = It->second.asBool())
                {
                    INK_RETURN_UNEXPECTED_IF(*B, manifestError(ManifestPath, "[package].integration-tests boolean value must be false or a directory path string"));
                    Spec.IntegrationTests = DisabledTestRoot{};
                }
                else if (const auto* S = It->second.asString())
                {
                    auto Norm = normalizeRelativeDirPath(*S);
                    INK_RETURN_UNEXPECTED_IF(!Norm, manifestError(ManifestPath, "invalid [package].integration-tests: " + Norm.error()));
                    Spec.IntegrationTests = std::move(*Norm);
                }
                else
                {
                    return std::unexpected(manifestError(ManifestPath, "[package].integration-tests must be a directory string or false"));
                }
            }

            // [package].ui-tests
            if (const auto It = PkgTab.find("ui-tests"); It != PkgTab.end())
            {
                if (const auto* B = It->second.asBool())
                {
                    INK_RETURN_UNEXPECTED_IF(*B, manifestError(ManifestPath, "[package].ui-tests boolean value must be false or a directory path string"));
                    Spec.UiTests = DisabledTestRoot{};
                }
                else if (const auto* S = It->second.asString())
                {
                    auto Norm = normalizeRelativeDirPath(*S);
                    INK_RETURN_UNEXPECTED_IF(!Norm, manifestError(ManifestPath, "invalid [package].ui-tests: " + Norm.error()));
                    Spec.UiTests = std::move(*Norm);
                }
                else
                {
                    return std::unexpected(manifestError(ManifestPath, "[package].ui-tests must be a directory string or false"));
                }
            }

            // [package].no-core
            if (const auto It = PkgTab.find("no-core"); It != PkgTab.end())
            {
                const auto* Flag = It->second.asBool();
                INK_RETURN_UNEXPECTED_IF(Flag == nullptr, manifestError(ManifestPath, "[package].no-core must be a boolean"));
                Spec.NoCore = *Flag;
            }

            // [package].inputs
            if (const auto It = PkgTab.find("inputs"); It != PkgTab.end())
            {
                const auto* Arr = It->second.asArray();
                INK_RETURN_UNEXPECTED_IF(Arr == nullptr, manifestError(ManifestPath, "[package].inputs must be an array of relative file paths"));
                for (const auto& Elem : *Arr)
                {
                    const auto* PathStr = Elem.asString();
                    INK_RETURN_UNEXPECTED_IF(PathStr == nullptr, manifestError(ManifestPath, "[package].inputs elements must be strings"));
                    auto Norm = normalizeRelativeDirPath(*PathStr);
                    INK_RETURN_UNEXPECTED_IF(!Norm || *Norm == ".", manifestError(ManifestPath, "invalid [package].inputs path '" + *PathStr + "'"));
                    Spec.DeclaredInputFiles.push_back(std::move(*Norm));
                }
            }

            // [dependencies] & [dev-dependencies]
            const auto ParseDeps = [&](std::string_view SectionKey, std::vector<DependencyDecl>& Dest) -> std::expected<void, core::Diagnostic>
            {
                const auto It = Root.find(SectionKey);
                if (It == Root.end())
                {
                    return {};
                }
                const auto* Tab = It->second.asTable();
                INK_RETURN_UNEXPECTED_IF(Tab == nullptr, manifestError(ManifestPath, "[" + std::string(SectionKey) + "] must be a table"));
                for (const auto& [DepName, DepVal] : *Tab)
                {
                    INK_TRY_ASSIGN(auto Dep, parseDependencyEntry(DepName, DepVal, Spec.ManifestPath, Spec.RootDir, Workspace, Workspace != nullptr));
                    Dest.push_back(std::move(Dep));
                }
                return {};
            };
            INK_TRY(ParseDeps("dependencies", Spec.Dependencies));
            INK_TRY(ParseDeps("dev-dependencies", Spec.DevDependencies));

            // [features]
            if (const auto It = Root.find("features"); It != Root.end())
            {
                const auto* Tab = It->second.asTable();
                INK_RETURN_UNEXPECTED_IF(Tab == nullptr, manifestError(ManifestPath, "[features] must be a table"));
                std::unordered_set<std::string> KnownDepNames;
                for (const auto& D : Spec.Dependencies)
                {
                    KnownDepNames.insert(D.Name);
                }
                for (const auto& D : Spec.DevDependencies)
                {
                    KnownDepNames.insert(D.Name);
                }

                for (const auto& [RawFeatName, Val] : *Tab)
                {
                    std::string CanonName;
                    if (RawFeatName == "default")
                    {
                        CanonName = "default";
                    }
                    else
                    {
                        auto Norm = normalizeWorkspaceKey(RawFeatName, false);
                        INK_RETURN_UNEXPECTED_IF(!Norm, manifestError(ManifestPath, "invalid feature name '" + RawFeatName + "': " + Norm.error()));
                        CanonName = std::move(*Norm);
                    }
                    const auto* Arr = Val.asArray();
                    INK_RETURN_UNEXPECTED_IF(Arr == nullptr, manifestError(ManifestPath, "feature '" + RawFeatName + "' value must be an array of strings"));
                    std::vector<std::string> Targets;
                    std::set<std::string> SortedSet;
                    for (const auto& Elem : *Arr)
                    {
                        const auto* RefStr = Elem.asString();
                        INK_RETURN_UNEXPECTED_IF(RefStr == nullptr || RefStr->empty(), manifestError(ManifestPath, "feature '" + RawFeatName + "' activation entry must be a non-empty string"));
                        std::string NormalizedRef;
                        if (const std::size_t Slash = RefStr->find('/'); Slash != std::string::npos)
                        {
                            const std::string_view DepPart = std::string_view(*RefStr).substr(0U, Slash);
                            const std::string_view FeatPart = std::string_view(*RefStr).substr(Slash + 1U);
                            INK_RETURN_UNEXPECTED_IF(DepPart.empty() || FeatPart.empty() || FeatPart.find('/') != std::string_view::npos, manifestError(ManifestPath, "invalid dependency feature reference '" + *RefStr + "' in feature '" + RawFeatName + "'"));
                            INK_RETURN_UNEXPECTED_IF(!KnownDepNames.contains(std::string(DepPart)), manifestError(ManifestPath, "feature '" + RawFeatName + "' references undeclared dependency '" + std::string(DepPart) + "'"));
                            auto NormFeat = normalizeWorkspaceKey(FeatPart, false);
                            INK_RETURN_UNEXPECTED_IF(!NormFeat, manifestError(ManifestPath, "invalid feature name '" + std::string(FeatPart) + "' in '" + *RefStr + "': " + NormFeat.error()));
                            NormalizedRef = std::string(DepPart) + "/" + *NormFeat;
                        }
                        else
                        {
                            INK_RETURN_UNEXPECTED_IF(*RefStr == "default", manifestError(ManifestPath, "feature '" + RawFeatName + "' cannot reference 'default'"));
                            auto NormFeat = normalizeWorkspaceKey(*RefStr, false);
                            INK_RETURN_UNEXPECTED_IF(!NormFeat, manifestError(ManifestPath, "invalid feature reference '" + *RefStr + "' in feature '" + RawFeatName + "': " + NormFeat.error()));
                            NormalizedRef = std::move(*NormFeat);
                        }
                        if (SortedSet.insert(NormalizedRef).second)
                        {
                            Targets.push_back(std::move(NormalizedRef));
                        }
                    }
                    std::ranges::sort(Targets);
                    const auto [Existing, Inserted] = Spec.Features.emplace(CanonName, Targets);
                    if (!Inserted && Existing->second != Targets)
                    {
                        return std::unexpected(manifestError(ManifestPath, "conflicting duplicate feature declaration for canonical key '" + CanonName + "'"));
                    }
                }

                // Verify local feature references exist in [features].
                for (const auto& [FeatName, Targets] : Spec.Features)
                {
                    for (const auto& Ref : Targets)
                    {
                        if (Ref.find('/') == std::string::npos && !Spec.Features.contains(Ref))
                        {
                            return std::unexpected(manifestError(ManifestPath, "feature '" + FeatName + "' references undeclared local feature '" + Ref + "'"));
                        }
                    }
                }
            }

            // [config]
            if (const auto It = Root.find("config"); It != Root.end())
            {
                const auto* Tab = It->second.asTable();
                INK_RETURN_UNEXPECTED_IF(Tab == nullptr, manifestError(ManifestPath, "[config] must be a table"));
                INK_TRY(flattenConfigTable(*Tab, "", Spec.ConfigDefaults, ManifestPath));
            }

            // [comptime]
            if (const auto It = Root.find("comptime"); It != Root.end())
            {
                const auto* Tab = It->second.asTable();
                INK_RETURN_UNEXPECTED_IF(Tab == nullptr, manifestError(ManifestPath, "[comptime] must be a table"));
                INK_TRY(checkAllowedKeys(*Tab, {"allow-abs-io", "allow-outside-io", "max-steps", "max-call-depth", "max-heap-bytes", "max-heap-slots", "max-template-depth"}, ManifestPath, "comptime"));
                if (const auto F = Tab->find("allow-abs-io"); F != Tab->end())
                {
                    const auto* B = F->second.asBool();
                    INK_RETURN_UNEXPECTED_IF(B == nullptr, manifestError(ManifestPath, "[comptime].allow-abs-io must be a boolean"));
                    Spec.ComptimeFileRequest.AllowComptimeAbsIo = *B;
                }
                if (const auto F = Tab->find("allow-outside-io"); F != Tab->end())
                {
                    const auto* B = F->second.asBool();
                    INK_RETURN_UNEXPECTED_IF(B == nullptr, manifestError(ManifestPath, "[comptime].allow-outside-io must be a boolean"));
                    Spec.ComptimeFileRequest.AllowComptimeOutsideIo = *B;
                }
                const struct LimitKeyMap
                {
                        std::string_view TomlKey;
                        std::string_view OverrideKey;
                } LimitMaps[] = {
                    {"max-steps", "comptime_max_steps"},
                    {"max-call-depth", "comptime_max_call_depth"},
                    {"max-heap-bytes", "comptime_max_heap_bytes"},
                    {"max-heap-slots", "comptime_max_heap_slots"},
                    {"max-template-depth", "template_max_depth"},
                };
                for (const auto& Entry : LimitMaps)
                {
                    if (const auto F = Tab->find(Entry.TomlKey); F != Tab->end())
                    {
                        const auto* Num = F->second.asInteger();
                        INK_RETURN_UNEXPECTED_IF(Num == nullptr, manifestError(ManifestPath, "[comptime]." + std::string(Entry.TomlKey) + " must be a TOML integer"));
                        INK_RETURN_UNEXPECTED_IF(*Num < 0, manifestError(ManifestPath, "[comptime]." + std::string(Entry.TomlKey) + " cannot be negative"));
                        auto Status = Spec.LimitOverrides.parseAndAddOverride(std::string(Entry.OverrideKey) + "=" + std::to_string(*Num));
                        if (!Status)
                        {
                            return std::unexpected(manifestError(ManifestPath, "invalid [comptime]." + std::string(Entry.TomlKey) + " value " + std::to_string(*Num)));
                        }
                    }
                }
            }

            // [native] and [[native.providers]]
            if (const auto It = Root.find("native"); It != Root.end())
            {
                const auto* Tab = It->second.asTable();
                INK_RETURN_UNEXPECTED_IF(Tab == nullptr, manifestError(ManifestPath, "[native] must be a table"));
                INK_TRY(checkAllowedKeys(*Tab, {"search-dirs", "libs", "link-args", "providers"}, ManifestPath, "native"));
                const auto ReadStrArray = [&](std::string_view Field, std::vector<std::string>& Dest, bool ResolvePaths) -> std::expected<void, core::Diagnostic>
                {
                    const auto F = Tab->find(Field);
                    if (F == Tab->end())
                    {
                        return {};
                    }
                    const auto* Arr = F->second.asArray();
                    INK_RETURN_UNEXPECTED_IF(Arr == nullptr, manifestError(ManifestPath, "[native]." + std::string(Field) + " must be an array of strings"));
                    for (const auto& Elem : *Arr)
                    {
                        const auto* Str = Elem.asString();
                        INK_RETURN_UNEXPECTED_IF(Str == nullptr || Str->empty(), manifestError(ManifestPath, "[native]." + std::string(Field) + " elements must be non-empty strings"));
                        Dest.push_back(ResolvePaths ? resolveRelativeToDir(Spec.RootDir, *Str) : *Str);
                    }
                    return {};
                };
                INK_TRY(ReadStrArray("search-dirs", Spec.NativeSearchDirs, true));
                INK_TRY(ReadStrArray("libs", Spec.NativeLibraries, false));
                INK_TRY(ReadStrArray("link-args", Spec.NativeLinkArgs, false));

                if (const auto PIt = Tab->find("providers"); PIt != Tab->end())
                {
                    const auto* Arr = PIt->second.asArray();
                    INK_RETURN_UNEXPECTED_IF(Arr == nullptr, manifestError(ManifestPath, "[[native.providers]] must be an array of tables"));
                    for (const auto& Elem : *Arr)
                    {
                        const auto* PTab = Elem.asTable();
                        INK_RETURN_UNEXPECTED_IF(PTab == nullptr, manifestError(ManifestPath, "each [[native.providers]] entry must be a table"));
                        INK_TRY(checkAllowedKeys(*PTab, {"target", "library", "kind", "symbols"}, ManifestPath, "native.providers"));
                        target::NativeProviderSpec Prov;
                        if (const auto F = PTab->find("target"); F != PTab->end())
                        {
                            const auto* S = F->second.asString();
                            INK_RETURN_UNEXPECTED_IF(S == nullptr || S->empty(), manifestError(ManifestPath, "[[native.providers]].target must be a non-empty string"));
                            Prov.Target = *S;
                        }
                        {
                            const auto F = PTab->find("library");
                            const auto* S = F != PTab->end() ? F->second.asString() : nullptr;
                            INK_RETURN_UNEXPECTED_IF(S == nullptr || S->empty(), manifestError(ManifestPath, "[[native.providers]].library is required and must be a non-empty string"));
                            Prov.Library = *S;
                        }
                        {
                            const auto F = PTab->find("kind");
                            const auto* S = F != PTab->end() ? F->second.asString() : nullptr;
                            INK_RETURN_UNEXPECTED_IF(S == nullptr || (*S != "static" && *S != "dylib"), manifestError(ManifestPath, "[[native.providers]].kind must be 'static' or 'dylib'"));
                            Prov.Kind = (*S == "dylib") ? target::NativeProviderKind::Dylib : target::NativeProviderKind::Static;
                        }
                        {
                            const auto F = PTab->find("symbols");
                            const auto* SymArr = F != PTab->end() ? F->second.asArray() : nullptr;
                            INK_RETURN_UNEXPECTED_IF(SymArr == nullptr || SymArr->empty(), manifestError(ManifestPath, "[[native.providers]].symbols must be a non-empty array of strings"));
                            for (const auto& SymElem : *SymArr)
                            {
                                const auto* SymStr = SymElem.asString();
                                INK_RETURN_UNEXPECTED_IF(SymStr == nullptr || SymStr->empty(), manifestError(ManifestPath, "[[native.providers]].symbols entries must be non-empty strings"));
                                Prov.Symbols.push_back(*SymStr);
                            }
                        }
                        Spec.NativeProviders.push_back(std::move(Prov));
                    }
                }
            }

            // [test.cases."<canonical-name>"]
            if (const auto It = Root.find("test"); It != Root.end())
            {
                const auto* TestTab = It->second.asTable();
                INK_RETURN_UNEXPECTED_IF(TestTab == nullptr, manifestError(ManifestPath, "[test] must be a table"));
                INK_TRY(checkAllowedKeys(*TestTab, {"cases"}, ManifestPath, "test"));
                if (const auto CIt = TestTab->find("cases"); CIt != TestTab->end())
                {
                    const auto* CasesTab = CIt->second.asTable();
                    INK_RETURN_UNEXPECTED_IF(CasesTab == nullptr, manifestError(ManifestPath, "[test.cases] must be a table"));
                    for (const auto& [CaseKey, CaseVal] : *CasesTab)
                    {
                        std::optional<TestGraphKind> CaseKind;
                        INK_RETURN_UNEXPECTED_IF(!isValidCanonicalTestName(CaseKey, &CaseKind), manifestError(ManifestPath, "invalid canonical test case name '" + CaseKey + "' in [test.cases]"));
                        const auto* PolicyTab = CaseVal.asTable();
                        INK_RETURN_UNEXPECTED_IF(PolicyTab == nullptr, manifestError(ManifestPath, "[test.cases.\"" + CaseKey + "\"] must be a table"));
                        INK_TRY(checkAllowedKeys(*PolicyTab, {"ignored", "expect-trap"}, ManifestPath, "test.cases"));
                        TestCasePolicy Policy;
                        if (const auto F = PolicyTab->find("ignored"); F != PolicyTab->end())
                        {
                            const auto* B = F->second.asBool();
                            INK_RETURN_UNEXPECTED_IF(B == nullptr, manifestError(ManifestPath, "[test.cases.\"" + CaseKey + "\"].ignored must be a boolean"));
                            Policy.Ignored = *B;
                        }
                        if (const auto F = PolicyTab->find("expect-trap"); F != PolicyTab->end())
                        {
                            const auto* B = F->second.asBool();
                            INK_RETURN_UNEXPECTED_IF(B == nullptr, manifestError(ManifestPath, "[test.cases.\"" + CaseKey + "\"].expect-trap must be a boolean"));
                            INK_RETURN_UNEXPECTED_IF(*B && CaseKind == TestGraphKind::CompileFailUi, manifestError(ManifestPath, "[test.cases.\"" + CaseKey + "\"]: expect-trap is not permitted on compile-fail UI tests"));
                            Policy.ExpectTrap = *B;
                        }
                        Spec.TestCasePolicies.emplace(CaseKey, Policy);
                    }
                }
            }

            return Spec;
        }

        std::expected<std::vector<std::string>, core::Diagnostic> expandMemberEntry(std::string_view WorkspaceRootDir, std::string_view Entry, std::string_view ManifestPath)
        {
            const std::string Clean = toForwardSlashes(std::string(Entry));
            if (Clean.find('*') == std::string::npos)
            {
                auto Norm = normalizeRelativeDirPath(Clean);
                INK_RETURN_UNEXPECTED_IF(!Norm, manifestError(ManifestPath, "invalid workspace member path '" + Clean + "': " + Norm.error()));
                return std::vector<std::string>{std::move(*Norm)};
            }
            // Support single trailing "/*" wildcard (e.g. "crates/*" or "*").
            if (!Clean.ends_with("/*") && Clean != "*")
            {
                return std::unexpected(manifestError(ManifestPath, "unsupported glob pattern '" + Clean + "' in workspace.members"));
            }
            const std::string ParentRel = (Clean == "*") ? "." : Clean.substr(0U, Clean.size() - 2U);
            auto NormParent = normalizeRelativeDirPath(ParentRel);
            INK_RETURN_UNEXPECTED_IF(!NormParent, manifestError(ManifestPath, "invalid workspace member glob '" + Clean + "': " + NormParent.error()));
            const fs::path SearchDir = (*NormParent == ".") ? fromUtf8Path(WorkspaceRootDir) : (fromUtf8Path(WorkspaceRootDir) / fromUtf8Path(*NormParent));
            std::error_code Ec;
            if (!fs::exists(SearchDir, Ec) || Ec || !fs::is_directory(SearchDir, Ec) || Ec)
            {
                return std::vector<std::string>{};
            }
            std::vector<std::string> Matched;
            for (const auto& DirEntry : fs::directory_iterator(SearchDir, Ec))
            {
                if (Ec)
                {
                    break;
                }
                if (!DirEntry.is_directory(Ec) || Ec)
                {
                    Ec.clear();
                    continue;
                }
                if (!fs::is_regular_file(DirEntry.path() / "ink.toml", Ec) || Ec)
                {
                    Ec.clear();
                    continue;
                }
                const std::string ChildName = utf8Path(DirEntry.path().filename());
                Matched.push_back(*NormParent == "." ? ChildName : (*NormParent + "/" + ChildName));
            }
            std::ranges::sort(Matched);
            return Matched;
        }
    } // namespace

    std::string_view packageOriginKindName(PackageOriginKind Kind) noexcept
    {
        switch (Kind)
        {
        case PackageOriginKind::LocalPath:
            return "LocalPath";
        case PackageOriginKind::GitRepository:
            return "GitRepository";
        case PackageOriginKind::RegistryPackage:
            return "RegistryPackage";
        case PackageOriginKind::PrebuiltMetadata:
            return "PrebuiltMetadata";
        case PackageOriginKind::PrebuiltIndex:
            return "PrebuiltIndex";
        case PackageOriginKind::Sysroot:
            return "Sysroot";
        }
        return "Unknown";
    }

    std::optional<PackageOriginKind> parsePackageOriginKind(std::string_view Name) noexcept
    {
        if (Name == "LocalPath")
        {
            return PackageOriginKind::LocalPath;
        }
        if (Name == "GitRepository")
        {
            return PackageOriginKind::GitRepository;
        }
        if (Name == "RegistryPackage")
        {
            return PackageOriginKind::RegistryPackage;
        }
        if (Name == "PrebuiltMetadata")
        {
            return PackageOriginKind::PrebuiltMetadata;
        }
        if (Name == "PrebuiltIndex")
        {
            return PackageOriginKind::PrebuiltIndex;
        }
        if (Name == "Sysroot")
        {
            return PackageOriginKind::Sysroot;
        }
        return std::nullopt;
    }

    std::string_view testGraphKindName(TestGraphKind Kind) noexcept
    {
        switch (Kind)
        {
        case TestGraphKind::Unit:
            return "Unit";
        case TestGraphKind::Integration:
            return "Integration";
        case TestGraphKind::DocTest:
            return "DocTest";
        case TestGraphKind::CompileFailUi:
            return "CompileFailUi";
        }
        return "Unit";
    }

    std::optional<TestGraphKind> parseTestGraphKind(std::string_view Name) noexcept
    {
        if (Name == "Unit")
        {
            return TestGraphKind::Unit;
        }
        if (Name == "Integration")
        {
            return TestGraphKind::Integration;
        }
        if (Name == "DocTest")
        {
            return TestGraphKind::DocTest;
        }
        if (Name == "CompileFailUi")
        {
            return TestGraphKind::CompileFailUi;
        }
        return std::nullopt;
    }

    std::expected<VersionRequirement, std::string> VersionRequirement::parse(std::string_view Text)
    {
        if (Text.empty())
        {
            return std::unexpected("version constraint cannot be empty");
        }
        VersionRequirement Req;
        Req.RawText = std::string(Text);
        std::string_view VerPart = Text;
        if (Text.starts_with('='))
        {
            Req.Op = VersionReqOp::Exact;
            VerPart.remove_prefix(1U);
        }
        else if (Text.starts_with('~'))
        {
            Req.Op = VersionReqOp::Tilde;
            VerPart.remove_prefix(1U);
        }
        else if (Text.starts_with('^'))
        {
            Req.Op = VersionReqOp::Caret;
            VerPart.remove_prefix(1U);
        }
        else if (Text.front() >= '0' && Text.front() <= '9')
        {
            Req.Op = VersionReqOp::Exact;
        }
        else
        {
            return std::unexpected("unsupported version constraint operator in '" + std::string(Text) + "'");
        }
        const auto Parsed = core::Version::parse(VerPart);
        if (!Parsed.has_value())
        {
            return std::unexpected("expected three-part numeric version Major.Minor.Patch in '" + std::string(Text) + "'");
        }
        Req.Base = *Parsed;
        return Req;
    }

    bool VersionRequirement::matches(const core::Version& Candidate) const noexcept
    {
        switch (Op)
        {
        case VersionReqOp::Exact:
            return Candidate == Base;
        case VersionReqOp::Tilde:
            return Candidate >= Base && Candidate.getMajor() == Base.getMajor() && Candidate.getMinor() == Base.getMinor();
        case VersionReqOp::Caret:
            if (Candidate < Base)
            {
                return false;
            }
            if (Base.getMajor() > 0U)
            {
                return Candidate.getMajor() == Base.getMajor();
            }
            if (Base.getMinor() > 0U)
            {
                return Candidate.getMajor() == 0U && Candidate.getMinor() == Base.getMinor();
            }
            if (Base.getPatch() > 0U)
            {
                return Candidate.getMajor() == 0U && Candidate.getMinor() == 0U && Candidate.getPatch() == Base.getPatch();
            }
            return Candidate == core::Version(0U, 0U, 0U);
        }
        return false;
    }

    ProfileSpec defaultDebugProfile()
    {
        ProfileSpec Spec;
        Spec.Name = "debug";
        Spec.BuildModeValue = driver::DriverBuildMode::Debug;
        Spec.OptLevel = codegen::CodeGenOptLevel::O0;
        Spec.DebugInfo = codegen::DebugInfoLevel::Full;
        Spec.RelocModel = codegen::RelocModelKind::Default;
        Spec.CodeModel = codegen::CodeModelKind::Small;
        Spec.StripSymbols = false;
        return Spec;
    }

    ProfileSpec defaultReleaseProfile()
    {
        ProfileSpec Spec;
        Spec.Name = "release";
        Spec.BuildModeValue = driver::DriverBuildMode::Release;
        Spec.OptLevel = codegen::CodeGenOptLevel::O2;
        Spec.DebugInfo = codegen::DebugInfoLevel::LineTablesOnly;
        Spec.RelocModel = codegen::RelocModelKind::Default;
        Spec.CodeModel = codegen::CodeModelKind::Small;
        Spec.StripSymbols = false;
        return Spec;
    }

    ProfileSpec applyProfileOverrides(const ProfileSpec& Base, const ProfileOverrides& Overrides)
    {
        ProfileSpec Out = Base;
        if (Overrides.BuildModeValue.has_value())
        {
            Out.BuildModeValue = *Overrides.BuildModeValue;
        }
        if (Overrides.OptLevel.has_value())
        {
            Out.OptLevel = *Overrides.OptLevel;
        }
        if (Overrides.DebugInfo.has_value())
        {
            Out.DebugInfo = *Overrides.DebugInfo;
        }
        if (Overrides.RelocModel.has_value())
        {
            Out.RelocModel = *Overrides.RelocModel;
        }
        if (Overrides.CodeModel.has_value())
        {
            Out.CodeModel = *Overrides.CodeModel;
        }
        if (Overrides.StripSymbols.has_value())
        {
            Out.StripSymbols = *Overrides.StripSymbols;
        }
        return Out;
    }

    std::expected<std::string, std::string> normalizeWorkspaceKey(std::string_view Raw, bool AllowDots)
    {
        if (Raw.empty())
        {
            return std::unexpected("key must not be empty");
        }
        auto NormalizeSegment = [](std::string_view Seg) -> std::expected<std::string, std::string>
        {
            if (Seg.empty())
            {
                return std::unexpected("empty key segment is not permitted");
            }
            if (Seg == "_")
            {
                return std::unexpected("standalone '_' is not a valid key identifier");
            }
            // Validate UTF-8 and normalize to Unicode 15.1 NFC via utf8proc.
            std::size_t Offset = 0U;
            while (Offset < Seg.size())
            {
                const auto Dec = core::decodeUtf8(Seg, Offset);
                if (!Dec.Valid || !core::isUnicodeScalarValue(Dec.Value))
                {
                    return std::unexpected("key segment contains invalid UTF-8");
                }
                Offset += Dec.Length;
            }
            utf8proc_uint8_t* NfcPtr = nullptr;
            const utf8proc_ssize_t NfcLen = utf8proc_map(reinterpret_cast<const utf8proc_uint8_t*>(Seg.data()), static_cast<utf8proc_ssize_t>(Seg.size()), &NfcPtr, static_cast<utf8proc_option_t>(UTF8PROC_STABLE | UTF8PROC_COMPOSE));
            if (NfcLen < 0 || NfcPtr == nullptr)
            {
                std::free(NfcPtr);
                return std::unexpected("failed to normalize key segment to Unicode NFC");
            }
            std::string Normalized(reinterpret_cast<const char*>(NfcPtr), static_cast<std::size_t>(NfcLen));
            std::free(NfcPtr);

            // Check identifier start/continue using utf8proc Unicode categories.
            std::size_t Pos = 0U;
            bool First = true;
            while (Pos < Normalized.size())
            {
                const auto Dec = core::decodeUtf8(Normalized, Pos);
                if (!Dec.Valid)
                {
                    return std::unexpected("invalid UTF-8 after NFC normalization");
                }
                const char32_t Cp = Dec.Value;
                const auto Cat = utf8proc_category(static_cast<utf8proc_int32_t>(Cp));
                const bool IsStart = (Cp == U'_') || (Cp >= U'a' && Cp <= U'z') || (Cp >= U'A' && Cp <= U'Z') || Cat == UTF8PROC_CATEGORY_LU || Cat == UTF8PROC_CATEGORY_LL || Cat == UTF8PROC_CATEGORY_LT || Cat == UTF8PROC_CATEGORY_LM || Cat == UTF8PROC_CATEGORY_LO || Cat == UTF8PROC_CATEGORY_NL;
                const bool IsContinue = IsStart || (Cp >= U'0' && Cp <= U'9') || Cat == UTF8PROC_CATEGORY_MN || Cat == UTF8PROC_CATEGORY_MC || Cat == UTF8PROC_CATEGORY_ND || Cat == UTF8PROC_CATEGORY_PC;
                if (First ? !IsStart : !IsContinue)
                {
                    return std::unexpected("key segment must be one complete UTF-8 identifier");
                }
                First = false;
                Pos += Dec.Length;
            }

            // Reject Ink keywords (matching frontend::tokenizer::classifyIdentifier).
            static constexpr std::string_view ReservedKeywords[] = {
                "as",
                "async",
                "await",
                "bool",
                "break",
                "case",
                "catch",
                "char",
                "class",
                "comptime",
                "const",
                "continue",
                "default",
                "defer",
                "delete",
                "do",
                "else",
                "enum",
                "export",
                "extend",
                "extern",
                "f32",
                "f64",
                "false",
                "final",
                "for",
                "from",
                "func",
                "gen",
                "i16",
                "i32",
                "i64",
                "i8",
                "if",
                "import",
                "in",
                "inline",
                "interface",
                "is",
                "isize",
                "match",
                "module",
                "move",
                "mut",
                "new",
                "null",
                "nullptr",
                "operator",
                "override",
                "private",
                "protected",
                "public",
                "quote",
                "return",
                "self",
                "Self",
                "splice",
                "static",
                "string",
                "struct",
                "super",
                "switch",
                "template",
                "this",
                "throw",
                "true",
                "try",
                "type",
                "typeof",
                "u16",
                "u32",
                "u64",
                "u8",
                "union",
                "unsafe",
                "using",
                "usize",
                "var",
                "virtual",
                "void",
                "where",
                "while",
                "yield",
            };
            if (std::ranges::contains(ReservedKeywords, std::string_view(Normalized)))
            {
                return std::unexpected("keyword '" + Normalized + "' is not a valid key identifier");
            }
            return Normalized;
        };

        if (!AllowDots)
        {
            return NormalizeSegment(Raw);
        }
        std::string Out;
        std::size_t Start = 0U;
        while (true)
        {
            const std::size_t Dot = Raw.find('.', Start);
            const std::string_view Seg = (Dot == std::string_view::npos) ? Raw.substr(Start) : Raw.substr(Start, Dot - Start);
            auto Norm = NormalizeSegment(Seg);
            if (!Norm)
            {
                return std::unexpected(std::move(Norm.error()));
            }
            if (!Out.empty())
            {
                Out.push_back('.');
            }
            Out.append(*Norm);
            if (Dot == std::string_view::npos)
            {
                break;
            }
            Start = Dot + 1U;
        }
        return Out;
    }

    bool isReservedStdPackageName(std::string_view Name) noexcept
    {
        return Name == core::BuiltinPackage || Name.starts_with(std::string(core::BuiltinPackage) + ".");
    }

    bool isValidStdPackageName(std::string_view Name) noexcept
    {
        const std::string Prefix = std::string(core::BuiltinPackage) + ".";
        if (!Name.starts_with(Prefix))
        {
            return false;
        }
        const std::string_view Sub = Name.substr(Prefix.size());
        auto Norm = normalizeWorkspaceKey(Sub, false);
        return Norm.has_value() && *Norm == Sub && *Norm != core::DirectoryModuleName;
    }

    bool isValidCanonicalTestName(std::string_view Name, std::optional<TestGraphKind>* OutKind) noexcept
    {
        const std::size_t FirstSep = Name.find("::");
        if (FirstSep == std::string_view::npos || FirstSep == 0U)
        {
            return false;
        }
        const std::string_view Prefix = Name.substr(0U, FirstSep);
        const std::size_t SecondSep = Name.find("::", FirstSep + 2U);
        if (SecondSep == std::string_view::npos || SecondSep == FirstSep + 2U)
        {
            return false;
        }
        const std::string_view KindToken = Name.substr(FirstSep + 2U, SecondSep - (FirstSep + 2U));
        const std::string_view Rest = Name.substr(SecondSep + 2U);
        if (Rest.empty())
        {
            return false;
        }
        if (KindToken == "unit")
        {
            if (!normalizeWorkspaceKey(Prefix, true).has_value())
            {
                return false;
            }
            if (OutKind != nullptr)
            {
                *OutKind = TestGraphKind::Unit;
            }
            return true;
        }
        if (KindToken == "integration")
        {
            if (!normalizeWorkspaceKey(Prefix, false).has_value())
            {
                return false;
            }
            if (!Rest.ends_with(".ink"))
            {
                return false;
            }
            if (OutKind != nullptr)
            {
                *OutKind = TestGraphKind::Integration;
            }
            return true;
        }
        if (KindToken == "doc")
        {
            if (!normalizeWorkspaceKey(Prefix, true).has_value())
            {
                return false;
            }
            const std::size_t ThirdSep = Rest.find("::");
            if (ThirdSep == std::string_view::npos || ThirdSep == 0U || ThirdSep + 2U >= Rest.size())
            {
                return false;
            }
            if (OutKind != nullptr)
            {
                *OutKind = TestGraphKind::DocTest;
            }
            return true;
        }
        if (KindToken == "ui")
        {
            if (!normalizeWorkspaceKey(Prefix, false).has_value())
            {
                return false;
            }
            if (!normalizeWorkspaceKey(Rest, false).has_value())
            {
                return false;
            }
            if (OutKind != nullptr)
            {
                *OutKind = TestGraphKind::CompileFailUi;
            }
            return true;
        }
        return false;
    }

    std::expected<std::string, core::Diagnostic> ManifestLoader::discoverWorkspaceRoot(std::string_view StartDir)
    {
        std::error_code Ec;
        fs::path Current = fromUtf8Path(StartDir.empty() ? "." : StartDir);
        if (fs::is_regular_file(Current, Ec) && !Ec)
        {
            Current = Current.parent_path();
        }
        Ec.clear();
        Current = fs::weakly_canonical(Current, Ec);
        if (Ec)
        {
            return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::WorkspaceManifestNotFound>({}, std::string(StartDir)));
        }

        std::optional<fs::path> FirstManifestDir;
        std::optional<fs::path> EnclosingWorkspaceDir;
        fs::path Probe = Current;
        while (true)
        {
            const fs::path Candidate = Probe / "ink.toml";
            Ec.clear();
            if (fs::is_regular_file(Candidate, Ec) && !Ec)
            {
                if (!FirstManifestDir.has_value())
                {
                    FirstManifestDir = Probe;
                }
                auto Text = readManifestBytes(utf8Path(Candidate));
                if (Text)
                {
                    auto Parsed = detail::parseToml(*Text);
                    if (Parsed && Parsed->contains("workspace"))
                    {
                        // Check if this enclosing workspace includes FirstManifestDir (or is FirstManifestDir itself).
                        if (*FirstManifestDir == Probe)
                        {
                            EnclosingWorkspaceDir = Probe;
                            break;
                        }
                        auto Ws = loadWorkspaceManifest(utf8Path(Candidate));
                        if (Ws)
                        {
                            const std::string Rel = utf8Path(FirstManifestDir->lexically_relative(Probe));
                            if (std::ranges::contains(Ws->MemberRelativeDirs, Rel))
                            {
                                EnclosingWorkspaceDir = Probe;
                                break;
                            }
                        }
                    }
                }
            }
            const fs::path Parent = Probe.parent_path();
            if (Parent.empty() || Parent == Probe)
            {
                break;
            }
            Probe = Parent;
        }

        if (EnclosingWorkspaceDir.has_value())
        {
            return utf8Path(*EnclosingWorkspaceDir);
        }
        if (FirstManifestDir.has_value())
        {
            return utf8Path(*FirstManifestDir);
        }
        return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::WorkspaceManifestNotFound>({}, std::string(StartDir)));
    }

    std::expected<WorkspaceManifestSpec, core::Diagnostic> ManifestLoader::loadWorkspaceManifest(std::string_view ManifestPath)
    {
        INK_TRY_ASSIGN(const std::string Bytes, readManifestBytes(ManifestPath));
        auto Parsed = detail::parseToml(Bytes);
        if (!Parsed)
        {
            return std::unexpected(manifestError(ManifestPath, "TOML parse error at line " + std::to_string(Parsed.error().Line) + ": " + Parsed.error().Message));
        }
        const detail::TomlTable& Root = *Parsed;
        INK_TRY(checkAllowedKeys(Root, {"package", "workspace", "dependencies", "dev-dependencies", "features", "config", "comptime", "profile", "native", "test", "registries"}, ManifestPath, "root"));

        const fs::path ManifestFs = fromUtf8Path(ManifestPath);
        std::error_code Ec;
        const fs::path CanonicalManifest = fs::weakly_canonical(ManifestFs, Ec);
        const fs::path EffectiveManifest = Ec ? ManifestFs.lexically_normal() : CanonicalManifest;

        WorkspaceManifestSpec Ws;
        Ws.ManifestPath = utf8Path(EffectiveManifest);
        Ws.WorkspaceRootDir = utf8Path(EffectiveManifest.parent_path());

        const detail::TomlTable* ProfilesTab = nullptr;
        if (const auto PIt = Root.find("profile"); PIt != Root.end())
        {
            ProfilesTab = PIt->second.asTable();
            INK_RETURN_UNEXPECTED_IF(ProfilesTab == nullptr, manifestError(ManifestPath, "[profile] must be a table"));
        }
        INK_TRY_ASSIGN(Ws.Profiles, resolveProfiles(ProfilesTab, Ws.ManifestPath));

        // Optional [registries]
        if (const auto RIt = Root.find("registries"); RIt != Root.end())
        {
            const auto* RegTab = RIt->second.asTable();
            INK_RETURN_UNEXPECTED_IF(RegTab == nullptr, manifestError(ManifestPath, "[registries] must be a table"));
            for (const auto& [RegName, RegVal] : *RegTab)
            {
                if (const auto* UrlStr = RegVal.asString())
                {
                    Ws.Registries.emplace(RegName, *UrlStr);
                }
                else if (const auto* SubTab = RegVal.asTable())
                {
                    const auto UIt = SubTab->find("index");
                    const auto* Url = UIt != SubTab->end() ? UIt->second.asString() : nullptr;
                    INK_RETURN_UNEXPECTED_IF(Url == nullptr || Url->empty(), manifestError(ManifestPath, "[registries." + RegName + "] must provide string 'index' URL"));
                    Ws.Registries.emplace(RegName, *Url);
                }
                else
                {
                    return std::unexpected(manifestError(ManifestPath, "invalid [registries." + RegName + "] entry"));
                }
            }
        }

        const bool HasWorkspaceTable = Root.contains("workspace");
        const bool HasPackageTable = Root.contains("package");
        INK_RETURN_UNEXPECTED_IF(!HasWorkspaceTable && !HasPackageTable, manifestError(ManifestPath, "manifest must contain [package] and/or [workspace]"));

        bool HasExplicitDefaultMembers = false;
        std::vector<std::string> RawDefaultMembers;
        std::set<std::string> ExcludedSet;
        std::set<std::string> MemberSet;

        if (HasWorkspaceTable)
        {
            const auto* WsTab = Root.at("workspace").asTable();
            INK_RETURN_UNEXPECTED_IF(WsTab == nullptr, manifestError(ManifestPath, "[workspace] must be a table"));
            INK_TRY(checkAllowedKeys(*WsTab, {"members", "exclude", "default-members", "dependencies", "default-registry"}, ManifestPath, "workspace"));

            if (const auto It = WsTab->find("default-registry"); It != WsTab->end())
            {
                const auto* S = It->second.asString();
                INK_RETURN_UNEXPECTED_IF(S == nullptr || S->empty(), manifestError(ManifestPath, "[workspace].default-registry must be a non-empty string"));
                Ws.DefaultRegistry = *S;
            }

            if (const auto It = WsTab->find("dependencies"); It != WsTab->end())
            {
                const auto* DepsTab = It->second.asTable();
                INK_RETURN_UNEXPECTED_IF(DepsTab == nullptr, manifestError(ManifestPath, "[workspace.dependencies] must be a table"));
                for (const auto& [DepName, DepVal] : *DepsTab)
                {
                    INK_TRY_ASSIGN(auto Dep, parseDependencyEntry(DepName, DepVal, Ws.ManifestPath, Ws.WorkspaceRootDir, nullptr, false));
                    Ws.SharedDependencies.emplace(Dep.Name, std::move(Dep));
                }
            }

            if (const auto It = WsTab->find("exclude"); It != WsTab->end())
            {
                const auto* Arr = It->second.asArray();
                INK_RETURN_UNEXPECTED_IF(Arr == nullptr, manifestError(ManifestPath, "[workspace].exclude must be an array of strings"));
                for (const auto& Elem : *Arr)
                {
                    const auto* S = Elem.asString();
                    INK_RETURN_UNEXPECTED_IF(S == nullptr, manifestError(ManifestPath, "[workspace].exclude entries must be strings"));
                    auto Norm = normalizeRelativeDirPath(*S);
                    INK_RETURN_UNEXPECTED_IF(!Norm, manifestError(ManifestPath, "invalid [workspace].exclude entry '" + *S + "': " + Norm.error()));
                    ExcludedSet.insert(std::move(*Norm));
                }
            }

            if (const auto It = WsTab->find("members"); It != WsTab->end())
            {
                const auto* Arr = It->second.asArray();
                INK_RETURN_UNEXPECTED_IF(Arr == nullptr, manifestError(ManifestPath, "[workspace].members must be an array of strings"));
                for (const auto& Elem : *Arr)
                {
                    const auto* S = Elem.asString();
                    INK_RETURN_UNEXPECTED_IF(S == nullptr, manifestError(ManifestPath, "[workspace].members entries must be strings"));
                    INK_TRY_ASSIGN(auto Expanded, expandMemberEntry(Ws.WorkspaceRootDir, *S, Ws.ManifestPath));
                    for (auto& Rel : Expanded)
                    {
                        MemberSet.insert(std::move(Rel));
                    }
                }
            }

            if (const auto It = WsTab->find("default-members"); It != WsTab->end())
            {
                HasExplicitDefaultMembers = true;
                const auto* Arr = It->second.asArray();
                INK_RETURN_UNEXPECTED_IF(Arr == nullptr, manifestError(ManifestPath, "[workspace].default-members must be an array of strings"));
                for (const auto& Elem : *Arr)
                {
                    const auto* S = Elem.asString();
                    INK_RETURN_UNEXPECTED_IF(S == nullptr, manifestError(ManifestPath, "[workspace].default-members entries must be strings"));
                    auto Norm = normalizeRelativeDirPath(*S);
                    INK_RETURN_UNEXPECTED_IF(!Norm, manifestError(ManifestPath, "invalid [workspace].default-members entry '" + *S + "': " + Norm.error()));
                    RawDefaultMembers.push_back(std::move(*Norm));
                }
            }
        }

        if (HasPackageTable)
        {
            INK_TRY_ASSIGN(auto RootPkg, parsePackageFromDocument(Root, Ws.ManifestPath, &Ws, true));
            Ws.RootPackage = std::move(RootPkg);
            MemberSet.insert(".");
        }

        for (const auto& Excl : ExcludedSet)
        {
            MemberSet.erase(Excl);
            Ws.ExcludedRelativeDirs.push_back(Excl);
        }

        Ws.MemberRelativeDirs.assign(MemberSet.begin(), MemberSet.end());
        if (HasExplicitDefaultMembers)
        {
            std::set<std::string> DefaultSet;
            for (const auto& Def : RawDefaultMembers)
            {
                INK_RETURN_UNEXPECTED_IF(!MemberSet.contains(Def), manifestError(Ws.ManifestPath, "[workspace].default-members entry '" + Def + "' is not an effective workspace member"));
                DefaultSet.insert(Def);
            }
            Ws.DefaultMemberRelativeDirs.assign(DefaultSet.begin(), DefaultSet.end());
        }
        else
        {
            Ws.DefaultMemberRelativeDirs = Ws.MemberRelativeDirs;
        }

        return Ws;
    }

    std::expected<PackageManifestSpec, core::Diagnostic> ManifestLoader::loadPackageManifest(std::string_view ManifestPath, const WorkspaceManifestSpec* Workspace)
    {
        INK_TRY_ASSIGN(const std::string Bytes, readManifestBytes(ManifestPath));
        auto Parsed = detail::parseToml(Bytes);
        if (!Parsed)
        {
            return std::unexpected(manifestError(ManifestPath, "TOML parse error at line " + std::to_string(Parsed.error().Line) + ": " + Parsed.error().Message));
        }
        std::error_code Ec;
        const fs::path NormManifest = fs::weakly_canonical(fromUtf8Path(ManifestPath), Ec);
        const std::string ManifestUtf8 = Ec ? utf8Path(fromUtf8Path(ManifestPath).lexically_normal()) : utf8Path(NormManifest);
        const bool IsRoot = (Workspace == nullptr) || (Workspace->ManifestPath == ManifestUtf8);
        return parsePackageFromDocument(*Parsed, ManifestUtf8, Workspace, IsRoot);
    }
} // namespace ink::toolchain::workspace
