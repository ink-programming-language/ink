#include "ink/sema/emission/init_hook_scheduler.h"

#include "ink/core/diagnostic/diagnostic.h"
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
        static_cast<void>(PackageModules);
        static_cast<void>(InstanceStartups);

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

        // Deduplicate & sort static exits.
        std::unordered_map<std::string, ProgramStaticExitDesc> ExitsByKey;
        for (const ProgramStaticExitDesc& Exit : AllStaticExits)
        {
            std::string KeyStr(reinterpret_cast<const char*>(Exit.StorageKey.data()), Exit.StorageKey.size());
            ExitsByKey.try_emplace(std::move(KeyStr), Exit);
        }
        for (auto& [Key, Val] : ExitsByKey)
        {
            static_cast<void>(Key);
            Plan.StaticExits.push_back(std::move(Val));
        }
        std::sort(Plan.StaticExits.begin(), Plan.StaticExits.end(), [](const ProgramStaticExitDesc& A, const ProgramStaticExitDesc& B)
                  {
                      if (A.OrderGroup == ProgramStaticExitDesc::Group::Allocator && B.OrderGroup != ProgramStaticExitDesc::Group::Allocator)
                      {
                          return true;
                      }
                      if (B.OrderGroup == ProgramStaticExitDesc::Group::Allocator && A.OrderGroup != ProgramStaticExitDesc::Group::Allocator)
                      {
                          return false;
                      }
                      const int ModCmp = compareCanonicalModuleSegments(A.CanonicalModulePath, B.CanonicalModulePath);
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

        // Build module universe.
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
        for (const auto& Inst : AllInstanceStartups)
        {
            static_cast<void>(AddModule(Inst.CanonicalModulePath));
        }

        const std::size_t N = Modules.size();
        std::vector<std::vector<std::size_t>> Adj(N);
        for (const auto& Edge : AllModuleEdges)
        {
            // If A depends on B, edge B -> A (B executes before A).
            const std::size_t Dep = ModIndex[Edge.ToModulePath];
            const std::size_t User = ModIndex[Edge.FromModulePath];
            if (Dep != User)
            {
                Adj[Dep].push_back(User);
            }
        }
        for (auto& List : Adj)
        {
            std::sort(List.begin(), List.end());
            List.erase(std::unique(List.begin(), List.end()), List.end());
        }

        // Tarjan SCC decomposition.
        std::vector<int> Disc(N, -1);
        std::vector<int> Low(N, 0);
        std::vector<bool> OnStack(N, false);
        std::vector<std::size_t> Stack;
        std::vector<std::size_t> CompOf(N, 0U);
        std::vector<std::vector<std::size_t>> Comps;
        int Timer = 0;

        auto Dfs = [&](auto&& Self, std::size_t U) -> void
        {
            Disc[U] = Low[U] = Timer++;
            Stack.push_back(U);
            OnStack[U] = true;
            for (const std::size_t V : Adj[U])
            {
                if (Disc[V] == -1)
                {
                    Self(Self, V);
                    Low[U] = std::min(Low[U], Low[V]);
                }
                else if (OnStack[V])
                {
                    Low[U] = std::min(Low[U], Disc[V]);
                }
            }
            if (Low[U] == Disc[U])
            {
                const std::size_t CompId = Comps.size();
                Comps.emplace_back();
                while (true)
                {
                    const std::size_t W = Stack.back();
                    Stack.pop_back();
                    OnStack[W] = false;
                    CompOf[W] = CompId;
                    Comps.back().push_back(W);
                    if (W == U)
                    {
                        break;
                    }
                }
                std::sort(Comps.back().begin(), Comps.back().end(), [&](std::size_t A, std::size_t B)
                          {
                              return compareCanonicalModuleSegments(Modules[A], Modules[B]) < 0;
                          });
            }
        };

        for (std::size_t I = 0; I < N; ++I)
        {
            if (Disc[I] == -1)
            {
                Dfs(Dfs, I);
            }
        }

        const std::size_t C = Comps.size();
        std::vector<std::vector<std::size_t>> CompAdj(C);
        std::vector<std::size_t> BaseInDeg(C, 0U);
        for (std::size_t U = 0; U < N; ++U)
        {
            for (const std::size_t V : Adj[U])
            {
                if (CompOf[U] != CompOf[V])
                {
                    CompAdj[CompOf[U]].push_back(CompOf[V]);
                }
            }
        }
        for (std::size_t I = 0; I < C; ++I)
        {
            std::sort(CompAdj[I].begin(), CompAdj[I].end());
            CompAdj[I].erase(std::unique(CompAdj[I].begin(), CompAdj[I].end()), CompAdj[I].end());
            for (const std::size_t V : CompAdj[I])
            {
                ++BaseInDeg[V];
            }
        }

        // Group hooks by priority.
        std::map<std::int64_t, std::unordered_map<std::size_t, std::vector<ProgramInitHookDesc>>> HooksByPrio;
        for (const auto& H : AllHooks)
        {
            HooksByPrio[H.Priority][ModIndex[H.CanonicalModulePath]].push_back(H);
        }

        auto ScheduleHookGroup = [&](std::int64_t Prio, const std::unordered_map<std::size_t, std::vector<ProgramInitHookDesc>>& GroupMods, std::vector<std::string>& OutSymbols) -> std::expected<void, core::Diagnostic>
        {
            if (GroupMods.size() == 1U)
            {
                auto Hooks = GroupMods.begin()->second;
                std::sort(Hooks.begin(), Hooks.end(), [](const ProgramInitHookDesc& A, const ProgramInitHookDesc& B)
                          {
                              return A.ExpandedOrder < B.ExpandedOrder;
                          });
                for (const auto& H : Hooks)
                {
                    OutSymbols.push_back(H.MangledHookSymbol);
                }
                return {};
            }

            std::vector<std::optional<std::size_t>> MarkedModOfComp(C, std::nullopt);
            for (const auto& [MIdx, List] : GroupMods)
            {
                static_cast<void>(List);
                const std::size_t CompId = CompOf[MIdx];
                if (MarkedModOfComp[CompId].has_value())
                {
                    const std::string Cycle = Modules[*MarkedModOfComp[CompId]] + " <-> " + Modules[MIdx];
                    return std::unexpected(core::makeDiagnosticBuilder<core::DiagnosticKind::SemaInitHookPriorityGroupCycle>({}, Prio, Cycle).build());
                }
                MarkedModOfComp[CompId] = MIdx;
            }

            std::vector<std::size_t> InDeg = BaseInDeg;
            std::queue<std::size_t> UnmarkedReady;
            auto CmpMarked = [&](std::size_t A, std::size_t B)
            {
                return compareCanonicalModuleSegments(Modules[*MarkedModOfComp[A]], Modules[*MarkedModOfComp[B]]) > 0;
            };
            std::priority_queue<std::size_t, std::vector<std::size_t>, decltype(CmpMarked)> MarkedHeap(CmpMarked);

            for (std::size_t I = 0; I < C; ++I)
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
                std::sort(Hooks.begin(), Hooks.end(), [](const ProgramInitHookDesc& A, const ProgramInitHookDesc& B)
                          {
                              return A.ExpandedOrder < B.ExpandedOrder;
                          });
                for (const auto& H : Hooks)
                {
                    OutSymbols.push_back(H.MangledHookSymbol);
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
        };

        for (const auto& [Prio, GroupMods] : HooksByPrio)
        {
            if (Prio < 0)
            {
                if (const auto Res = ScheduleHookGroup(Prio, GroupMods, Plan.NegativeInitHooks); !Res.has_value())
                {
                    return std::unexpected(Res.error());
                }
            }
        }

        // Dynamic init stage: Kahn over condensation DAG ordered by min module path.
        std::unordered_map<std::size_t, std::string> DynSymbolByMod;
        for (const auto& Dyn : AllDynamicInits)
        {
            DynSymbolByMod[ModIndex[Dyn.CanonicalModulePath]] = Dyn.MangledModuleDynamicInitSymbol;
        }
        {
            std::vector<std::size_t> InDeg = BaseInDeg;
            auto CmpComp = [&](std::size_t A, std::size_t B)
            {
                return compareCanonicalModuleSegments(Modules[Comps[A].front()], Modules[Comps[B].front()]) > 0;
            };
            std::priority_queue<std::size_t, std::vector<std::size_t>, decltype(CmpComp)> Heap(CmpComp);
            for (std::size_t I = 0; I < C; ++I)
            {
                if (InDeg[I] == 0U)
                {
                    Heap.push(I);
                }
            }
            while (!Heap.empty())
            {
                const std::size_t CompId = Heap.top();
                Heap.pop();
                for (const std::size_t MIdx : Comps[CompId])
                {
                    if (const auto It = DynSymbolByMod.find(MIdx); It != DynSymbolByMod.end())
                    {
                        Plan.ModuleDynamicGlobalInits.push_back(It->second);
                    }
                }
                for (const std::size_t V : CompAdj[CompId])
                {
                    if (--InDeg[V] == 0U)
                    {
                        Heap.push(V);
                    }
                }
            }
        }

        for (const auto& [Prio, GroupMods] : HooksByPrio)
        {
            if (Prio >= 0)
            {
                if (const auto Res = ScheduleHookGroup(Prio, GroupMods, Plan.NonNegativeInitHooks); !Res.has_value())
                {
                    return std::unexpected(Res.error());
                }
            }
        }

        return Plan;
    }
} // namespace ink::sema
