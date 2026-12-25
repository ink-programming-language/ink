#include "builtin_fixture.h"
#include "sema_test_helpers.h"

#include "ink/sema/emission/init_hook_scheduler.h"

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
} // namespace ink::sema::test
