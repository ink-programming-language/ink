#include "builtin_fixture.h"
#include "sema_test_helpers.h"

#include "ink/sema/emission/init_hook_scheduler.h"
#include "ink/sema/emission/reachability_collector.h"
#include "ink/sema/types/symbol_mangler.h"

#include <gtest/gtest.h>

namespace ink::sema::test
{
    // The 32-bit stdcall convention is unavailable on the x86-64 Windows target.
    TEST(SemaAbiDiagnosticTest, RejectsUnsupportedCallingConvention)
    {
        SemaTestHarness Harness(makeTestTarget(target::TargetArch::X86_64));
        bindTestBuiltins(*Harness.Session);
        ASSERT_TRUE(Harness.addSourceModule("app", R"ink(#[abi("stdcall")] #[linkImport("external_fn")] func externalFn(x: i32) -> i32;)ink"));
        EXPECT_FALSE(Harness.compile().Succeeded);
        EXPECT_TRUE(Harness.hasDiagnostic(core::DiagnosticKind::SemaUnsupportedAbi)) << Harness.dumpDiagnostics();
    }

    // On 32-bit Windows stdcall is available but cannot accept a C variadic tail.
    TEST(SemaAbiDiagnosticTest, RejectsVariadicStdCall)
    {
        SemaTestHarness Harness(makeTestTarget(target::TargetArch::X86));
        bindTestBuiltins(*Harness.Session);
        ASSERT_TRUE(Harness.addSourceModule("app", R"ink(#[abi("stdcall")] #[linkImport("external_fn")] func externalFn(x: i32, ...) -> i32;)ink"));
        EXPECT_FALSE(Harness.compile().Succeeded);
        EXPECT_TRUE(Harness.hasDiagnostic(core::DiagnosticKind::SemaUnsupportedCVariadic)) << Harness.dumpDiagnostics();
        EXPECT_FALSE(Harness.hasDiagnostic(core::DiagnosticKind::SemaUnsupportedAbi));
    }

    // Allocator uniqueness is enforced across modules of a single package.
    TEST(SemaAbiDiagnosticTest, RejectsMultiplePackageAllocators)
    {
        SemaTestHarness Harness;
        bindTestBuiltins(*Harness.Session);
        ASSERT_TRUE(Harness.addSourceModule("app.alpha", "#[globalAllocator] const first: i32 = 1;"));
        ASSERT_TRUE(Harness.addSourceModule("app.beta", "#[globalAllocator] const second: i32 = 2;"));
        EXPECT_FALSE(Harness.compile().Succeeded);
        EXPECT_TRUE(Harness.hasDiagnostic(core::DiagnosticKind::SemaMultipleGlobalAllocators)) << Harness.dumpDiagnostics();
    }

    // A dependency cycle only conflicts when both modules contribute hooks to the same priority group.
    TEST(SemaAbiDiagnosticTest, RejectsCycleWithinInitPriorityGroup)
    {
        ProgramInitHookDesc Hooks[] = {
            {"app.alpha", "alpha_init", -1, 0U},
            {"app.beta", "beta_init", -1, 0U},
        };
        const ProgramModuleDepDesc Edges[] = {
            {"app.alpha", "app.beta"},
            {"app.beta", "app.alpha"},
        };
        const auto Cycle = InitHookScheduler::scheduleProgramStartup(Hooks, {}, Edges, {}, {});
        ASSERT_FALSE(Cycle);
        ink::test::expectDiagnostic(Cycle.error(), core::DiagnosticKind::SemaInitHookPriorityGroupCycle);
        Hooks[1].Priority = 1;
        const auto Separated = InitHookScheduler::scheduleProgramStartup(Hooks, {}, Edges, {}, {});
        ASSERT_TRUE(Separated);
        ASSERT_EQ(Separated->NegativeInitHooks.size(), 1U);
        ASSERT_EQ(Separated->NonNegativeInitHooks.size(), 1U);
        EXPECT_EQ(Separated->NegativeInitHooks.front(), "alpha_init");
        EXPECT_EQ(Separated->NonNegativeInitHooks.front(), "beta_init");
    }

    // SemaDriver Phase 5 detects intra-package #[init] cycles within the same priority group.
    TEST(SemaAbiDiagnosticTest, RejectsIntraPackageInitPriorityCycleEndToEnd)
    {
        SemaTestHarness Harness;
        bindTestBuiltins(*Harness.Session);
        ASSERT_TRUE(Harness.addSourceModule("app.alpha", "import app.beta;\n#[init(0)] func aInit() -> void {}\n"));
        ASSERT_TRUE(Harness.addSourceModule("app.beta", "import app.alpha;\n#[init(0)] func bInit() -> void {}\n"));
        EXPECT_FALSE(Harness.compile().Succeeded);
        EXPECT_TRUE(Harness.hasDiagnostic(core::DiagnosticKind::SemaInitHookPriorityGroupCycle)) << Harness.dumpDiagnostics();
    }

    // Same-module private helpers called only by a private entry keep LocalInternal linkage, private #[globalAllocator] is traced, and DropInPlace uses the dp tag.
    TEST(SemaAbiDiagnosticTest, ReachabilityLocalInternalAllocatorAndDropInPlaceTag)
    {
        SemaTestHarness Harness;
        bindTestBuiltins(*Harness.Session);
        const auto Mod = Harness.addSourceModule("app", R"ink(
struct Box {}
#[globalAllocator]
const myAlloc: i32 = 1;
func privHelper(x: i32) -> i32 { return x + 1; }
#[abi("C")]
#[linkExport("entry_fn")]
func entryFn(x: i32) -> i32 { return privHelper(x); }
)ink");
        ASSERT_TRUE(Mod.has_value());
        const SemaCompileOutput Out = Harness.compile();
        ASSERT_TRUE(Out.Succeeded) << Harness.dumpDiagnostics();
        ASSERT_NE(Out.Reachability, nullptr);

        const auto BoxDef = Harness.findDecl(*Mod, "Box");
        const auto HelperDef = Harness.findDecl(*Mod, "privHelper");
        const auto EntryDef = Harness.findDecl(*Mod, "entryFn");
        const auto AllocDef = Harness.findDecl(*Mod, "myAlloc");
        ASSERT_TRUE(BoxDef.has_value() && HelperDef.has_value() && EntryDef.has_value() && AllocDef.has_value());

        bool SawHelperInternal = false;
        bool SawEntryExternal = false;
        bool SawAllocExternal = false;
        for (const EmittedSymbolPlan& Plan : Out.Reachability->symbolPlans())
        {
            if (Plan.Def == *HelperDef)
            {
                SawHelperInternal = Plan.Linkage == MachineLinkageKind::LocalInternal;
            }
            if (Plan.Def == *EntryDef)
            {
                SawEntryExternal = Plan.Linkage == MachineLinkageKind::ExternalStrong;
            }
            if (Plan.Def == *AllocDef)
            {
                SawAllocExternal = Plan.Linkage == MachineLinkageKind::ExternalStrong;
            }
        }
        EXPECT_TRUE(SawHelperInternal);
        EXPECT_TRUE(SawEntryExternal);
        EXPECT_TRUE(SawAllocExternal);

        static_cast<void>(Harness.Session->typeTable().internNominal(*BoxDef, hir::TypeFlags::None));
        const std::string NormalName = Harness.Driver->mangler().mangleFunction(*HelperDef, nullptr, 0U, hir::SynthLifecycleTag::None);
        const std::string DropName = Harness.Driver->mangler().mangleFunction(*BoxDef, nullptr, 0U, hir::SynthLifecycleTag::DropInPlace);
        EXPECT_TRUE(NormalName.starts_with("_INKv2_fn_")) << NormalName;
        EXPECT_TRUE(DropName.starts_with("_INKv2_dp_")) << DropName;
        EXPECT_NE(NormalName, DropName);
    }
} // namespace ink::sema::test
