#include "builtin_fixture.h"
#include "sema_test_helpers.h"

#include "ink/sema/emission/init_hook_scheduler.h"
#include "ink/sema/types/symbol_mangler.h"
#include "ink/sema/types/type_key_encoder.h"

#include <algorithm>
#include <string>
#include <vector>

namespace ink::sema::test
{
    // basic-init-order / arch-sema-init-order: verifies a->z (hookless) + b => a before b, adding z->b => b before a, legal import cycle vs same-priority hook cycle (INK-S0965), duplicate dedup vs conflict rejection, input order independence, static exit ordering, and large single-module priority groups.
    TEST(Stage3InitSchedulerTest, DependencyOrderingCyclesDedupConflictsAndLargeGroups)
    {
        // 1. a depends on hookless z; b is independent -> draining hookless z unlocks a before b in canonical order.
        {
            const std::vector<ProgramInitHookDesc> Hooks = {
                {"b", "hook_b", 0, 0},
                {"a", "hook_a", 0, 0},
            };
            const std::vector<ProgramModuleDepDesc> Edges = {
                {"a", "z"},
            };
            const auto Plan = InitHookScheduler::scheduleProgramStartup(Hooks, {}, Edges, {}, {});
            ASSERT_TRUE(Plan.has_value()) << core::diagnosticCode(Plan.error().Kind);
            EXPECT_EQ(Plan->NonNegativeInitHooks, (std::vector<std::string>{"hook_a", "hook_b"}));
        }

        // 2. Adding z -> b makes a transitively depend on b -> b must run before a.
        {
            const std::vector<ProgramInitHookDesc> Hooks = {
                {"a", "hook_a", 0, 0},
                {"b", "hook_b", 0, 0},
            };
            const std::vector<ProgramModuleDepDesc> Edges = {
                {"a", "z"},
                {"z", "b"},
            };
            const auto Plan = InitHookScheduler::scheduleProgramStartup(Hooks, {}, Edges, {}, {});
            ASSERT_TRUE(Plan.has_value()) << core::diagnosticCode(Plan.error().Kind);
            EXPECT_EQ(Plan->NonNegativeInitHooks, (std::vector<std::string>{"hook_b", "hook_a"}));
        }

        // 3. Legal import cycle without same-priority hooks succeeds; same-priority hooks in cycle fail with INK-S0965.
        {
            const std::vector<ProgramModuleDepDesc> CycleEdges = {
                {"a", "z"},
                {"z", "b"},
                {"b", "a"},
            };
            const std::vector<ProgramInitHookDesc> DifferentPriorities = {
                {"a", "hook_a_neg", -5, 0},
                {"b", "hook_b_zero", 0, 0},
            };
            const auto OkPlan = InitHookScheduler::scheduleProgramStartup(DifferentPriorities, {}, CycleEdges, {}, {});
            ASSERT_TRUE(OkPlan.has_value());
            EXPECT_EQ(OkPlan->NegativeInitHooks, (std::vector<std::string>{"hook_a_neg"}));
            EXPECT_EQ(OkPlan->NonNegativeInitHooks, (std::vector<std::string>{"hook_b_zero"}));

            const std::vector<ProgramInitHookDesc> SamePriorityCycle = {
                {"a", "hook_a_0", 0, 0},
                {"b", "hook_b_0", 0, 0},
            };
            const auto BadPlan = InitHookScheduler::scheduleProgramStartup(SamePriorityCycle, {}, CycleEdges, {}, {});
            INK_ASSERT_ERROR_DIAGNOSTIC(BadPlan, SemaInitHookPriorityGroupCycle);
        }

        // 4. Duplicate identical entries deduplicate cleanly; conflicting duplicates are rejected.
        {
            const std::vector<ProgramInitHookDesc> DupHooks = {
                {"demo.watch", "hook_early", -10, 0},
                {"demo.watch", "hook_early", -10, 0},
                {"demo.watch", "hook_default", 0, 1},
            };
            const std::vector<ProgramModuleDynamicInitDesc> DupDyn = {
                {"demo.watch", "dyn_watch"},
                {"demo.watch", "dyn_watch"},
            };
            const ProgramStaticExitDesc ExitAlloc{.StorageKey = {1}, .CanonicalModulePath = "z.mod", .OrderGroup = ProgramStaticExitDesc::Group::Allocator, .OwnerPath = {1}, .Ordinal = 0, .StorageSymbol = "g_alloc", .DropSymbol = "d_alloc"};
            const ProgramStaticExitDesc ExitGlobal{.StorageKey = {2}, .CanonicalModulePath = "a.mod", .OrderGroup = ProgramStaticExitDesc::Group::Global, .OwnerPath = {2}, .Ordinal = 0, .StorageSymbol = "g_a", .DropSymbol = "d_a"};
            const std::vector<ProgramStaticExitDesc> DupExits = {ExitGlobal, ExitAlloc, ExitGlobal};

            const auto Plan = InitHookScheduler::scheduleProgramStartup(DupHooks, DupDyn, {}, {}, DupExits);
            ASSERT_TRUE(Plan.has_value());
            EXPECT_EQ(Plan->NegativeInitHooks, (std::vector<std::string>{"hook_early"}));
            EXPECT_EQ(Plan->ModuleDynamicGlobalInits, (std::vector<std::string>{"dyn_watch"}));
            EXPECT_EQ(Plan->NonNegativeInitHooks, (std::vector<std::string>{"hook_default"}));
            ASSERT_EQ(Plan->StaticExits.size(), 2U);
            // Allocator static exit must be registered first so it runs LAST at LIFO exit!
            EXPECT_EQ(Plan->StaticExits[0].StorageSymbol, "g_alloc");
            EXPECT_EQ(Plan->StaticExits[1].StorageSymbol, "g_a");

            // Conflicting duplicate hook (different priority) -> CodeGenProgramLinkConflict.
            const std::vector<ProgramInitHookDesc> ConflictHooks = {
                {"demo.watch", "hook_early", -10, 0},
                {"demo.watch", "hook_early", -5, 0},
            };
            const auto BadHook = InitHookScheduler::scheduleProgramStartup(ConflictHooks, {}, {}, {}, {});
            INK_ASSERT_ERROR_DIAGNOSTIC(BadHook, CodeGenProgramLinkConflict);

            // Conflicting duplicate dynamic init (different symbol for same module) -> CodeGenProgramLinkConflict.
            const std::vector<ProgramModuleDynamicInitDesc> ConflictDyn = {
                {"demo.watch", "dyn_a"},
                {"demo.watch", "dyn_b"},
            };
            const auto BadDyn = InitHookScheduler::scheduleProgramStartup({}, ConflictDyn, {}, {}, {});
            INK_ASSERT_ERROR_DIAGNOSTIC(BadDyn, CodeGenProgramLinkConflict);

            // Conflicting static exit (same storage key, different drop symbol) -> CodeGenProgramLinkConflict.
            ProgramStaticExitDesc ConflictExit = ExitGlobal;
            ConflictExit.DropSymbol = "d_other";
            const auto BadExit = InitHookScheduler::scheduleProgramStartup({}, {}, {}, {}, std::vector<ProgramStaticExitDesc>{ExitGlobal, ConflictExit});
            INK_ASSERT_ERROR_DIAGNOSTIC(BadExit, CodeGenProgramLinkConflict);
        }

        // 5. Scrambled input order yields identical deterministic schedule.
        {
            std::vector<ProgramInitHookDesc> Hooks = {
                {"m.c", "h_c_neg", -20, 0},
                {"m.b", "h_b_neg", -10, 1},
                {"m.a", "h_a_neg", -10, 0},
                {"m.c", "h_c_pos", 5, 0},
                {"m.b", "h_b_zero", 0, 1},
                {"m.a", "h_a_zero", 0, 0},
            };
            std::vector<ProgramModuleDynamicInitDesc> Dyn = {
                {"m.c", "d_c"},
                {"m.b", "d_b"},
                {"m.a", "d_a"},
            };
            std::vector<ProgramModuleDepDesc> Edges = {
                {"m.a", "m.b"},
                {"m.b", "m.c"},
            };
            const auto Forward = InitHookScheduler::scheduleProgramStartup(Hooks, Dyn, Edges, {}, {});
            ASSERT_TRUE(Forward.has_value());
            std::reverse(Hooks.begin(), Hooks.end());
            std::reverse(Dyn.begin(), Dyn.end());
            std::reverse(Edges.begin(), Edges.end());
            const auto Reversed = InitHookScheduler::scheduleProgramStartup(Hooks, Dyn, Edges, {}, {});
            ASSERT_TRUE(Reversed.has_value());
            EXPECT_EQ(Forward->NegativeInitHooks, Reversed->NegativeInitHooks);
            EXPECT_EQ(Forward->ModuleDynamicGlobalInits, Reversed->ModuleDynamicGlobalInits);
            EXPECT_EQ(Forward->NonNegativeInitHooks, Reversed->NonNegativeInitHooks);
            EXPECT_EQ(Forward->ModuleDynamicGlobalInits, (std::vector<std::string>{"d_c", "d_b", "d_a"}));
            EXPECT_EQ(Forward->NegativeInitHooks, (std::vector<std::string>{"h_c_neg", "h_b_neg", "h_a_neg"}));
        }

        // 6. Many single-module priority groups (fast path) preserve exact ascending priority order.
        {
            std::vector<ProgramInitHookDesc> ManyHooks;
            ManyHooks.reserve(400U);
            for (std::int64_t I = 200; I >= -199; --I)
            {
                ManyHooks.push_back({"single.mod", "hook_" + std::to_string(I), I, 0U});
            }
            const auto Plan = InitHookScheduler::scheduleProgramStartup(ManyHooks, {}, {}, {}, {});
            ASSERT_TRUE(Plan.has_value());
            ASSERT_EQ(Plan->NegativeInitHooks.size(), 199U);
            ASSERT_EQ(Plan->NonNegativeInitHooks.size(), 201U);
            EXPECT_EQ(Plan->NegativeInitHooks.front(), "hook_-199");
            EXPECT_EQ(Plan->NegativeInitHooks.back(), "hook_-1");
            EXPECT_EQ(Plan->NonNegativeInitHooks.front(), "hook_0");
            EXPECT_EQ(Plan->NonNegativeInitHooks.back(), "hook_200");
        }
    }

    // basic-init-order / arch-sema-init-order: verifies real Ink source compilation of legal import cycle vs same-group hook cycle (INK-S0965) and roadmap demo/mod.ink + demo/watch.ink startup schedule.
    TEST(Stage3InitSchedulerTest, RealInkSourceHookCyclesAndRoadmapDemoSchedule)
    {
        // Legal import cycle with hooks in DIFFERENT priority groups succeeds.
        {
            BuiltinSemaTestHarness Harness;
            ASSERT_TRUE(Harness.addSourceModule("app", "", "app", "app/mod.ink"));
            ASSERT_TRUE(Harness.addSourceModule("app.a", "import app.b;\npublic func fa() -> i32 { return 1; }\n#[init(-5)] func initA() -> void { _ = app.b.fb(); }\n"));
            ASSERT_TRUE(Harness.addSourceModule("app.b", "import app.a;\npublic func fb() -> i32 { return 2; }\n#[init(0)] func initB() -> void { _ = app.a.fa(); }\n"));
            const auto Out = Harness.compile();
            EXPECT_TRUE(Out.Succeeded) << Harness.dumpDiagnostics();
        }

        // Same-priority hook cycle in real Ink source triggers INK-S0965.
        {
            BuiltinSemaTestHarness Harness;
            ASSERT_TRUE(Harness.addSourceModule("app", "", "app", "app/mod.ink"));
            ASSERT_TRUE(Harness.addSourceModule("app.a", "import app.b;\npublic func fa() -> i32 { return 1; }\n#[init] func initA() -> void { _ = app.b.fb(); }\n"));
            ASSERT_TRUE(Harness.addSourceModule("app.b", "import app.a;\npublic func fb() -> i32 { return 2; }\n#[init] func initB() -> void { _ = app.a.fa(); }\n"));
            const auto Out = Harness.compile();
            EXPECT_FALSE(Out.Succeeded);
            EXPECT_TRUE(Harness.hasDiagnostic(core::DiagnosticKind::SemaInitHookPriorityGroupCycle)) << Harness.dumpDiagnostics();
        }

        // Roadmap demo/mod.ink + demo/watch.ink schedule verification.
        {
            SemaSessionOptions Opts;
            Opts.CurrentPackageName = "demo";
            SemaTestHarness Harness(makeTestTarget(), std::move(Opts));
            bindTestBuiltins(*Harness.Session);
            ASSERT_TRUE(Harness.addSourceModule("demo", "public func runSub(a: i32, b: i32) -> i32 { return a - b; }\n", "demo", "demo/mod.ink"));
            ASSERT_TRUE(Harness.addSourceModule("demo.watch", R"ink(
from demo import runSub;

#[abi("C")]
#[linkImport("ink_test_log")]
func logEvent(v: i32) -> void;

struct Watch
{
    public var dummy: i32;
    public func __deinit__(&self) -> void { logEvent(4); }
}

func makeWatch() -> Watch
{
    logEvent(2);
    return Watch(dummy = 0);
}

const GlobalWatch: Watch = makeWatch();

#[init(-10)]
func earlyHook() -> void
{
    logEvent(1);
}

#[init]
func defaultHook() -> void
{
    logEvent(runSub(9, 4));
}
)ink",
                                                "demo"));
            const auto Out = Harness.compile();
            ASSERT_TRUE(Out.Succeeded) << Harness.dumpDiagnostics();

            const TypeKeyEncoder TypeKeys(*Harness.Session);
            const SymbolMangler Mangler(*Harness.Session, TypeKeys);
            std::vector<ProgramInitHookDesc> HookDescs;
            std::vector<ProgramModuleDynamicInitDesc> DynDescs;
            std::vector<ProgramModuleDepDesc> DepDescs;
            std::string EarlySym;
            std::string DefaultSym;
            std::string WatchDynSym;

            for (const auto& Mod : Out.HirModules)
            {
                const ModuleId ModId{Mod->moduleId()};
                const std::string Path(Mod->canonicalPath());
                for (const auto& Hook : Mod->initHooks())
                {
                    const auto* Hdr = Harness.Session->findLoadedDeclHeader(Hook.HookFuncDef);
                    ASSERT_NE(Hdr, nullptr);
                    const std::string Sym = Mangler.mangleFunction(Hook.HookFuncDef, nullptr);
                    HookDescs.push_back({Path, Sym, Hook.Priority, Hook.ExpandedOrder});
                    if (core::NamePool::instance().text(Hdr->Name) == "earlyHook")
                    {
                        EarlySym = Sym;
                    }
                    else if (core::NamePool::instance().text(Hdr->Name) == "defaultHook")
                    {
                        DefaultSym = Sym;
                    }
                }
                if (!Mod->dynamicInitEntries().empty())
                {
                    WatchDynSym = Mangler.mangleModuleDynamicGlobalInit(ModId);
                    DynDescs.push_back({Path, WatchDynSym});
                }
                for (const auto& Edge : Harness.Session->moduleGraph().dependenciesOf(ModId))
                {
                    if (const auto* Target = Harness.Session->getModule(Edge.Target))
                    {
                        DepDescs.push_back({Path, std::string(Target->canonicalPath())});
                    }
                }
            }
            ASSERT_FALSE(EarlySym.empty());
            ASSERT_FALSE(DefaultSym.empty());
            ASSERT_FALSE(WatchDynSym.empty());

            const auto Scheduled = InitHookScheduler::scheduleProgramStartup(HookDescs, DynDescs, DepDescs, {}, {});
            ASSERT_TRUE(Scheduled.has_value());
            EXPECT_EQ(Scheduled->NegativeInitHooks, (std::vector<std::string>{EarlySym}));
            EXPECT_EQ(Scheduled->ModuleDynamicGlobalInits, (std::vector<std::string>{WatchDynSym}));
            EXPECT_EQ(Scheduled->NonNegativeInitHooks, (std::vector<std::string>{DefaultSym}));
        }
    }
} // namespace ink::sema::test
