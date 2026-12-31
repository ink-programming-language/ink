#include "ink/sema/emission/init_hook_scheduler.h"

#include "ink/core/diagnostic/diagnostic.h"
#include "ink/core/support/core_define.h"
#include "ink/core/support/expected.h"
#include "ink/core/support/graph_scc.h"
#include "ink/core/support/macro_utils.h"
#include "ink/sema/resolve/module_graph.h"
#include "ink/sema/session/module_interface.h"
#include "ink/sema/session/sema_session.h"

#include <algorithm>
#include <limits>
#include <map>
#include <queue>
#include <ranges>
#include <unordered_map>
#include <utility>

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
                    for (const auto Module : std::views::reverse(Path))
                    {
                        Cycle += " -> ";
                        Cycle += Paths[Module];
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
            INK_RETURN_IF(Left.IsInstance != Right.IsInstance, !Left.IsInstance);
            INK_RETURN_IF(Left.IsInstance && Left.HostPathBytes != Right.HostPathBytes, Left.HostPathBytes < Right.HostPathBytes);
            INK_RETURN_IF(Left.ExpandedOrder != Right.ExpandedOrder, Left.ExpandedOrder < Right.ExpandedOrder);
            return Left.MangledHookSymbol < Right.MangledHookSymbol;
        }

        std::expected<std::vector<ProgramStaticExitDesc>, core::Diagnostic> scheduleStaticExits(std::span<const ProgramStaticExitDesc> AllStaticExits)
        {
            std::unordered_map<std::string, ProgramStaticExitDesc> ExitsByKey;
            for (const ProgramStaticExitDesc& Exit : AllStaticExits)
            {
                std::string KeyStr(reinterpret_cast<const char*>(Exit.StorageKey.data()), Exit.StorageKey.size());
                const auto [It, Inserted] = ExitsByKey.try_emplace(std::move(KeyStr), Exit);
                INK_RETURN_UNEXPECTED_IF(!Inserted && It->second != Exit, core::makeDiagnostic<core::DiagnosticKind::CodeGenProgramLinkConflict>({}, Exit.StorageSymbol, "conflicting static exit descriptors for the same storage key"));
            }

            std::vector<ProgramStaticExitDesc> Ordered;
            Ordered.reserve(ExitsByKey.size());
            for (auto& Exit : std::views::values(ExitsByKey))
            {
                Ordered.push_back(std::move(Exit));
            }
            std::sort(Ordered.begin(), Ordered.end(), [](const ProgramStaticExitDesc& A, const ProgramStaticExitDesc& B)
                      {
                          INK_RETURN_IF(A.OrderGroup == ProgramStaticExitDesc::Group::Allocator && B.OrderGroup != ProgramStaticExitDesc::Group::Allocator, true);
                          INK_RETURN_IF(B.OrderGroup == ProgramStaticExitDesc::Group::Allocator && A.OrderGroup != ProgramStaticExitDesc::Group::Allocator, false);
                          const int ModCmp = InitHookScheduler::compareCanonicalModuleSegments(A.CanonicalModulePath, B.CanonicalModulePath);
                          INK_RETURN_IF(ModCmp != 0, ModCmp < 0);
                          INK_RETURN_IF(A.OrderGroup != B.OrderGroup, static_cast<std::uint8_t>(A.OrderGroup) < static_cast<std::uint8_t>(B.OrderGroup));
                          INK_RETURN_IF(A.OwnerPath != B.OwnerPath, A.OwnerPath < B.OwnerPath);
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
                    INK_RETURN_UNEXPECTED_IF(It->second != Inst, core::makeDiagnostic<core::DiagnosticKind::CodeGenProgramLinkConflict>({}, Inst.CanonicalModulePath, "conflicting instance startup descriptors for the same host path"));
                    continue;
                }
                Unique.push_back(Inst);
            }
            return Unique;
        }

        std::expected<void, core::Diagnostic> scheduleHookPriorityGroup(const InitDependencyGraph& Graph, std::span<const std::string> Modules, std::int64_t Prio, const std::unordered_map<std::size_t, std::vector<ScheduledHookItem>>& GroupMods, std::vector<std::string>& OutSymbols)
        {
            const auto AppendHooks = [&](std::vector<ScheduledHookItem> Hooks)
            {
                std::ranges::sort(Hooks, lessScheduledHook);
                for (auto& Hook : Hooks)
                {
                    OutSymbols.push_back(std::move(Hook.MangledHookSymbol));
                }
            };
            if (GroupMods.size() == 1U)
            {
                AppendHooks(GroupMods.begin()->second);
                return {};
            }

            std::vector<PrioritySite> Sites;
            Sites.reserve(GroupMods.size());
            for (const auto Module : std::views::keys(GroupMods))
            {
                Sites.push_back({Module, {}, {}});
            }
            INK_TRY_ASSIGN(const auto MarkedModOfComp, Graph.markHookModules(Prio, Sites));
            const auto& Condensation = Graph.components();
            const auto& CompAdj = Condensation.ComponentAdj;

            std::vector<std::size_t> InDeg = Condensation.ComponentInDegree;
            std::queue<std::size_t> UnmarkedReady;
            auto CmpMarked = [&](std::size_t A, std::size_t B)
            {
                return InitHookScheduler::compareCanonicalModuleSegments(Modules[*MarkedModOfComp[A]], Modules[*MarkedModOfComp[B]]) > 0;
            };
            std::priority_queue<std::size_t, std::vector<std::size_t>, decltype(CmpMarked)> MarkedHeap(CmpMarked);

            const auto EnqueueReady = [&](std::size_t Component)
            {
                if (MarkedModOfComp[Component])
                {
                    MarkedHeap.push(Component);
                }
                else
                {
                    UnmarkedReady.push(Component);
                }
            };

            for (std::size_t I = 0; I < InDeg.size(); ++I)
            {
                if (InDeg[I] == 0U)
                {
                    EnqueueReady(I);
                }
            }

            // Drain components without hooks first. They may unlock an earlier module in canonical order.
            while (!UnmarkedReady.empty() || !MarkedHeap.empty())
            {
                std::size_t Component;
                if (!UnmarkedReady.empty())
                {
                    Component = UnmarkedReady.front();
                    UnmarkedReady.pop();
                }
                else
                {
                    Component = MarkedHeap.top();
                    MarkedHeap.pop();
                    const auto Group = GroupMods.find(*MarkedModOfComp[Component]);
                    INK_PANIC_IF(Group == GroupMods.end(), "marked module missing from initialization hook group");
                    AppendHooks(Group->second);
                }
                for (const auto Next : CompAdj[Component])
                {
                    if (--InDeg[Next] == 0U)
                    {
                        EnqueueReady(Next);
                    }
                }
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
                                      INK_RETURN_IF(Left.first != Right.first, Left.first < Right.first);
                                      INK_RETURN_IF(Left.second.ExpandedOrder != Right.second.ExpandedOrder, Left.second.ExpandedOrder < Right.second.ExpandedOrder);
                                      return Left.second.MangledActionSymbol < Right.second.MangledActionSymbol;
                                  });
                        for (const auto& Action : std::views::values(Actions))
                        {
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
            INK_RETURN_IF(Cmp != 0, Cmp < 0 ? -1 : 1);
            LPos = LDot == std::string_view::npos ? LeftPath.size() : LDot + 1U;
            RPos = RDot == std::string_view::npos ? RightPath.size() : RDot + 1U;
        }
        INK_RETURN_IF(LPos == LeftPath.size() && RPos == RightPath.size(), 0);
        return LPos == LeftPath.size() ? -1 : 1;
    }

    InitHookScheduler::InitHookScheduler(const SemaSession& Session)
        : Session(Session)
    {
    }

    std::expected<void, core::Diagnostic> InitHookScheduler::buildModuleDynamicInitEntries(hir::HirModule& Module, std::span<const DynamicInitCandidate> Candidates) const
    {
        std::vector<DynamicInitCandidate> Ordered(Candidates.begin(), Candidates.end());
        std::ranges::sort(Ordered, {}, &DynamicInitCandidate::Path);

        std::unordered_set<InstantiatedDeclKey, InstantiatedDeclKeyHash> Seen;
        std::uint32_t Ordinal = 0U;
        for (const auto& Candidate : Ordered)
        {
            const hir::HirGlobalVar* Global = Candidate.Global;
            if (Global == nullptr || Global->DynamicInitBody == nullptr)
            {
                continue;
            }
            if (!Seen.insert(InstantiatedDeclKey{Global->GlobalDef, Global->HostInstanceKey}).second)
            {
                continue;
            }
            if (Ordinal == std::numeric_limits<std::uint32_t>::max())
            {
                return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::CodeGenProgramLinkConflict>({}, "dynamic global init", "dynamic global initializer count exceeded UINT32_MAX"));
            }
            hir::HirDynamicInitEntry Entry;
            Entry.TargetDecl = Global->GlobalDef;
            Entry.InstanceKey = Global->HostInstanceKey;
            Entry.ExpandedOrder = Ordinal++;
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
            INK_TRY(Graph.markHookModules(Prio, Sites));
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

        INK_TRY_ASSIGN(Plan.StaticExits, scheduleStaticExits(AllStaticExits));
        INK_TRY_ASSIGN(const auto UniqueInstances, deduplicateInstanceStartups(AllInstanceStartups));

        std::unordered_map<std::string, ProgramInitHookDesc> UniqueHooksBySymbol;
        std::vector<ProgramInitHookDesc> DeduplicatedHooks;
        DeduplicatedHooks.reserve(AllHooks.size());
        for (const auto& Hook : AllHooks)
        {
            const auto [It, Inserted] = UniqueHooksBySymbol.try_emplace(Hook.MangledHookSymbol, Hook);
            if (!Inserted)
            {
                INK_RETURN_UNEXPECTED_IF(It->second != Hook, core::makeDiagnostic<core::DiagnosticKind::CodeGenProgramLinkConflict>({}, Hook.MangledHookSymbol, "conflicting init hook descriptors for the same hook symbol"));
                continue;
            }
            DeduplicatedHooks.push_back(Hook);
        }

        std::unordered_map<std::string, std::string> UniqueDynByMod;
        std::unordered_map<std::string, std::string> UniqueDynModBySym;
        std::vector<ProgramModuleDynamicInitDesc> DeduplicatedDynInits;
        DeduplicatedDynInits.reserve(AllDynamicInits.size());
        for (const auto& Dyn : AllDynamicInits)
        {
            const auto [ModIt, ModInserted] = UniqueDynByMod.try_emplace(Dyn.CanonicalModulePath, Dyn.MangledModuleDynamicInitSymbol);
            if (!ModInserted)
            {
                INK_RETURN_UNEXPECTED_IF(ModIt->second != Dyn.MangledModuleDynamicInitSymbol, core::makeDiagnostic<core::DiagnosticKind::CodeGenProgramLinkConflict>({}, Dyn.MangledModuleDynamicInitSymbol, "conflicting dynamic initializer descriptors for the same module"));
                continue;
            }
            const auto [SymIt, SymInserted] = UniqueDynModBySym.try_emplace(Dyn.MangledModuleDynamicInitSymbol, Dyn.CanonicalModulePath);
            INK_RETURN_UNEXPECTED_IF(!SymInserted && SymIt->second != Dyn.CanonicalModulePath, core::makeDiagnostic<core::DiagnosticKind::CodeGenProgramLinkConflict>({}, Dyn.MangledModuleDynamicInitSymbol, "distinct modules share the same dynamic initializer symbol"));
            DeduplicatedDynInits.push_back(Dyn);
        }

        std::vector<std::string> Modules;
        std::unordered_map<std::string, std::size_t> ModIndex;
        const auto AddModule = [&](const std::string& Path)
        {
            if (ModIndex.try_emplace(Path, Modules.size()).second)
            {
                Modules.push_back(Path);
            }
        };

        for (const auto& Edge : AllModuleEdges)
        {
            AddModule(Edge.FromModulePath);
            AddModule(Edge.ToModulePath);
        }
        for (const auto& Hook : DeduplicatedHooks)
        {
            AddModule(Hook.CanonicalModulePath);
        }
        for (const auto& Dyn : DeduplicatedDynInits)
        {
            AddModule(Dyn.CanonicalModulePath);
        }
        for (const auto& Inst : UniqueInstances)
        {
            AddModule(Inst.CanonicalModulePath);
        }

        InitDependencyGraph Graph(Modules);
        for (const auto& Edge : AllModuleEdges)
        {
            Graph.addDependency(ModIndex[Edge.FromModulePath], ModIndex[Edge.ToModulePath]);
        }
        Graph.finalize();

        std::map<std::int64_t, std::unordered_map<std::size_t, std::vector<ScheduledHookItem>>> HooksByPrio;
        for (const auto& Hook : DeduplicatedHooks)
        {
            ScheduledHookItem Item;
            Item.IsInstance = false;
            Item.ExpandedOrder = Hook.ExpandedOrder;
            Item.MangledHookSymbol = Hook.MangledHookSymbol;
            HooksByPrio[Hook.Priority][ModIndex[Hook.CanonicalModulePath]].push_back(std::move(Item));
        }

        std::unordered_map<std::size_t, std::vector<std::pair<std::vector<std::uint8_t>, ProgramInstanceActionDesc>>> InstanceDynInitsByMod;
        for (const auto& Inst : UniqueInstances)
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
                INK_TRY(scheduleHookPriorityGroup(Graph, Modules, Prio, GroupMods, Plan.NegativeInitHooks));
            }
        }

        std::unordered_map<std::size_t, std::string> DynSymbolByMod;
        for (const auto& Dyn : DeduplicatedDynInits)
        {
            DynSymbolByMod[ModIndex[Dyn.CanonicalModulePath]] = Dyn.MangledModuleDynamicInitSymbol;
        }
        scheduleDynamicInits(Graph, Modules, DynSymbolByMod, InstanceDynInitsByMod, Plan.ModuleDynamicGlobalInits);

        for (const auto& [Prio, GroupMods] : HooksByPrio)
        {
            if (Prio >= 0)
            {
                INK_TRY(scheduleHookPriorityGroup(Graph, Modules, Prio, GroupMods, Plan.NonNegativeInitHooks));
            }
        }

        return Plan;
    }
} // namespace ink::sema
