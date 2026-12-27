#include "ink/sema/resolve/module_graph.h"

#include "ink/core/diagnostic/diagnostic_builder.h"
#include "ink/core/name/module_names.h"
#include "ink/core/name/name_pool.h"
#include "ink/core/support/expected.h"
#include "ink/core/support/macro_utils.h"
#include "ink/core/support/native_path.h"
#include "ink/frontend/tokenizer/unicode.h"
#include "ink/sema/diagnostics/sema_diag_emitter.h"
#include "ink/sema/resolve/builtin_names.h"
#include "ink/sema/resolve/extend_registry.h"
#include "ink/sema/resolve/hygiene_table.h"
#include "ink/sema/resolve/name_resolver.h"
#include "ink/sema/session/sema_session.h"

#include <algorithm>
#include <filesystem>
#include <unordered_set>

namespace ink::sema
{
    namespace
    {
        namespace fs = std::filesystem;

        std::vector<std::string> splitModulePath(std::string_view Path)
        {
            std::vector<std::string> Parts;
            INK_RETURN_IF(Path.empty(), Parts);
            std::size_t Start = 0U;
            while (Start <= Path.size())
            {
                const std::size_t Dot = Path.find('.', Start);
                if (Dot == std::string_view::npos)
                {
                    Parts.emplace_back(Path.substr(Start));
                    break;
                }
                Parts.emplace_back(Path.substr(Start, Dot - Start));
                Start = Dot + 1U;
            }
            return Parts;
        }

        std::string joinModulePath(std::span<const std::string> Parts, std::size_t Count)
        {
            std::string Joined;
            for (std::size_t Index = 0; Index < Count; ++Index)
            {
                if (Index > 0U)
                {
                    Joined.push_back('.');
                }
                Joined.append(Parts[Index]);
            }
            return Joined;
        }

        bool asciiCaseInsensitiveEquals(std::string_view Left, std::string_view Right) noexcept
        {
            INK_RETURN_IF(Left.size() != Right.size(), false);
            for (std::size_t I = 0; I < Left.size(); ++I)
            {
                const unsigned char A = static_cast<unsigned char>(Left[I]);
                const unsigned char B = static_cast<unsigned char>(Right[I]);
                const unsigned char LowA = (A >= 'A' && A <= 'Z') ? static_cast<unsigned char>(A - 'A' + 'a') : A;
                const unsigned char LowB = (B >= 'A' && B <= 'Z') ? static_cast<unsigned char>(B - 'A' + 'a') : B;
                INK_RETURN_IF(LowA != LowB, false);
            }
            return true;
        }

        bool matchesSegmentCaseOrNfc(std::string_view DiskSegment, std::string_view ExpectedNfc)
        {
            std::string Normalized;
            const std::string_view Compared = frontend::tokenizer::unicode::normalizeNfc(DiskSegment, Normalized) ? std::string_view(Normalized) : DiskSegment;
            return asciiCaseInsensitiveEquals(Compared, ExpectedNfc);
        }

        bool isStrictPathPrefix(std::string_view Path, std::string_view Prefix) noexcept
        {
            return Path.size() > Prefix.size() && Path.starts_with(Prefix) && Path[Prefix.size()] == '.';
        }

        bool isPackageDirectlyAccessible(const SemaSession& Session, std::string_view PackageName) noexcept
        {
            const auto& Direct = Session.options().DirectDependencyPackages;
            INK_RETURN_IF(!Direct.has_value(), true);
            INK_RETURN_IF(PackageName == core::BuiltinPackage || PackageName == Session.options().CurrentPackageName, true);
            return Direct->contains(std::string(PackageName));
        }

        bool isKnownPackageRoot(const SemaSession& Session, std::string_view RootSegment) noexcept
        {
            INK_RETURN_IF(RootSegment == core::BuiltinPackage, true);
            const std::string_view CurrentPkg = Session.options().CurrentPackageName;
            if (!CurrentPkg.empty())
            {
                const std::size_t Dot = CurrentPkg.find('.');
                const std::string_view First = Dot == std::string_view::npos ? CurrentPkg : CurrentPkg.substr(0, Dot);
                INK_RETURN_IF(RootSegment == First, true);
            }
            const std::size_t Count = Session.moduleCount();
            for (std::size_t I = 0; I < Count; ++I)
            {
                if (const ModuleInterface* Mod = Session.getModule(ModuleId{static_cast<std::uint32_t>(I)}))
                {
                    if (!isPackageDirectlyAccessible(Session, Mod->packageName()))
                    {
                        continue;
                    }
                    const std::string_view Pkg = Mod->packageName();
                    const std::size_t Dot = Pkg.find('.');
                    const std::string_view First = Dot == std::string_view::npos ? Pkg : Pkg.substr(0, Dot);
                    INK_RETURN_IF(RootSegment == First, true);
                }
            }
            return false;
        }

        bool hasRegisteredChildModule(const SemaSession& Session, std::string_view DirectoryCanonicalPath) noexcept
        {
            const std::size_t Count = Session.moduleCount();
            for (std::size_t I = 0; I < Count; ++I)
            {
                if (const ModuleInterface* Mod = Session.getModule(ModuleId{static_cast<std::uint32_t>(I)}))
                {
                    if (Mod->isConcreteModule() && !isPackageDirectlyAccessible(Session, Mod->packageName()))
                    {
                        continue;
                    }
                    INK_RETURN_IF(isStrictPathPrefix(Mod->canonicalPath(), DirectoryCanonicalPath), true);
                }
            }
            return false;
        }

        std::optional<std::string> findRegisteredCaseMismatch(const SemaSession& Session, std::string_view FullPath)
        {
            const std::size_t Count = Session.moduleCount();
            for (std::size_t I = 0; I < Count; ++I)
            {
                if (const ModuleInterface* Mod = Session.getModule(ModuleId{static_cast<std::uint32_t>(I)}))
                {
                    const std::string_view Candidate = Mod->canonicalPath();
                    if (Candidate != FullPath && asciiCaseInsensitiveEquals(Candidate, FullPath))
                    {
                        return std::string(Candidate);
                    }
                }
            }
            return std::nullopt;
        }

        // Inspect on-disk package root for exact NFC/case mismatches, leaf-dir conflicts,
        // leaf penetration, or empty intermediate directories without mod.ink.
        std::optional<std::expected<ResolvedModuleTarget, core::Diagnostic>> probeDiskPackagePath(const SemaSession& Session, std::span<const std::string> Segments, std::string_view FullPath, core::SourceId Source, core::SourceRange Span)
        {
            const std::string_view PackageName = Session.options().CurrentPackageName;
            const std::string_view RootDirText = Session.options().PackageRootDir;
            INK_RETURN_IF(PackageName.empty() || RootDirText.empty() || Session.options().SingleFileRootSource.has_value(), std::nullopt);
            const auto PkgParts = splitModulePath(PackageName);
            INK_RETURN_IF(PkgParts.empty() || Segments.size() <= PkgParts.size(), std::nullopt);
            for (std::size_t I = 0; I < PkgParts.size(); ++I)
            {
                INK_RETURN_IF(Segments[I] != PkgParts[I], std::nullopt);
            }
            const auto RootDirOpt = core::pathFromUtf8(RootDirText);
            INK_RETURN_IF(!RootDirOpt, std::nullopt);
            std::error_code Ec;
            INK_RETURN_IF(!fs::is_directory(*RootDirOpt, Ec) || Ec, std::nullopt);

            fs::path CurDir = *RootDirOpt;
            for (std::size_t I = PkgParts.size(); I < Segments.size(); ++I)
            {
                const std::string& Seg = Segments[I];
                const bool IsLast = I + 1U == Segments.size();
                const std::string ExpectedLeaf = Seg + ".ink";
                bool FoundExactDir = false;
                fs::path ExactDirPath;
                bool FoundExactLeaf = false;
                std::optional<std::string> MismatchDiskPath;

                for (fs::directory_iterator It(CurDir, Ec), End; !Ec && It != End; It.increment(Ec))
                {
                    const auto DiskNameOpt = core::pathToUtf8(It->path().filename());
                    if (!DiskNameOpt)
                    {
                        continue;
                    }
                    const std::string& DiskName = *DiskNameOpt;
                    std::error_code TypeEc;
                    const bool IsDir = It->is_directory(TypeEc) && !TypeEc;
                    const bool IsFile = !IsDir && It->is_regular_file(TypeEc) && !TypeEc;
                    if (IsDir)
                    {
                        if (DiskName == Seg)
                        {
                            FoundExactDir = true;
                            ExactDirPath = It->path();
                        }
                        else if (!MismatchDiskPath && matchesSegmentCaseOrNfc(DiskName, Seg))
                        {
                            MismatchDiskPath = core::pathToUtf8(It->path()).value_or(DiskName);
                        }
                    }
                    else if (IsFile)
                    {
                        if (DiskName == ExpectedLeaf)
                        {
                            FoundExactLeaf = true;
                        }
                        else if (!MismatchDiskPath && DiskName.size() > 4U && asciiCaseInsensitiveEquals(std::string_view(DiskName).substr(DiskName.size() - 4U), ".ink"))
                        {
                            const std::string_view DiskStem(DiskName.data(), DiskName.size() - 4U);
                            if (matchesSegmentCaseOrNfc(DiskStem, Seg))
                            {
                                MismatchDiskPath = core::pathToUtf8(It->path()).value_or(DiskName);
                            }
                        }
                    }
                }
                Ec.clear();

                if (!IsLast)
                {
                    if (FoundExactLeaf)
                    {
                        const std::string LeafPrefix = joinModulePath(Segments, I + 1U);
                        return std::unexpected(core::makeDiagnosticBuilder<core::DiagnosticKind::SemaSubmoduleUnderLeafModule>(Span, LeafPrefix).source(Source).build());
                    }
                    if (FoundExactDir)
                    {
                        CurDir = ExactDirPath;
                        continue;
                    }
                    if (MismatchDiskPath)
                    {
                        return std::unexpected(core::makeDiagnosticBuilder<core::DiagnosticKind::SemaModulePathCaseOrNfcMismatch>(Span, std::string(FullPath), *MismatchDiskPath).source(Source).build());
                    }
                    return std::nullopt;
                }

                bool ExactDirHasMod = false;
                std::optional<std::string> MismatchModPath;
                if (FoundExactDir)
                {
                    for (fs::directory_iterator It(ExactDirPath, Ec), End; !Ec && It != End; It.increment(Ec))
                    {
                        const auto DiskNameOpt = core::pathToUtf8(It->path().filename());
                        if (!DiskNameOpt)
                        {
                            continue;
                        }
                        std::error_code TypeEc;
                        if (!It->is_regular_file(TypeEc) || TypeEc)
                        {
                            continue;
                        }
                        if (*DiskNameOpt == core::DirectoryModuleFile)
                        {
                            ExactDirHasMod = true;
                        }
                        else if (!MismatchModPath && matchesSegmentCaseOrNfc(*DiskNameOpt, core::DirectoryModuleFile))
                        {
                            MismatchModPath = core::pathToUtf8(It->path()).value_or(*DiskNameOpt);
                        }
                    }
                    Ec.clear();
                }

                if (FoundExactLeaf && ExactDirHasMod)
                {
                    return std::unexpected(core::makeDiagnosticBuilder<core::DiagnosticKind::SemaModuleLeafDirConflict>(Span, std::string(FullPath)).source(Source).build());
                }
                if (!FoundExactLeaf && !ExactDirHasMod && MismatchDiskPath)
                {
                    return std::unexpected(core::makeDiagnosticBuilder<core::DiagnosticKind::SemaModulePathCaseOrNfcMismatch>(Span, std::string(FullPath), *MismatchDiskPath).source(Source).build());
                }
                if (!FoundExactLeaf && !ExactDirHasMod && MismatchModPath)
                {
                    return std::unexpected(core::makeDiagnosticBuilder<core::DiagnosticKind::SemaModulePathCaseOrNfcMismatch>(Span, std::string(FullPath), *MismatchModPath).source(Source).build());
                }
                if (FoundExactDir && !ExactDirHasMod && !FoundExactLeaf)
                {
                    ResolvedModuleTarget DirTarget;
                    DirTarget.IsConcreteModule = false;
                    DirTarget.CanonicalPath = std::string(FullPath);
                    DirTarget.DirectoryPath = core::pathToUtf8(ExactDirPath).value_or(std::string{});
                    return DirTarget;
                }
            }
            return std::nullopt;
        }

        std::expected<ResolvedModuleTarget, core::Diagnostic> resolveSegments(const SemaSession& Session, std::span<const std::string> Segments, core::SourceId Source, core::SourceRange Span)
        {
            INK_RETURN_UNEXPECTED_IF(Segments.empty(), core::makeDiagnosticBuilder<core::DiagnosticKind::SemaModuleNotFound>(Span, "").source(Source).build());
            const std::string FullPath = joinModulePath(Segments, Segments.size());
            for (const std::string& Seg : Segments)
            {
                INK_RETURN_UNEXPECTED_IF(Seg == core::DirectoryModuleName, core::makeDiagnosticBuilder<core::DiagnosticKind::SemaReservedModSegment>(Span, FullPath).source(Source).build());
            }

            INK_RETURN_UNEXPECTED_IF(!isKnownPackageRoot(Session, Segments.front()), core::makeDiagnosticBuilder<core::DiagnosticKind::SemaUnknownPackageRoot>(Span, Segments.front()).source(Source).build());

            // Reject penetrating beneath a leaf file module (a/b.ink -> a.b.c).
            for (std::size_t PrefixLen = 1U; PrefixLen < Segments.size(); ++PrefixLen)
            {
                const std::string Prefix = joinModulePath(Segments, PrefixLen);
                if (const std::optional<ModuleId> Ancestor = Session.findModuleByPath(Prefix))
                {
                    if (const ModuleInterface* Mod = Session.getModule(*Ancestor); Mod != nullptr && !Mod->isDirectoryModule())
                    {
                        return std::unexpected(core::makeDiagnosticBuilder<core::DiagnosticKind::SemaSubmoduleUnderLeafModule>(Span, Prefix).source(Source).build());
                    }
                }
            }

            if (const std::optional<ModuleId> Found = Session.findModuleByPath(FullPath))
            {
                const ModuleInterface* Mod = Session.getModule(*Found);
                if (Mod != nullptr && Mod->isConcreteModule() && !isPackageDirectlyAccessible(Session, Mod->packageName()))
                {
                    return std::unexpected(core::makeDiagnosticBuilder<core::DiagnosticKind::SemaModuleNotFound>(Span, FullPath).source(Source).build());
                }
                if (Mod != nullptr && !Mod->isConcreteModule() && !isPackageDirectlyAccessible(Session, Mod->packageName()) && !hasRegisteredChildModule(Session, FullPath))
                {
                    return std::unexpected(core::makeDiagnosticBuilder<core::DiagnosticKind::SemaModuleNotFound>(Span, FullPath).source(Source).build());
                }
                ResolvedModuleTarget Target;
                Target.IsConcreteModule = Mod != nullptr && Mod->isConcreteModule();
                Target.Module = *Found;
                Target.CanonicalPath = FullPath;
                return Target;
            }

            // Check on-disk structure before assuming an empty directory or missing module.
            if (auto DiskProbe = probeDiskPackagePath(Session, Segments, FullPath, Source, Span))
            {
                return std::move(*DiskProbe);
            }

            // An intermediate directory without mod.ink still allows `from dir import child;`.
            if (hasRegisteredChildModule(Session, FullPath))
            {
                ResolvedModuleTarget Target;
                Target.IsConcreteModule = false;
                Target.CanonicalPath = FullPath;
                return Target;
            }

            if (const auto Mismatch = findRegisteredCaseMismatch(Session, FullPath))
            {
                return std::unexpected(core::makeDiagnosticBuilder<core::DiagnosticKind::SemaModulePathCaseOrNfcMismatch>(Span, FullPath, *Mismatch).source(Source).build());
            }

            return std::unexpected(core::makeDiagnosticBuilder<core::DiagnosticKind::SemaModuleNotFound>(Span, FullPath).source(Source).build());
        }
    } // namespace

    void ModuleGraph::registerModule(ModuleId Id, std::string PackageName)
    {
        PackageByModule[Id.Index] = std::move(PackageName);
        EdgesByModule.try_emplace(Id.Index);
    }

    void ModuleGraph::addDependency(ModuleId From, ModuleDepEdge Edge)
    {
        EdgesByModule[From.Index].push_back(Edge);
    }

    void ModuleGraph::replaceDependencies(ModuleId From, std::vector<ModuleDepEdge> FinalEdges)
    {
        EdgesByModule[From.Index] = std::move(FinalEdges);
    }

    std::span<const ModuleDepEdge> ModuleGraph::dependenciesOf(ModuleId From) const noexcept
    {
        const auto Found = EdgesByModule.find(From.Index);
        INK_RETURN_IF(Found == EdgesByModule.end(), {});
        return Found->second;
    }

    std::string_view ModuleGraph::packageOf(ModuleId Id) const noexcept
    {
        const auto Found = PackageByModule.find(Id.Index);
        INK_RETURN_IF(Found == PackageByModule.end(), {});
        return Found->second;
    }

    bool ModuleGraph::hasPackageCycle(std::vector<std::string>& OutCyclePackages) const
    {
        std::unordered_map<std::string, std::unordered_set<std::string>> PkgAdj;
        for (const auto& [ModIdx, PkgName] : PackageByModule)
        {
            PkgAdj.try_emplace(PkgName);
            if (const auto EdgeIt = EdgesByModule.find(ModIdx); EdgeIt != EdgesByModule.end())
            {
                for (const ModuleDepEdge& Edge : EdgeIt->second)
                {
                    if (Edge.Kind == ModuleDepKind::DisambiguationProbe)
                    {
                        continue;
                    }
                    const std::string_view TargetPkg = packageOf(Edge.Target);
                    if (!TargetPkg.empty() && TargetPkg != PkgName)
                    {
                        PkgAdj[PkgName].insert(std::string(TargetPkg));
                    }
                }
            }
        }

        std::unordered_map<std::string, int> Color; // 0=unvisited, 1=visiting, 2=done
        std::vector<std::string> Path;

        auto Dfs = [&](auto&& Self, const std::string& Node) -> bool
        {
            Color[Node] = 1;
            Path.push_back(Node);
            if (const auto It = PkgAdj.find(Node); It != PkgAdj.end())
            {
                std::vector<std::string> SortedNeighbors(It->second.begin(), It->second.end());
                std::ranges::sort(SortedNeighbors);
                for (const std::string& Next : SortedNeighbors)
                {
                    const int NextColor = Color[Next];
                    if (NextColor == 1)
                    {
                        const auto Start = std::ranges::find(Path, Next);
                        OutCyclePackages.assign(Start, Path.end());
                        OutCyclePackages.push_back(Next);
                        return true;
                    }
                    INK_RETURN_IF(NextColor == 0 && Self(Self, Next), true);
                }
            }
            Path.pop_back();
            Color[Node] = 2;
            return false;
        };

        std::vector<std::string> Nodes;
        Nodes.reserve(PkgAdj.size());
        for (const auto& [Name, Neighbors] : PkgAdj)
        {
            Nodes.push_back(Name);
        }
        std::ranges::sort(Nodes);
        for (const std::string& Node : Nodes)
        {
            INK_RETURN_IF(Color[Node] == 0 && Dfs(Dfs, Node), true);
        }
        return false;
    }

    ModulePathResolver::ModulePathResolver(SemaSession& Session)
        : Session(Session)
    {
    }

    std::expected<ResolvedModuleTarget, core::Diagnostic> ModulePathResolver::resolveAbsolutePath(std::span<const core::Name> Segments, core::SourceId Source, core::SourceRange Span) const
    {
        std::vector<std::string> Parts;
        Parts.reserve(Segments.size());
        for (const core::Name Seg : Segments)
        {
            Parts.emplace_back(core::NamePool::instance().text(Seg));
        }
        return resolveSegments(Session, Parts, Source, Span);
    }

    std::expected<ResolvedModuleTarget, core::Diagnostic> ModulePathResolver::resolveRelativePath(ModuleId CurrentModule, std::uint32_t DotCount, std::span<const core::Name> TailSegments, core::SourceId Source, core::SourceRange Span) const
    {
        const ModuleInterface* Current = Session.getModule(CurrentModule);
        INK_RETURN_UNEXPECTED_IF(Current == nullptr, core::makeDiagnosticBuilder<core::DiagnosticKind::SemaModuleNotFound>(Span, "").source(Source).build());
        const std::string_view PathView = Current->canonicalPath();
        std::vector<std::string> Parts = splitModulePath(PathView);
        const std::size_t PackageSegmentCount = std::max<std::size_t>(1U, splitModulePath(Current->packageName()).size());
        if (!Current->isDirectoryModule() && Parts.size() > PackageSegmentCount)
        {
            Parts.pop_back();
        }
        const std::uint32_t Ascend = DotCount > 0U ? DotCount - 1U : 0U;
        const std::size_t DepthBelowRoot = Parts.size() >= PackageSegmentCount ? Parts.size() - PackageSegmentCount : 0U;
        INK_RETURN_UNEXPECTED_IF(Ascend > DepthBelowRoot, core::makeDiagnosticBuilder<core::DiagnosticKind::SemaRelativeImportEscapesPackage>(Span, std::string(PathView)).source(Source).build());
        Parts.resize(Parts.size() - Ascend);
        for (const core::Name Seg : TailSegments)
        {
            const std::string_view Text = core::NamePool::instance().text(Seg);
            INK_RETURN_UNEXPECTED_IF(Text == core::DirectoryModuleName, core::makeDiagnosticBuilder<core::DiagnosticKind::SemaReservedModSegment>(Span, std::string(Text)).source(Source).build());
            Parts.emplace_back(Text);
        }
        return resolveSegments(Session, Parts, Source, Span);
    }

    std::expected<std::optional<ModuleId>, ModuleLoadError> ModulePathResolver::probeSubmodule(const ResolvedModuleTarget& Parent, core::Name Segment, core::SourceId Source, core::SourceRange Span) const
    {
        static_cast<void>(Source);
        static_cast<void>(Span);
        const std::string_view Seg = core::NamePool::instance().text(Segment);
        INK_RETURN_IF(Seg.empty() || Seg == core::DirectoryModuleName, std::nullopt);
        if (Parent.Module.has_value())
        {
            ModuleInterface* Mod = Session.getModule(*Parent.Module);
            INK_RETURN_IF(Mod == nullptr, std::nullopt);
            auto Probed = Mod->probeChildModule(Segment);
            if (Probed && Probed->has_value())
            {
                if (const ModuleInterface* Child = Session.getModule(**Probed); Child != nullptr && Child->isConcreteModule() && !isPackageDirectlyAccessible(Session, Child->packageName()))
                {
                    return std::nullopt;
                }
            }
            return Probed;
        }
        if (!Parent.IsConcreteModule && !Parent.CanonicalPath.empty())
        {
            std::string ChildPath = Parent.CanonicalPath;
            ChildPath.push_back('.');
            ChildPath.append(Seg);
            const auto Found = Session.findModuleByPath(ChildPath);
            if (Found.has_value())
            {
                if (const ModuleInterface* Child = Session.getModule(*Found); Child != nullptr && Child->isConcreteModule() && !isPackageDirectlyAccessible(Session, Child->packageName()))
                {
                    return std::nullopt;
                }
            }
            return Found;
        }
        return std::nullopt;
    }

    ImportBinder::ImportBinder(SemaSession& Session, ModulePathResolver& PathResolver)
        : Session(Session),
          PathResolver(PathResolver)
    {
    }

    bool ImportBinder::collectModuleImports(ModuleId Module, std::span<const frontend::ast::Decl* const> TopLevelItems)
    {
        const auto* Provider = Session.getSourceModule(Module);
        INK_RETURN_IF(Provider == nullptr, false);
        const auto Source = Provider->sourceId();
        auto& Imports = ResolvedImports[Module.Index];
        Imports.clear();
        bool Ok = true;
        const auto Collect = [&](std::expected<ResolvedModuleTarget, core::Diagnostic> TargetRes, core::SourceRange Span, const frontend::ast::DottedAsName* Direct, const frontend::ast::FromImportDecl* From)
        {
            const auto Target = Session.diagEmitter().unwrapOrEmitError(std::move(TargetRes));
            if (!Target)
            {
                Ok = false;
                return;
            }
            if (Direct != nullptr && (!Target->Module || !Target->IsConcreteModule))
            {
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaModuleNotFound>(Source, Span, Target->CanonicalPath);
                Ok = false;
                return;
            }
            if (Target->Module && *Target->Module == Module)
            {
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaSelfModuleImport>(Source, Span, Target->CanonicalPath);
                Ok = false;
                return;
            }
            if (Direct != nullptr || From->IsWildcard)
            {
                if (Target->Module)
                {
                    Session.moduleGraph().addDependency(Module, ModuleDepEdge{*Target->Module, ModuleDepKind::ExplicitImport, Source, Span});
                }
                Imports.push_back(ResolvedImport{Module, Source, Span, *Target, Direct, nullptr, {}});
                return;
            }
            for (const auto& Item : From->Items)
            {
                const auto Child = Session.unwrapModuleLoad(PathResolver.probeSubmodule(*Target, Item.Name, Source, Item.Span));
                if (!Child)
                {
                    Ok = false;
                    continue;
                }
                if (*Child == Module)
                {
                    Session.diagEmitter().reportError<core::DiagnosticKind::SemaSelfModuleImport>(Source, Item.Span, Target->CanonicalPath);
                    Ok = false;
                    continue;
                }
                if (*Child)
                {
                    Session.moduleGraph().addDependency(Module, ModuleDepEdge{**Child, ModuleDepKind::ExplicitImport, Source, Item.Span});
                }
                if (Target->Module)
                {
                    Session.moduleGraph().addDependency(Module, ModuleDepEdge{*Target->Module, *Child ? ModuleDepKind::DisambiguationProbe : ModuleDepKind::ExplicitImport, Source, Item.Span});
                }
                Imports.push_back(ResolvedImport{Module, Source, Item.Span, *Target, nullptr, &Item, *Child});
            }
        };
        for (const auto* Node : TopLevelItems)
        {
            if (Node == nullptr)
            {
                continue;
            }
            if (const auto* Direct = frontend::ast::dynCast<frontend::ast::DirectImportDecl>(Node))
            {
                for (const auto& Target : Direct->Targets)
                {
                    Collect(PathResolver.resolveAbsolutePath(Target.Path.Segments, Source, Target.Span), Target.Span, &Target, nullptr);
                }
            }
            else if (const auto* From = frontend::ast::dynCast<frontend::ast::FromImportDecl>(Node))
            {
                const auto Span = From->getSourceRange();
                auto Target = From->RelativeDepth > 0U ? PathResolver.resolveRelativePath(Module, From->RelativeDepth, From->ModulePath.Segments, Source, Span) : PathResolver.resolveAbsolutePath(From->ModulePath.Segments, Source, Span);
                Collect(std::move(Target), Span, nullptr, From);
            }
        }
        return Ok;
    }

    BuiltinImportAliases ImportBinder::builtinAliases(ModuleId Module) const
    {
        BuiltinImportAliases Aliases;
        const auto Builtin = Session.findModuleByPath(BuiltinModulePath);
        const auto Found = ResolvedImports.find(Module.Index);
        INK_RETURN_IF(!Builtin || Found == ResolvedImports.end(), Aliases);
        for (const auto& Import : Found->second)
        {
            if (Import.Direct != nullptr && Import.Target.Module == Builtin && Import.Direct->Alias != core::NAME_None)
            {
                Aliases.Modules.insert(Import.Direct->Alias);
            }
            else if (Import.Item != nullptr)
            {
                const auto Name = Import.Item->Name;
                const auto LocalName = Import.Item->Alias == core::NAME_None ? Name : Import.Item->Alias;
                if (Import.Submodule == Builtin)
                {
                    Aliases.Modules.insert(LocalName);
                }
                else if (!Import.Submodule && Import.Target.Module == Builtin)
                {
                    Aliases.Members.emplace(LocalName, Name);
                }
            }
        }
        return Aliases;
    }

    void BuiltinImportAliases::expandAlias(std::vector<core::Name>& Path) const
    {
        if (Path.size() == 1U)
        {
            const auto Found = Members.find(Path.front());
            INK_RETURN_IF(Found == Members.end());
            Path.front() = Found->second;
        }
        else if (Path.size() == 2U && Modules.contains(Path.front()))
        {
            Path.erase(Path.begin());
        }
        else
        {
            return;
        }
        const auto Prefix = builtinModuleSegments();
        Path.insert(Path.begin(), Prefix.begin(), Prefix.end());
    }

    bool ImportBinder::bindModuleImports(ModuleId Module, std::span<const frontend::ast::Decl* const> TopLevelItems, std::span<const ModuleId> Scc)
    {
        bool Ok = ResolvedImports.contains(Module.Index) || collectModuleImports(Module, TopLevelItems);
        for (const auto& Import : ResolvedImports[Module.Index])
        {
            const bool SameScc = !Scc.empty() && Import.Target.Module.has_value() && std::ranges::contains(Scc, *Import.Target.Module);
            Ok = bindImport(Import, SameScc) && Ok;
        }
        return Ok;
    }

    bool ImportBinder::rebindDeferredSameSccImports(std::span<const ModuleId> Scc, bool IsFinalPass)
    {
        bool Ok = true;
        std::vector<ResolvedImport> Batch;
        Batch.swap(PendingSameSccImports);
        for (auto& Import : Batch)
        {
            if (!std::ranges::contains(Scc, Import.Importer))
            {
                PendingSameSccImports.push_back(std::move(Import));
                continue;
            }
            Ok = bindImport(Import, !IsFinalPass, false) && Ok;
        }
        return Ok;
    }

    bool ImportBinder::rebindModuleSccImports(std::span<const ModuleId> Scc, bool IsFinalPass)
    {
        bool Ok = true;
        for (const ModuleId Importer : Scc)
        {
            Session.nameResolver().resetImportBindings(Importer);
            std::vector<ModulePendingImportLink> Links;
            if (!IsFinalPass)
            {
                if (const auto Found = ResolvedImports.find(Importer.Index); Found != ResolvedImports.end())
                {
                    for (const ResolvedImport& Imp : Found->second)
                    {
                        if (Imp.Direct != nullptr || !Imp.Target.IsConcreteModule || !Imp.Target.Module.has_value())
                        {
                            continue;
                        }
                        if (!std::ranges::contains(Scc, *Imp.Target.Module))
                        {
                            continue;
                        }
                        if (Imp.Item == nullptr)
                        {
                            Links.push_back(ModulePendingImportLink{*Imp.Target.Module, core::NAME_None, core::NAME_None, true});
                        }
                        else
                        {
                            const core::Name LocalName = Imp.Item->Alias != core::NAME_None ? Imp.Item->Alias : Imp.Item->Name;
                            Links.push_back(ModulePendingImportLink{*Imp.Target.Module, Imp.Item->Name, LocalName, false});
                        }
                    }
                }
            }
            Session.nameResolver().setPendingImportLinks(Importer, std::move(Links));

            if (const auto Found = ResolvedImports.find(Importer.Index); Found != ResolvedImports.end())
            {
                AttemptDiagnostics SpecDiags;
                std::optional<AttemptScopeGuard> Guard;
                if (!IsFinalPass)
                {
                    Guard.emplace(Session.diagEmitter(), SpecDiags);
                }
                std::vector<ModuleDepEdge> FinalEdges;
                for (const ModuleDepEdge& Existing : Session.moduleGraph().dependenciesOf(Importer))
                {
                    if (Existing.Kind == ModuleDepKind::ImplicitBuiltin || Existing.Kind == ModuleDepKind::ImplicitCore)
                    {
                        FinalEdges.push_back(Existing);
                    }
                }
                for (const ResolvedImport& Imp : Found->second)
                {
                    const bool IsSameScc = Imp.Target.Module.has_value() && std::ranges::contains(Scc, *Imp.Target.Module);
                    bool Bound = true;
                    if (IsFinalPass && !IsSameScc)
                    {
                        // Non-SCC imports already emitted any diagnostics during initial bindModuleImports.
                        AttemptDiagnostics SilentExternal;
                        AttemptScopeGuard SilentGuard(Session.diagEmitter(), SilentExternal);
                        Bound = bindImport(Imp, false, false);
                        SilentGuard.finish(AttemptDisposition::Discard);
                    }
                    else
                    {
                        Bound = bindImport(Imp, false, !IsFinalPass);
                    }
                    if (IsFinalPass && IsSameScc)
                    {
                        Ok = Bound && Ok;
                    }
                    if (Imp.Direct != nullptr || Imp.Item == nullptr)
                    {
                        if (Imp.Target.Module)
                        {
                            FinalEdges.push_back(ModuleDepEdge{*Imp.Target.Module, ModuleDepKind::ExplicitImport, Imp.Source, Imp.Span});
                        }
                    }
                    else
                    {
                        if (Imp.Submodule)
                        {
                            FinalEdges.push_back(ModuleDepEdge{*Imp.Submodule, ModuleDepKind::ExplicitImport, Imp.Source, Imp.Span});
                        }
                        if (Imp.Target.Module)
                        {
                            FinalEdges.push_back(ModuleDepEdge{*Imp.Target.Module, Imp.Submodule ? ModuleDepKind::DisambiguationProbe : ModuleDepKind::ExplicitImport, Imp.Source, Imp.Span});
                        }
                    }
                }
                Session.moduleGraph().replaceDependencies(Importer, std::move(FinalEdges));
                if (Guard.has_value())
                {
                    Guard->finish(AttemptDisposition::Discard);
                }
            }
        }
        return Ok;
    }

    bool ImportBinder::bindImport(const ResolvedImport& Import, bool AllowDefer, bool SuppressMissingForSpeculation)
    {
        const auto Importer = Import.Importer;
        const auto Source = Import.Source;
        const auto Span = Import.Span;
        const auto& Target = Import.Target;
        const auto* ImporterMod = Session.getSourceModule(Importer);
        INK_RETURN_IF(ImporterMod == nullptr, false);
        if (const auto* Direct = Import.Direct)
        {
            INK_RETURN_IF(!Target.Module.has_value(), false);
            const auto TargetId = *Target.Module;
            const bool Bound = Direct->Alias != core::NAME_None ? Session.nameResolver().bindModuleAlias(Importer, Direct->Alias, TargetId, Source, Span) : Session.nameResolver().bindNamespacePath(Importer, Direct->Path.Segments, TargetId, Source, Span);
            INK_RETURN_IF(!Bound, false);
            Session.extendRegistry().activateModuleExtensions(Importer, TargetId);
            return true;
        }
        const auto* Item = Import.Item;
        if (!Target.IsConcreteModule)
        {
            if (Item == nullptr)
            {
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaWildcardImportNonModule>(Source, Span, Target.CanonicalPath);
                return false;
            }
            const auto LocalName = Item->Alias != core::NAME_None ? Item->Alias : Item->Name;
            if (Import.Submodule)
            {
                INK_RETURN_IF(!Session.nameResolver().bindModuleAlias(Importer, LocalName, *Import.Submodule, Source, Span), false);
                Session.extendRegistry().activateModuleExtensions(Importer, *Import.Submodule);
                return true;
            }
            Session.diagEmitter().reportError<core::DiagnosticKind::SemaUndefinedSymbol>(Source, Span, core::NamePool::instance().text(Item->Name));
            return false;
        }
        INK_RETURN_IF(!Target.Module.has_value(), false);
        const auto TargetId = *Target.Module;
        auto* TargetMod = Session.getModule(TargetId);
        INK_RETURN_IF(TargetMod == nullptr, false);
        if (AllowDefer && !TargetMod->isLoadedFromMetadata())
        {
            // Defer all same-SCC concrete-module from-imports until declaration attributes (including #[init]) are decoded across the SCC.
            PendingSameSccImports.push_back(Import);
            return true;
        }
        const auto Exported = Session.unwrapModuleLoad(Item != nullptr ? TargetMod->lookupExportedDecls(Item->Name) : TargetMod->allExportedDecls());
        INK_RETURN_IF(!Exported, false);
        const auto LocalName = Item == nullptr ? core::NAME_None : (Item->Alias != core::NAME_None ? Item->Alias : Item->Name);
        if (Import.Submodule)
        {
            if (!Exported->empty())
            {
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaFromImportSubmoduleDeclConflict>(Source, Span, core::NamePool::instance().text(Item->Name), Target.CanonicalPath);
                return false;
            }
            INK_RETURN_IF(!Session.nameResolver().bindModuleAlias(Importer, LocalName, *Import.Submodule, Source, Span), false);
            Session.extendRegistry().activateModuleExtensions(Importer, *Import.Submodule);
            return true;
        }
        if (Item != nullptr && Exported->empty())
        {
            if (SuppressMissingForSpeculation)
            {
                return true;
            }
            const auto Hidden = Session.unwrapModuleLoad(TargetMod->probeHiddenDeclPresence(Item->Name));
            INK_RETURN_IF(!Hidden, false);
            const std::string NameStr(core::NamePool::instance().text(Item->Name));
            if (hasHiddenDeclFlag(*Hidden, HiddenDeclPresence::HasInitHook))
            {
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaImportInitHookForbidden>(Source, Span, NameStr, Target.CanonicalPath);
            }
            else if (hasHiddenDeclFlag(*Hidden, HiddenDeclPresence::HasPrivateDecl))
            {
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaPrivateAccessViolation>(Source, Span, NameStr, Target.CanonicalPath);
            }
            else
            {
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaUndefinedSymbol>(Source, Span, NameStr);
            }
            return false;
        }
        if (Item == nullptr)
        {
            Session.extendRegistry().activateModuleExtensions(Importer, TargetId);
        }
        const auto Hygiene = Session.hygieneTable().rootHygieneForModule(Importer);
        bool Ok = true;
        for (hir::DefId Def : *Exported)
        {
            const auto* Header = Session.findLoadedDeclHeader(Def);
            if (Header == nullptr || Header->Name == core::NAME_None)
            {
                continue;
            }
            ScopeBindingEntry Entry;
            Entry.Def = Def;
            Entry.Hygiene = Hygiene;
            Entry.IsImported = true;
            Entry.IsWildcardImport = Item == nullptr;
            Entry.ImportSource = Source;
            Entry.ImportSpan = Span;
            Ok = Session.nameResolver().declareSymbol(ImporterMod->rootScope(), Item != nullptr ? LocalName : Header->Name, Entry, Source, Span) && Ok;
        }
        return Ok;
    }
} // namespace ink::sema
