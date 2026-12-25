#include "ink/sema/resolve/module_graph.h"

#include "ink/core/diagnostic/diagnostic_builder.h"
#include "ink/core/name/name_pool.h"
#include "ink/sema/diagnostics/sema_diag_emitter.h"
#include "ink/sema/resolve/builtin_names.h"
#include "ink/sema/resolve/hygiene_table.h"
#include "ink/sema/resolve/name_resolver.h"
#include "ink/sema/session/sema_session.h"

#include <algorithm>
#include <unordered_set>

namespace ink::sema
{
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
        return Found != EdgesByModule.end() ? std::span<const ModuleDepEdge>(Found->second) : std::span<const ModuleDepEdge>{};
    }

    std::string_view ModuleGraph::packageOf(ModuleId Id) const noexcept
    {
        const auto Found = PackageByModule.find(Id.Index);
        return Found != PackageByModule.end() ? std::string_view(Found->second) : std::string_view{};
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
                    if (NextColor == 0 && Self(Self, Next))
                    {
                        return true;
                    }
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
            if (Color[Node] == 0 && Dfs(Dfs, Node))
            {
                return true;
            }
        }
        return false;
    }

    ModulePathResolver::ModulePathResolver(SemaSession& Session)
        : Session(Session)
    {
    }

    std::expected<ResolvedModuleTarget, core::Diagnostic> ModulePathResolver::resolveAbsolutePath(std::span<const core::Name> Segments, core::SourceId Source, core::SourceRange Span) const
    {
        std::string FullPath;
        for (std::size_t Index = 0; Index < Segments.size(); ++Index)
        {
            const std::string_view Seg = core::NamePool::instance().text(Segments[Index]);
            if (Index > 0U)
            {
                FullPath.push_back('.');
            }
            FullPath.append(Seg);
            if (Seg == "mod")
            {
                return std::unexpected(core::makeDiagnosticBuilder<core::DiagnosticKind::SemaReservedModSegment>(Span, FullPath).source(Source).build());
            }
        }

        if (const std::optional<ModuleId> Found = Session.findModuleByPath(FullPath))
        {
            ModuleInterface* Mod = Session.getModule(*Found);
            ResolvedModuleTarget Target;
            Target.IsConcreteModule = Mod != nullptr && Mod->isConcreteModule();
            Target.Module = *Found;
            Target.CanonicalPath = FullPath;
            return Target;
        }
        return std::unexpected(core::makeDiagnosticBuilder<core::DiagnosticKind::SemaModuleNotFound>(Span, FullPath).source(Source).build());
    }

    std::expected<ResolvedModuleTarget, core::Diagnostic> ModulePathResolver::resolveRelativePath(ModuleId CurrentModule, std::uint32_t DotCount, std::span<const core::Name> TailSegments, core::SourceId Source, core::SourceRange Span) const
    {
        ModuleInterface* Current = Session.getModule(CurrentModule);
        if (Current == nullptr)
        {
            return std::unexpected(core::makeDiagnosticBuilder<core::DiagnosticKind::SemaModuleNotFound>(Span, "").source(Source).build());
        }
        std::vector<std::string> Parts;
        const std::string_view PathView = Current->canonicalPath();
        std::size_t Start = 0U;
        while (Start <= PathView.size())
        {
            const std::size_t Dot = PathView.find('.', Start);
            if (Dot == std::string_view::npos)
            {
                Parts.emplace_back(PathView.substr(Start));
                break;
            }
            Parts.emplace_back(PathView.substr(Start, Dot - Start));
            Start = Dot + 1U;
        }
        if (!Current->isDirectoryModule() && Parts.size() > 1U)
        {
            Parts.pop_back();
        }
        const std::uint32_t Ascend = DotCount > 0U ? DotCount - 1U : 0U;
        if (Ascend >= Parts.size())
        {
            return std::unexpected(core::makeDiagnosticBuilder<core::DiagnosticKind::SemaRelativeImportEscapesPackage>(Span, std::string(PathView)).source(Source).build());
        }
        Parts.resize(Parts.size() - Ascend);
        for (core::Name Seg : TailSegments)
        {
            const std::string_view Text = core::NamePool::instance().text(Seg);
            if (Text == "mod")
            {
                return std::unexpected(core::makeDiagnosticBuilder<core::DiagnosticKind::SemaReservedModSegment>(Span, std::string(Text)).source(Source).build());
            }
            Parts.emplace_back(Text);
        }
        std::string Joined;
        for (std::size_t Index = 0; Index < Parts.size(); ++Index)
        {
            if (Index > 0U)
            {
                Joined.push_back('.');
            }
            Joined.append(Parts[Index]);
        }
        if (const std::optional<ModuleId> Found = Session.findModuleByPath(Joined))
        {
            ModuleInterface* Mod = Session.getModule(*Found);
            ResolvedModuleTarget Target;
            Target.IsConcreteModule = Mod != nullptr && Mod->isConcreteModule();
            Target.Module = *Found;
            Target.CanonicalPath = Joined;
            return Target;
        }
        return std::unexpected(core::makeDiagnosticBuilder<core::DiagnosticKind::SemaModuleNotFound>(Span, Joined).source(Source).build());
    }

    std::expected<std::optional<ModuleId>, ModuleLoadError> ModulePathResolver::probeSubmodule(const ResolvedModuleTarget& Parent, core::Name Segment, core::SourceId Source, core::SourceRange Span) const
    {
        static_cast<void>(Source);
        static_cast<void>(Span);
        const std::string_view Seg = core::NamePool::instance().text(Segment);
        if (Seg == "mod" || !Parent.Module.has_value())
        {
            return std::nullopt;
        }
        ModuleInterface* Mod = Session.getModule(*Parent.Module);
        if (Mod == nullptr)
        {
            return std::nullopt;
        }
        return Mod->probeChildModule(Segment);
    }

    ImportBinder::ImportBinder(SemaSession& Session, ModulePathResolver& PathResolver)
        : Session(Session),
          PathResolver(PathResolver)
    {
    }

    bool ImportBinder::collectModuleImports(ModuleId Module, std::span<const frontend::ast::Decl* const> TopLevelItems)
    {
        const auto* Provider = Session.getSourceModule(Module);
        if (Provider == nullptr)
        {
            return false;
        }
        const auto Source = Provider->sourceId();
        auto& Imports = ResolvedImports[Module.Index];
        Imports.clear();
        bool Ok = true;
        const auto Collect = [&](std::expected<ResolvedModuleTarget, core::Diagnostic> Target, core::SourceRange Span, const frontend::ast::DottedAsName* Direct, const frontend::ast::FromImportDecl* From)
        {
            if (!Target)
            {
                static_cast<void>(Session.diagEmitter().emitErrorDiagnostic(std::move(Target.error())));
                Ok = false;
                return;
            }
            if (!Target->Module || (Direct != nullptr && !Target->IsConcreteModule))
            {
                static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaModuleNotFound>(Source, Span, {}, Target->CanonicalPath));
                Ok = false;
                return;
            }
            if (*Target->Module == Module)
            {
                static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaSelfModuleImport>(Source, Span, {}, Target->CanonicalPath));
                Ok = false;
                return;
            }
            if (Direct != nullptr || From->IsWildcard)
            {
                Session.moduleGraph().addDependency(Module, ModuleDepEdge{*Target->Module, ModuleDepKind::ExplicitImport, Source, Span});
                Imports.push_back(ResolvedImport{Module, Source, Span, *Target, Direct, nullptr, {}});
                return;
            }
            for (const auto& Item : From->Items)
            {
                auto Child = PathResolver.probeSubmodule(*Target, Item.Name, Source, Item.Span);
                if (!Child)
                {
                    Session.recordModuleLoadFailure(std::move(Child.error()));
                    Ok = false;
                    continue;
                }
                if (*Child == Module)
                {
                    static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaSelfModuleImport>(Source, Item.Span, {}, Target->CanonicalPath));
                    Ok = false;
                    continue;
                }
                if (*Child)
                {
                    Session.moduleGraph().addDependency(Module, ModuleDepEdge{**Child, ModuleDepKind::ExplicitImport, Source, Item.Span});
                }
                Session.moduleGraph().addDependency(Module, ModuleDepEdge{*Target->Module, *Child ? ModuleDepKind::DisambiguationProbe : ModuleDepKind::ExplicitImport, Source, Item.Span});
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
        if (!Builtin || Found == ResolvedImports.end())
        {
            return Aliases;
        }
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
            if (Found == Members.end())
            {
                return;
            }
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
            const bool SameScc = !Scc.empty() && std::ranges::find(Scc, *Import.Target.Module) != Scc.end();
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
            if (std::ranges::find(Scc, Import.Importer) == Scc.end())
            {
                PendingSameSccImports.push_back(std::move(Import));
                continue;
            }
            Ok = bindImport(Import, !IsFinalPass) && Ok;
        }
        return Ok;
    }

    bool ImportBinder::bindImport(const ResolvedImport& Import, bool AllowDefer)
    {
        const auto Importer = Import.Importer;
        const auto Source = Import.Source;
        const auto Span = Import.Span;
        const auto& Target = Import.Target;
        const auto TargetId = *Target.Module;
        const auto* ImporterMod = Session.getSourceModule(Importer);
        auto* TargetMod = Session.getModule(TargetId);
        if (ImporterMod == nullptr || TargetMod == nullptr)
        {
            return false;
        }
        if (const auto* Direct = Import.Direct)
        {
            const bool Bound = Direct->Alias != core::NAME_None ? Session.nameResolver().bindModuleAlias(Importer, Direct->Alias, TargetId, Source, Span) : Session.nameResolver().bindNamespacePath(Importer, Direct->Path.Segments, TargetId, Source, Span);
            if (!Bound)
            {
                return false;
            }
            return true;
        }
        const auto* Item = Import.Item;
        if (!Target.IsConcreteModule)
        {
            if (Item == nullptr)
            {
                static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaWildcardImportNonModule>(Source, Span, {}, Target.CanonicalPath));
                return false;
            }
            const auto LocalName = Item->Alias != core::NAME_None ? Item->Alias : Item->Name;
            if (Import.Submodule)
            {
                return Session.nameResolver().bindModuleAlias(Importer, LocalName, *Import.Submodule, Source, Span);
            }
            static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaUndefinedSymbol>(Source, Span, {}, std::string(core::NamePool::instance().text(Item->Name))));
            return false;
        }
        if (AllowDefer && !TargetMod->isLoadedFromMetadata())
        {
            // Defer all same-SCC concrete-module from-imports until declaration attributes (including #[init]) are decoded across the SCC.
            PendingSameSccImports.push_back(Import);
            return true;
        }
        auto Exported = Item != nullptr ? TargetMod->lookupExportedDecls(Item->Name) : TargetMod->allExportedDecls();
        if (!Exported)
        {
            Session.recordModuleLoadFailure(std::move(Exported.error()));
            return false;
        }
        const auto LocalName = Item == nullptr ? core::NAME_None : (Item->Alias != core::NAME_None ? Item->Alias : Item->Name);
        if (Import.Submodule)
        {
            if (!Exported->empty())
            {
                static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaFromImportSubmoduleDeclConflict>(Source, Span, {}, std::string(core::NamePool::instance().text(Item->Name)), Target.CanonicalPath));
                return false;
            }
            return Session.nameResolver().bindModuleAlias(Importer, LocalName, *Import.Submodule, Source, Span);
        }
        if (Item != nullptr && Exported->empty())
        {
            if (AllowDefer && !TargetMod->isLoadedFromMetadata())
            {
                PendingSameSccImports.push_back(Import);
                return true;
            }
            auto Hidden = TargetMod->probeHiddenDeclPresence(Item->Name);
            if (!Hidden.has_value())
            {
                Session.recordModuleLoadFailure(std::move(Hidden.error()));
                return false;
            }
            const std::string NameStr(core::NamePool::instance().text(Item->Name));
            if (hasHiddenDeclFlag(*Hidden, HiddenDeclPresence::HasInitHook))
            {
                static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaImportInitHookForbidden>(Source, Span, {}, NameStr, Target.CanonicalPath));
            }
            else if (hasHiddenDeclFlag(*Hidden, HiddenDeclPresence::HasPrivateDecl))
            {
                static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaPrivateAccessViolation>(Source, Span, {}, NameStr, Target.CanonicalPath));
            }
            else
            {
                static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaUndefinedSymbol>(Source, Span, {}, NameStr));
            }
            return false;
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
