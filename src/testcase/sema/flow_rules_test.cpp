#include "sema_test_helpers.h"

#include "ink/sema/emission/init_hook_scheduler.h"

#include <algorithm>
#include <string>

namespace ink::sema::test
{
    // A return in a redundant default is unreachable, but omitting one boolean case makes it violate noreturn.
    TEST(SemaFlowRulesTest, OnlyReachableDefaultCanReturnFromNoReturnFunction)
    {
        for (bool Complete : {true, false})
        {
            BuiltinSemaTestHarness Harness;
            const std::string Cases = Complete ? "true, false" : "true";
            ASSERT_TRUE(Harness.addSourceModule("app", "#[noreturn] func f(b: bool) -> void { switch (b) { case " + Cases + ": { while (true) {} } default: { return; } } }"));
            EXPECT_EQ(Harness.compile().Succeeded, Complete) << Harness.dumpDiagnostics();
            EXPECT_EQ(Harness.hasDiagnostic(core::DiagnosticKind::SemaWarnUnreachableDefault), Complete);
            EXPECT_EQ(Harness.hasDiagnostic(core::DiagnosticKind::SemaNoreturnFunctionReturns), !Complete);
        }
    }

    // Reading a variable solely in a redundant default does not count as a reachable use.
    TEST(SemaFlowRulesTest, UnreachableDefaultDoesNotMarkSlotsAsRead)
    {
        SemaTestHarness Harness;
        ASSERT_TRUE(Harness.addSourceModule("app", "func f(b: bool) -> void { var x: i32; switch (b) { case true, false: {} default: { _ = x; } } }"));
        EXPECT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        EXPECT_TRUE(Harness.hasDiagnostic(core::DiagnosticKind::SemaWarnUnusedVariable));
        EXPECT_FALSE(Harness.hasDiagnostic(core::DiagnosticKind::SemaUseOfUninitializedVar));
    }

    // Leaving a nested defer scope preserves the enclosing registration and its diagnostic origin.
    TEST(SemaFlowRulesTest, DeferBindingsSurviveNestedRegistration)
    {
        BuiltinSemaTestHarness Harness;
        const std::string Text = "func f() -> i32 { var x: i32 = 1; defer x = 2; { defer _ = x; } return move(x); }";
        ASSERT_TRUE(Harness.addSourceModule("app", Text));
        EXPECT_FALSE(Harness.compile().Succeeded);
        ASSERT_EQ(Harness.countDiagnostic(core::DiagnosticKind::SemaMoveDeferBoundVar), 1U) << Harness.dumpDiagnostics();
        for (const auto& Diag : Harness.Collector.diagnostics())
        {
            if (Diag.Kind == core::DiagnosticKind::SemaMoveDeferBoundVar)
            {
                ASSERT_EQ(Diag.Related.size(), 1U);
                EXPECT_EQ(Diag.Related.front().Kind, core::DiagnosticRelatedKind::DeferBoundHere);
                EXPECT_EQ(Diag.Related.front().Span.getBegin().getByteOffset(), Text.find("defer"));
            }
        }
    }

    // Leaving a nested defer restores the outer return barrier, and leaving the outer defer removes it.
    TEST(SemaFlowRulesTest, RestoresReturnBoundaryAfterNestedDefer)
    {
        SemaTestHarness Harness;
        const std::string Text = "func f() -> void { defer { defer {} return; } return; }";
        ASSERT_TRUE(Harness.addSourceModule("app", Text));
        EXPECT_FALSE(Harness.compile().Succeeded);
        ASSERT_EQ(Harness.countDiagnostic(core::DiagnosticKind::SemaControlFlowCrossesBoundary), 1U) << Harness.dumpDiagnostics();
        for (const auto& Diag : Harness.Collector.diagnostics())
        {
            if (Diag.Kind == core::DiagnosticKind::SemaControlFlowCrossesBoundary)
            {
                EXPECT_EQ(Diag.Span.getBegin().getByteOffset(), Text.find("return"));
            }
        }
    }

    // A deferred body cannot move an enclosing slot even when it is itself inside a defer.
    TEST(SemaFlowRulesTest, NestedDeferCannotMoveOuterLocal)
    {
        BuiltinSemaTestHarness Harness;
        ASSERT_TRUE(Harness.addSourceModule("app", "func f() -> void { defer { var x: i32 = 1; defer { _ = move(x); } } }"));
        EXPECT_FALSE(Harness.compile().Succeeded);
        EXPECT_EQ(Harness.countDiagnostic(core::DiagnosticKind::SemaDeferMovesOuterVar), 1U) << Harness.dumpDiagnostics();
        EXPECT_FALSE(Harness.hasDiagnostic(core::DiagnosticKind::SemaMoveDeferBoundVar));
    }

    // Defer registers only from its statement to the end of the current block, including loop bodies.
    TEST(SemaFlowRulesTest, DeferBindingsStayInTheirLexicalScope)
    {
        BuiltinSemaTestHarness Harness;
        ASSERT_TRUE(Harness.addSourceModule("app", R"ink(func f(c: bool) -> i32
{
    var x: i32 = 1;
    while (c)
    {
        _ = move(x);
        x = 1;
        defer _ = x;
    }
    if (c) { defer _ = x; }
    else { defer { var x: i32 = 1; _ = move(x); } }
    return move(x);
}
)ink"));
        EXPECT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
    }

    // Loop fixed-point iterations must not duplicate a move diagnostic, even if a subsequent assignment restores x.
    TEST(SemaFlowRulesTest, LoopReportsActiveDeferMoveOnce)
    {
        BuiltinSemaTestHarness Harness;
        ASSERT_TRUE(Harness.addSourceModule("app", "func f(c: bool) -> void { var x: i32 = 1; defer _ = x; while (c) { _ = move(x); x = 2; } }"));
        EXPECT_FALSE(Harness.compile().Succeeded);
        EXPECT_EQ(Harness.countDiagnostic(core::DiagnosticKind::SemaMoveDeferBoundVar), 1U) << Harness.dumpDiagnostics();
    }

    // A branch may already initialize a const without any repeated loop execution.
    TEST(SemaFlowRulesTest, DelayedConstReportsThePriorWrite)
    {
        SemaTestHarness Harness;
        ASSERT_TRUE(Harness.addSourceModule("app", "func f(c: bool) -> i32 { const x: i32; if (c) { x = 1; } x = 2; return x; }"));
        EXPECT_FALSE(Harness.compile().Succeeded);
        EXPECT_TRUE(Harness.hasDiagnostic(core::DiagnosticKind::SemaConstDelayedInitInLoop));
        EXPECT_NE(Harness.dumpDiagnostics().find("already initialized on some control-flow paths"), std::string::npos);
    }

    // Program scheduling recovers a shortest path through unmarked modules, independent of duplicate or reversed input edges.
    TEST(SemaFlowRulesTest, ProgramHookCycleFollowsCanonicalEdges)
    {
        const ProgramInitHookDesc Hooks[] = {
            {"app.b", "b_init", 0, 0U},
            {"app.a", "a_init", 0, 0U},
        };
        ProgramModuleDepDesc Edges[] = {
            {"app.d", "app.a"},
            {"app.c", "app.a"},
            {"app.c", "app.a"},
            {"app.b", "app.d"},
            {"app.b", "app.c"},
            {"app.a", "app.b"},
        };
        for (int I = 0; I < 2; ++I)
        {
            const auto Plan = InitHookScheduler::scheduleProgramStartup(Hooks, {}, Edges, {}, {});
            INK_ASSERT_ERROR_DIAGNOSTIC(Plan, SemaInitHookPriorityGroupCycle);
            EXPECT_NE(core::formatDiagnosticMessage(Plan.error()).Message.find("app.a -> app.c -> app.b -> app.a"), std::string::npos);
            std::ranges::reverse(Edges);
        }
    }

    // The package check uses the same dependency-to-user path and accepts multiple hooks from the same module.
    TEST(SemaFlowRulesTest, PackageHookCycleIncludesIntermediateModule)
    {
        BuiltinSemaTestHarness Harness;
        ASSERT_TRUE(Harness.addSourceModule("app.c", "import app.a;"));
        ASSERT_TRUE(Harness.addSourceModule("app.a", "import app.b; #[init(0)] func first() -> void {} #[init(0)] func second() -> void {}"));
        ASSERT_TRUE(Harness.addSourceModule("app.b", "import app.c; #[init(0)] func third() -> void {}"));
        EXPECT_FALSE(Harness.compile().Succeeded);
        ASSERT_TRUE(Harness.hasDiagnostic(core::DiagnosticKind::SemaInitHookPriorityGroupCycle)) << Harness.dumpDiagnostics();
        EXPECT_NE(Harness.dumpDiagnostics().find("app.a -> app.c -> app.b -> app.a"), std::string::npos);
    }

    // Local #[allow(unused_variable)] suppresses INK-S9001, unreachable locals do not trigger INK-S9001, and invalid local attributes are rejected.
    TEST(SemaFlowRulesTest, LocalAllowUnreachableLocalsAndIllegalLocalAttributes)
    {
        BuiltinSemaTestHarness Allowed;
        ASSERT_TRUE(Allowed.addSourceModule("app", R"ink(
func f() -> i32
{
    #[allow(unused_variable)]
    var silenced: i32 = 1;
    return 0;
    var unreachableLocal: i32 = 2;
}
)ink"));
        EXPECT_TRUE(Allowed.compile().Succeeded) << Allowed.dumpDiagnostics();
        EXPECT_FALSE(Allowed.hasDiagnostic(core::DiagnosticKind::SemaWarnUnusedVariable)) << Allowed.dumpDiagnostics();
        EXPECT_TRUE(Allowed.hasDiagnostic(core::DiagnosticKind::SemaWarnUnreachableCode)) << Allowed.dumpDiagnostics();

        expectSourceDiagnostic("func f() -> void { #[noreturn] var bad: i32 = 1; _ = bad; }\n", core::DiagnosticKind::SemaAttributeTargetOrScopeMismatch);
    }
} // namespace ink::sema::test
