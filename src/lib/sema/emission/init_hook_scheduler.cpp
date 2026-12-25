#include "ink/sema/emission/init_hook_scheduler.h"

#include "ink/core/diagnostic/diagnostic.h"
#include "ink/core/support/graph_scc.h"
#include "ink/sema/resolve/module_graph.h"
#include "ink/sema/session/module_interface.h"
#include "ink/sema/session/sema_session.h"

#include <algorithm>
#include <limits>
#include <map>
#include <queue>
#include <unordered_map>

namespace ink::sema
{
    namespace
    {
        struct PrioritySite
        {
                std::size_t ModIdx;
                core::SourceId Source;
                core::SourceRange Span;
        };

        // Both package validation and program scheduling operate on dependency -> user edges.
        class InitDependencyGraph
        {
            public:
                explicit InitDependencyGraph(std::span<const std::string> Paths)
                    : Paths(Paths),
                      Adj(Paths.size())
                {
                }

                void addDependency(std::size_t User, std::size_t Dependency)
                {
                    if (User != Dependency)
                    {
                        Adj[Dependency].push_back(User);
                    }
                }

                void finalize()
                {
                    const auto Less = [&](std::size_t Left, std::size_t Right)
                    {
                        return lessModule(Left, Right);
                    };
                    for (auto& Neighbors : Adj)
                    {
                        std::sort(Neighbors.begin(), Neighbors.end(), Less);
                        Neighbors.erase(std::unique(Neighbors.begin(), Neighbors.end()), Neighbors.end());
                    }
                    Condensation = core::computeCondensationGraph(Paths.size(), Adj, Less);
                }

                const core::CondensationGraph& components() const noexcept
                {
                    return Condensation;
                }

                std::expected<std::vector<std::optional<std::size_t>>, core::Diagnostic> markHookModules(std::int64_t Priority, std::vector<PrioritySite>& Sites) const
                {
                    // Select the first conflicting component and its first two distinct hook owners.
                    const auto Less = [&](const PrioritySite& Left, const PrioritySite& Right)
                    {
                        const auto A = Condensation.ComponentOf[Left.ModIdx];
                        const auto B = Condensation.ComponentOf[Right.ModIdx];
                        return A == B ? lessModule(Left.ModIdx, Right.ModIdx) : lessModule(Condensation.Components[A].front(), Condensation.Components[B].front());
                    };
                    std::stable_sort(Sites.begin(), Sites.end(), Less);
                    std::vector<std::optional<std::size_t>> Marked(Condensation.Components.size());
                    for (const auto& Site : Sites)
                    {
                        auto& First = Marked[Condensation.ComponentOf[Site.ModIdx]];
                        if (First && *First != Site.ModIdx)
                        {
                            std::string Cycle = Paths[*First];
                            appendPath(Cycle, *First, Site.ModIdx);
                            appendPath(Cycle, Site.ModIdx, *First);
                            auto Builder = core::makeDiagnosticBuilder<core::DiagnosticKind::SemaInitHookPriorityGroupCycle>(Site.Span, Priority, Cycle);
                            if (Site.Source.valid())
                            {
                                Builder.source(Site.Source);
                            }
                            return std::unexpected(std::move(Builder).build());
                        }
                        First = Site.ModIdx;
                    }
                    return Marked;
                }

            private:
                bool lessModule(std::size_t Left, std::size_t Right) const
                {
                    return InitHookScheduler::compareCanonicalModuleSegments(Paths[Left], Paths[Right]) < 0;
                }

                // Endpoints are in the same SCC. Canonical neighbor order breaks shortest-path ties.
                void appendPath(std::string& Cycle, std::size_t Start, std::size_t End) const
                {
                    std::vector<std::size_t> Previous(Paths.size(), Paths.size());
                    std::queue<std::size_t> Pending;
                    Previous[Start] = Start;
                    Pending.push(Start);
                    while (Previous[End] == Paths.size())
                    {
                        const auto From = Pending.front();
                        Pending.pop();
                        for (const auto To : Adj[From])
                        {
                            if (Previous[To] == Paths.size() && Condensation.ComponentOf[To] == Condensation.ComponentOf[Start])
                            {
                                Previous[To] = From;
                                Pending.push(To);
                            }
                        }
                    }
                    std::vector<std::size_t> Path;
                    for (auto I = End; I != Start; I = Previous[I])
                    {
                        Path.push_back(I);
                    }
                    for (auto It = Path.rbegin(); It != Path.rend(); ++It)
                    {
                        Cycle += " -> ";
                        Cycle += Paths[*It];
                    }
                }

                std::span<const std::string> Paths;
                std::vector<std::vector<std::size_t>> Adj;
                core::CondensationGraph Condensation;
        };
        struct ScheduledHookItem
        {
                bool IsInstance = false;
                std::vector<std::uint8_t> HostPathBytes;
                std::uint32_t ExpandedOrder = 0U;
                std::string MangledHookSymbol;
        };

        bool lessScheduledHook(const ScheduledHookItem& Left, const ScheduledHookItem& Right) noexcept
        {
            if (Left.IsInstance != Right.IsInstance)
            {
                return !Left.IsInstance;
            }
            if (Left.IsInstance && Left.HostPathBytes != Right.HostPathBytes)
            {
                return Left.HostPathBytes < Right.HostPathBytes;
            }
            if (Left.ExpandedOrder != Right.ExpandedOrder)
            {
                return Left.ExpandedOrder < Right.ExpandedOrder;
            }
            return Left.MangledHookSymbol < Right.MangledHookSymbol;
        }

        std::expected<std::vector<ProgramStaticExitDesc>, core::Diagnostic> scheduleStaticExits(std::span<const ProgramStaticExitDesc> AllStaticExits)
        {
            std::unordered_map<std::string, ProgramStaticExitDesc> ExitsByKey;
            for (const ProgramStaticExitDesc& Exit : AllStaticExits)
            {
                std::string KeyStr(reinterpret_cast<const char*>(Exit.StorageKey.data()), Exit.StorageKey.size());
                const auto [It, Inserted] = ExitsByKey.try_emplace(std::move(KeyStr), Exit);
                if (!Inserted && It->second != Exit)
                {
                    return std::unexpected(core::makeDiagnosticBuilder<core::DiagnosticKind::CodeGenProgramLinkConflict>({}, Exit.StorageSymbol, "conflicting static exit descriptors for the same storage key").build());
                }
            }

            std::vector<ProgramStaticExitDesc> Ordered;
            Ordered.reserve(ExitsByKey.size());
            for (auto& [Key, Val] : ExitsByKey)
            {
                static_cast<void>(Key);
                Ordered.push_back(std::move(Val));
            }
            std::sort(Ordered.begin(), Ordered.end(), [](const ProgramStaticExitDesc& A, const ProgramStaticExitDesc& B)
                      {
                          if (A.OrderGroup == ProgramStaticExitDesc::Group::Allocator && B.OrderGroup != ProgramStaticExitDesc::Group::Allocator)
                          {
                              return true;
                          }
                          if (B.OrderGroup == ProgramStaticExitDesc::Group::Allocator && A.OrderGroup != ProgramStaticExitDesc::Group::Allocator)
                          {
                              return false;
                          }
                          const int ModCmp = InitHookScheduler::compareCanonicalModuleSegments(A.CanonicalModulePath, B.CanonicalModulePath);
                          if (ModCmp != 0)
                          {
                              return ModCmp < 0;
                          }
                          if (A.OrderGroup != B.OrderGroup)
                          {
                              return static_cast<std::uint8_t>(A.OrderGroup) < static_cast<std::uint8_t>(B.OrderGroup);
                          }
                          if (A.OwnerPath != B.OwnerPath)
                          {
                              return A.OwnerPath < B.OwnerPath;
                          }
                          return A.Ordinal < B.Ordinal;
                      });
            return Ordered;
        }

        std::expected<std::vector<ProgramInstanceStartupDesc>, core::Diagnostic> deduplicateInstanceStartups(std::span<const ProgramInstanceStartupDesc> AllInstanceStartups)
        {
            std::unordered_map<std::string, ProgramInstanceStartupDesc> ByHostPath;
            std::vector<ProgramInstanceStartupDesc> Unique;
            Unique.reserve(AllInstanceStartups.size());
            for (const ProgramInstanceStartupDesc& Inst : AllInstanceStartups)
            {
                std::string KeyStr(reinterpret_cast<const char*>(Inst.HostPathBytes.data()), Inst.HostPathBytes.size());
                const auto [It, Inserted] = ByHostPath.try_emplace(std::move(KeyStr), Inst);
                if (!Inserted)
                {
                    if (It->second != Inst)
                    {
                        return std::unexpected(core::makeDiagnosticBuilder<core::DiagnosticKind::CodeGenProgramLinkConflict>({}, Inst.CanonicalModulePath, "conflicting instance startup descriptors for the same host path").build());
                    }
                    continue;
                }
                Unique.push_back(Inst);
            }
            return Unique;
        }

        std::expected<void, core::Diagnostic> scheduleHookPriorityGroup(const InitDependencyGraph& Graph, std::span<const std::string> Modules, std::int64_t Prio, const std::unordered_map<std::size_t, std::vector<ScheduledHookItem>>& GroupMods, std::vector<std::string>& OutSymbols)
        {
            if (GroupMods.size() == 1U)
            {
                auto Hooks = GroupMods.begin()->second;
                std::sort(Hooks.begin(), Hooks.end(), lessScheduledHook);
                for (const auto& Hook : Hooks)
                {
                    OutSymbols.push_back(Hook.MangledHookSymbol);
                }
                return {};
            }

            std::vector<PrioritySite> Sites;
            Sites.reserve(GroupMods.size());
            for (const auto& [MIdx, List] : GroupMods)
            {
                static_cast<void>(List);
                Sites.push_back({MIdx, {}, {}});
            }
            auto Marked = Graph.markHookModules(Prio, Sites);
            if (!Marked)
            {
                return std::unexpected(std::move(Marked.error()));
            }
            const auto& MarkedModOfComp = *Marked;
            const auto& Condensation = Graph.components();
            const auto& CompAdj = Condensation.ComponentAdj;

            std::vector<std::size_t> InDeg = Condensation.ComponentInDegree;
            std::queue<std::size_t> UnmarkedReady;
            auto CmpMarked = [&](std::size_t A, std::size_t B)
            {
                return InitHookScheduler::compareCanonicalModuleSegments(Modules[*MarkedModOfComp[A]], Modules[*MarkedModOfComp[B]]) > 0;
            };
            std::priority_queue<std::size_t, std::vector<std::size_t>, decltype(CmpMarked)> MarkedHeap(CmpMarked);

            for (std::size_t I = 0; I < Condensation.Components.size(); ++I)
            {
                if (InDeg[I] == 0U)
                {
                    if (MarkedModOfComp[I].has_value())
                    {
                        MarkedHeap.push(I);
                    }
                    else
                    {
                        UnmarkedReady.push(I);
                    }
                }
            }

            auto DrainUnmarked = [&]()
            {
                while (!UnmarkedReady.empty())
                {
                    const std::size_t U = UnmarkedReady.front();
                    UnmarkedReady.pop();
                    for (const std::size_t V : CompAdj[U])
                    {
                        if (--InDeg[V] == 0U)
                        {
                            if (MarkedModOfComp[V].has_value())
                            {
                                MarkedHeap.push(V);
                            }
                            else
                            {
                                UnmarkedReady.push(V);
                            }
                        }
                    }
                }
            };

            DrainUnmarked();
            while (!MarkedHeap.empty())
            {
                const std::size_t CompId = MarkedHeap.top();
                MarkedHeap.pop();
                const std::size_t MIdx = *MarkedModOfComp[CompId];
                auto Hooks = GroupMods.at(MIdx);
                std::sort(Hooks.begin(), Hooks.end(), lessScheduledHook);
                for (const auto& Hook : Hooks)
                {
                    OutSymbols.push_back(Hook.MangledHookSymbol);
                }
                for (const std::size_t V : CompAdj[CompId])
                {
                    if (--InDeg[V] == 0U)
                    {
                        if (MarkedModOfComp[V].has_value())
                        {
                            MarkedHeap.push(V);
                        }
                        else
                        {
                            UnmarkedReady.push(V);
                        }
                    }
                }
                DrainUnmarked();
            }

            return {};
        }

        void scheduleDynamicInits(const InitDependencyGraph& Graph, std::span<const std::string> Modules, const std::unordered_map<std::size_t, std::string>& DynSymbolByMod, std::unordered_map<std::size_t, std::vector<std::pair<std::vector<std::uint8_t>, ProgramInstanceActionDesc>>>& InstanceDynInitsByMod, std::vector<std::string>& OutSymbols)
        {
            const auto& Condensation = Graph.components();
            const auto& Comps = Condensation.Components;
            const std::vector<std::size_t> CompOrder = core::topologicalOrderCondensation(Condensation, [&](std::size_t A, std::size_t B)
                                                                                          {
                                                                                              return InitHookScheduler::compareCanonicalModuleSegments(Modules[Comps[A].front()], Modules[Comps[B].front()]) < 0;
                                                                                          });
            for (const std::size_t CompId : CompOrder)
            {
                for (const std::size_t MIdx : Comps[CompId])
                {
                    if (const auto It = DynSymbolByMod.find(MIdx); It != DynSymbolByMod.end())
                    {
                        OutSymbols.push_back(It->second);
                    }
                    if (const auto InstIt = InstanceDynInitsByMod.find(MIdx); InstIt != InstanceDynInitsByMod.end())
                    {
                        auto& Actions = InstIt->second;
                        std::sort(Actions.begin(), Actions.end(), [](const auto& Left, const auto& Right)
                                  {
                                      if (Left.first != Right.first)
                                      {
                                          return Left.first < Right.first;
                                      }
                                      if (Left.second.ExpandedOrder != Right.second.ExpandedOrder)
                                      {
                                          return Left.second.ExpandedOrder < Right.second.ExpandedOrder;
                                      }
                                      return Left.second.MangledActionSymbol < Right.second.MangledActionSymbol;
                                  });
                        for (const auto& [HostPath, Action] : Actions)
                        {
                            static_cast<void>(HostPath);
                            OutSymbols.push_back(Action.MangledActionSymbol);
                        }
                    }
                }
            }
        }
    } // namespace

    int InitHookScheduler::compareCanonicalModuleSegments(std::string_view LeftPath, std::string_view RightPath) noexcept
    {
        std::size_t LPos = 0U;
        std::size_t RPos = 0U;
        while (LPos < LeftPath.size() && RPos < RightPath.size())
        {
            const std::size_t LDot = LeftPath.find('.', LPos);
            const std::size_t RDot = RightPath.find('.', RPos);
            const std::string_view LSeg = LDot == std::string_view::npos ? LeftPath.substr(LPos) : LeftPath.substr(LPos, LDot - LPos);
            const std::string_view RSeg = RDot == std::string_view::npos ? RightPath.substr(RPos) : RightPath.substr(RPos, RDot - RPos);
            const int Cmp = LSeg.compare(RSeg);
            if (Cmp != 0)
            {
                return Cmp < 0 ? -1 : 1;
            }
            LPos = LDot == std::string_view::npos ? LeftPath.size() : LDot + 1U;
            RPos = RDot == std::string_view::npos ? RightPath.size() : RDot + 1U;
        }
        if (LPos == LeftPath.size() && RPos == RightPath.size())
        {
            return 0;
        }
        return LPos == LeftPath.size() ? -1 : 1;
    }

    InitHookScheduler::InitHookScheduler(const SemaSession& Session)
        : Session(Session)
    {
    }

    std::expected<void, core::Diagnostic> InitHookScheduler::buildModuleDynamicInitEntries(hir::HirModule& Module, std::span<const DynamicInitCandidate> Candidates) const
    {
        std::vector<DynamicInitCandidate> Ordered(Candidates.begin(), Candidates.end());
        std::sort(Ordered.begin(), Ordered.end(), [](const DynamicInitCandidate& Left, const DynamicInitCandidate& Right)
                  {
                      return Left.Path < Right.Path;
                  });

        for (std::uint32_t Index = 0; Index < Ordered.size(); ++Index)
        {
            const hir::HirGlobalVar* Global = Ordered[Index].Global;
            if (Global == nullptr || Global->DynamicInitBody == nullptr)
            {
                continue;
            }
            hir::HirDynamicInitEntry Entry;
            Entry.TargetDecl = Global->GlobalDef;
            Entry.InstanceKey = Global->HostInstanceKey;
            Entry.ExpandedOrder = Index;
            Module.addDynamicInitEntry(Entry);
        }
        return {};
    }

    std::expected<std::vector<hir::HirInitHookEntry>, core::Diagnostic> InitHookScheduler::validateAndCollectPackageInitHooks(std::span<const ModuleId> PackageModules, std::span<const InitHookCandidate> Candidates, std::span<const hir::HirInstanceStartupPlan> InstanceStartups) const
    {
        std::vector<std::string> ModulePaths;
        ModulePaths.reserve(PackageModules.size());
        std::unordered_map<ModuleId, std::size_t> ModIndexById;
        std::unordered_map<std::string, std::size_t> ModIndexByPath;
        for (const ModuleId ModId : PackageModules)
        {
            const ModuleInterface* Mod = Session.getModule(ModId);
            std::string Path = Mod != nullptr ? std::string(Mod->canonicalPath()) : std::to_string(ModId.Index);
            const std::size_t Idx = ModulePaths.size();
            ModIndexById.emplace(ModId, Idx);
            ModIndexByPath.emplace(Path, Idx);
            ModulePaths.push_back(std::move(Path));
        }

        InitDependencyGraph Graph(ModulePaths);
        for (std::size_t UserIdx = 0U; UserIdx < PackageModules.size(); ++UserIdx)
        {
            for (const ModuleDepEdge& Edge : Session.moduleGraph().dependenciesOf(PackageModules[UserIdx]))
            {
                if (Edge.Kind == ModuleDepKind::DisambiguationProbe || Edge.Kind == ModuleDepKind::ConservativeCandidate)
                {
                    continue;
                }
                if (const auto Found = ModIndexById.find(Edge.Target); Found != ModIndexById.end())
                {
                    Graph.addDependency(UserIdx, Found->second);
                }
            }
        }
        Graph.finalize();
        std::map<std::int64_t, std::vector<PrioritySite>> SitesByPrio;
        for (const InitHookCandidate& Cand : Candidates)
        {
            if (const auto Found = ModIndexById.find(Cand.OwnerModule); Found != ModIndexById.end())
            {
                SitesByPrio[Cand.Priority].push_back(PrioritySite{Found->second, Cand.Source, Cand.Span});
            }
        }
        for (const hir::HirInstanceStartupPlan& Inst : InstanceStartups)
        {
            const auto Found = ModIndexByPath.find(Inst.CanonicalModulePath);
            if (Found == ModIndexByPath.end())
            {
                continue;
            }
            for (const hir::HirInstanceAction& Action : Inst.Actions)
            {
                if (Action.Priority.has_value())
                {
                    SitesByPrio[*Action.Priority].push_back(PrioritySite{Found->second, {}, {}});
                }
            }
        }

        for (auto& [Prio, Sites] : SitesByPrio)
        {
            if (Sites.size() <= 1U)
            {
                continue;
            }
            if (auto Marked = Graph.markHookModules(Prio, Sites); !Marked)
            {
                return std::unexpected(std::move(Marked.error()));
            }
        }

        std::vector<hir::HirInitHookEntry> Result;
        Result.reserve(Candidates.size());
        for (const InitHookCandidate& Cand : Candidates)
        {
            hir::HirInitHookEntry Entry;
            Entry.HookFuncDef = Cand.FuncDef;
            Entry.OwnerModuleIndex = Cand.OwnerModule.Index;
            Entry.Priority = Cand.Priority;
            Entry.ExpandedOrder = Cand.ExpandedOrder;
            Result.push_back(Entry);
        }
        return Result;
    }

    std::expected<ProgramStartupPlan, core::Diagnostic> InitHookScheduler::scheduleProgramStartup(std::span<const ProgramInitHookDesc> AllHooks, std::span<const ProgramModuleDynamicInitDesc> AllDynamicInits, std::span<const ProgramModuleDepDesc> AllModuleEdges, std::span<const ProgramInstanceStartupDesc> AllInstanceStartups, std::span<const ProgramStaticExitDesc> AllStaticExits)
    {
        ProgramStartupPlan Plan;

        auto Exits = scheduleStaticExits(AllStaticExits);
        if (!Exits)
        {
            return std::unexpected(std::move(Exits.error()));
        }
        Plan.StaticExits = std::move(*Exits);

        auto UniqueInstances = deduplicateInstanceStartups(AllInstanceStartups);
        if (!UniqueInstances)
        {
            return std::unexpected(std::move(UniqueInstances.error()));
        }

        std::vector<std::string> Modules;
        std::unordered_map<std::string, std::size_t> ModIndex;
        auto AddModule = [&](std::string_view Path) -> std::size_t
        {
            const std::string S(Path);
            const auto It = ModIndex.find(S);
            if (It != ModIndex.end())
            {
                return It->second;
            }
            const std::size_t Idx = Modules.size();
            Modules.push_back(S);
            ModIndex[S] = Idx;
            return Idx;
        };

        for (const auto& Edge : AllModuleEdges)
        {
            static_cast<void>(AddModule(Edge.FromModulePath));
            static_cast<void>(AddModule(Edge.ToModulePath));
        }
        for (const auto& Hook : AllHooks)
        {
            static_cast<void>(AddModule(Hook.CanonicalModulePath));
        }
        for (const auto& Dyn : AllDynamicInits)
        {
            static_cast<void>(AddModule(Dyn.CanonicalModulePath));
        }
        for (const auto& Inst : *UniqueInstances)
        {
            static_cast<void>(AddModule(Inst.CanonicalModulePath));
        }

        InitDependencyGraph Graph(Modules);
        for (const auto& Edge : AllModuleEdges)
        {
            Graph.addDependency(ModIndex[Edge.FromModulePath], ModIndex[Edge.ToModulePath]);
        }
        Graph.finalize();

        std::map<std::int64_t, std::unordered_map<std::size_t, std::vector<ScheduledHookItem>>> HooksByPrio;
        for (const auto& Hook : AllHooks)
        {
            ScheduledHookItem Item;
            Item.IsInstance = false;
            Item.ExpandedOrder = Hook.ExpandedOrder;
            Item.MangledHookSymbol = Hook.MangledHookSymbol;
            HooksByPrio[Hook.Priority][ModIndex[Hook.CanonicalModulePath]].push_back(std::move(Item));
        }

        std::unordered_map<std::size_t, std::vector<std::pair<std::vector<std::uint8_t>, ProgramInstanceActionDesc>>> InstanceDynInitsByMod;
        for (const auto& Inst : *UniqueInstances)
        {
            const std::size_t MIdx = ModIndex[Inst.CanonicalModulePath];
            for (const auto& Action : Inst.Actions)
            {
                if (Action.Priority.has_value())
                {
                    ScheduledHookItem Item;
                    Item.IsInstance = true;
                    Item.HostPathBytes = Inst.HostPathBytes;
                    Item.ExpandedOrder = Action.ExpandedOrder;
                    Item.MangledHookSymbol = Action.MangledActionSymbol;
                    HooksByPrio[*Action.Priority][MIdx].push_back(std::move(Item));
                }
                else
                {
                    InstanceDynInitsByMod[MIdx].emplace_back(Inst.HostPathBytes, Action);
                }
            }
        }

        for (const auto& [Prio, GroupMods] : HooksByPrio)
        {
            if (Prio < 0)
            {
                if (const auto Res = scheduleHookPriorityGroup(Graph, Modules, Prio, GroupMods, Plan.NegativeInitHooks); !Res.has_value())
                {
                    return std::unexpected(Res.error());
                }
            }
        }

        std::unordered_map<std::size_t, std::string> DynSymbolByMod;
        for (const auto& Dyn : AllDynamicInits)
        {
            DynSymbolByMod[ModIndex[Dyn.CanonicalModulePath]] = Dyn.MangledModuleDynamicInitSymbol;
        }
        scheduleDynamicInits(Graph, Modules, DynSymbolByMod, InstanceDynInitsByMod, Plan.ModuleDynamicGlobalInits);

        for (const auto& [Prio, GroupMods] : HooksByPrio)
        {
            if (Prio >= 0)
            {
                if (const auto Res = scheduleHookPriorityGroup(Graph, Modules, Prio, GroupMods, Plan.NonNegativeInitHooks); !Res.has_value())
                {
                    return std::unexpected(Res.error());
                }
            }
        }

        return Plan;
    }
} // namespace ink::sema
