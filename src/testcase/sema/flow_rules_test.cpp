#include "sema_test_helpers.h"

#include "ink/sema/diagnostics/sema_diag_emitter.h"
#include "ink/sema/emission/init_hook_scheduler.h"

#include <algorithm>
#include <string>

namespace ink::sema::test
{
    // A direct argument borrow protects its selected slots until this call completes, including nested arguments.
    TEST(SemaFlowRulesTest, RejectsMovesAcrossActiveArgumentBorrows)
    {
        for (const auto* Call : {"take(x, move(x))", "take(x, consume(move(x)))", "take(if (c) y else x, move(x))", "reverse(a = x, b = move(x))", "fp(x, move(x))"})
        {
            SCOPED_TRACE(Call);
            BuiltinSemaTestHarness Harness;
            const std::string Source = std::string(R"ink(
func take(a: &const i32, b: i32) -> void {}
func reverse(b: i32, a: &const i32) -> void {}
func consume(x: i32) -> i32 { return x; }
public func run(c: bool, fp: func_ptr(&const i32, i32) -> void) -> void {
    var x: i32 = 1;
    var y: i32 = 2;
)ink") + Call + "; }";
            const auto Module = Harness.addSourceModule("app", Source);
            ASSERT_TRUE(Module);
            EXPECT_FALSE(Harness.compile().Succeeded);
            INK_ASSERT_OK_AND_ASSIGN(const auto* Diag, Harness.findUniqueDiagnostic(core::DiagnosticKind::SemaCallArgBorrowMoveConflict));
            EXPECT_EQ(core::sourceTextInRange(Source, Diag->Span), "move(x)");
            const auto Def = Harness.findDecl(*Module, "run");
            ASSERT_TRUE(Def);
            EXPECT_EQ(Harness.Session->findLoweredBody(BodyLookupKey{*Def}), nullptr);
        }
    }

    // Value arguments, independent temporary slots and completed nested calls do not keep the original slot borrowed.
    TEST(SemaFlowRulesTest, ReleasesCallBorrowsAtTheRightBoundary)
    {
        BuiltinSemaTestHarness Harness;
        ASSERT_TRUE(Harness.addSourceModule("app", R"ink(
func take(a: &const i32, b: i32) -> void {}
func copy(a: i32, b: i32) -> void {}
func read(a: &const i32) -> i32 { return a; }
public func run(x: i32, y: i32, z: i32, w: i32) -> void {
    take(x, move(y));
    copy(read(x), move(x));
    take(w + 1, move(w));
    copy(z, move(z));
}
)ink"));
        EXPECT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
    }

    // Every possible destination must still be live after the RHS, including repeated arms and nested dereferences.
    TEST(SemaFlowRulesTest, RechecksAssignmentBasesAfterMovingTheValue)
    {
        using enum core::DiagnosticKind;
        struct Case
        {
                const char* Statement;
                const char* Base;
                core::DiagnosticKind Expected;
        };
        constexpr Case Cases[] = {
            {"(if (c) x else y) = move(x)", "x", SemaUseAfterMove},
            {"(if (c) x else y) += move(y)", "y", SemaUseAfterMove},
            {"(if (c) x else (if (d) y else x)) = move(x)", "x", SemaUseAfterMove},
            {"(if (c) x else y) = if (d) move(x) else 0", "x", SemaUseOfMaybeInitializedVar},
            {"*p = read(move(p))", "p", SemaUseAfterMove},
            {"*(if (c) p else q) += read(move(q))", "q", SemaUseAfterMove},
            {"(if (c) *p else y) = read(move(p))", "p", SemaUseAfterMove},
            {"**pp = read(*move(pp))", "pp", SemaUseAfterMove},
            {"x += move(x)", "x", SemaUseAfterMove},
        };
        for (const auto& Item : Cases)
        {
            SCOPED_TRACE(Item.Statement);
            BuiltinSemaTestHarness Harness;
            const std::string Source = std::string(R"ink(
func read(p: *i32) -> i32 { return *p; }
public func run(c: bool, d: bool, p: *i32, q: *i32, pp: **i32) -> void {
    var x: i32 = 1;
    var y: i32 = 2;
)ink") + Item.Statement + "; }";
            const auto Module = Harness.addSourceModule("app", Source);
            ASSERT_TRUE(Module);
            EXPECT_FALSE(Harness.compile().Succeeded);
            INK_ASSERT_OK_AND_ASSIGN(const auto* Diag, Harness.findUniqueDiagnostic(Item.Expected));
            EXPECT_EQ(core::sourceTextInRange(Source, Diag->Span), Item.Base);
            EXPECT_EQ(Harness.Session->diagEmitter().hardErrorCount(), 1U) << Harness.dumpDiagnostics();
            const auto Def = Harness.findDecl(*Module, "run");
            ASSERT_TRUE(Def);
            EXPECT_EQ(Harness.Session->findLoweredBody(BodyLookupKey{*Def}), nullptr);
        }
    }

    // Selecting a target evaluates its condition once and does not protect unrelated slots or prevent whole-slot rebuilding.
    TEST(SemaFlowRulesTest, KeepsAssignmentSelectionSeparateFromWriteback)
    {
        BuiltinSemaTestHarness Harness;
        ASSERT_TRUE(Harness.addSourceModule("app", R"ink(
func read(p: *i32) -> i32 { return *p; }
func choose(c: bool) -> i32 { return if (c) 1 else 2; }
public func run(c: bool, d: bool, p: *i32, q: *i32, z: i32) -> i32 {
    var x: i32 = 1;
    var y: i32 = 2;
    (if (move(c)) x else y) = move(z);
    (if (d) x else y) += choose(move(d));
    *p = read(move(q));
    x = move(x);
    return move(x) + y;
}
)ink"));
        EXPECT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
    }

    // Invalid targets and rejected moves already have a diagnostic before writeback.
    TEST(SemaFlowRulesTest, DoesNotRepeatAssignmentBaseErrors)
    {
        BuiltinSemaTestHarness Harness;
        ASSERT_TRUE(Harness.addSourceModule("app", R"ink(
func uninit(c: bool) -> void { var x: i32; var y: i32 = 1; (if (c) x else y) = 2; }
func bound(c: bool) -> void { var x: i32 = 1; var y: i32 = 2; defer _ = x; (if (c) x else y) = move(x); }
)ink"));
        EXPECT_FALSE(Harness.compile().Succeeded);
        EXPECT_EQ(Harness.countDiagnostic(core::DiagnosticKind::SemaUseOfUninitializedVar), 1U);
        EXPECT_EQ(Harness.countDiagnostic(core::DiagnosticKind::SemaMoveDeferBoundVar), 1U);
        EXPECT_EQ(Harness.Session->diagEmitter().hardErrorCount(), 2U) << Harness.dumpDiagnostics();
    }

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
        INK_ASSERT_OK_AND_ASSIGN(const auto* Diag, Harness.findUniqueDiagnostic(core::DiagnosticKind::SemaMoveDeferBoundVar));
        ASSERT_EQ(Diag->Related.size(), 1U);
        EXPECT_EQ(Diag->Related.front().Kind, core::DiagnosticRelatedKind::DeferBoundHere);
        EXPECT_EQ(Diag->Related.front().Span.getBegin().getByteOffset(), Text.find("defer"));
    }

    // Leaving a nested defer restores the outer return barrier, and leaving the outer defer removes it.
    TEST(SemaFlowRulesTest, RestoresReturnBoundaryAfterNestedDefer)
    {
        SemaTestHarness Harness;
        const std::string Text = "func f() -> void { defer { defer {} return; } return; }";
        ASSERT_TRUE(Harness.addSourceModule("app", Text));
        EXPECT_FALSE(Harness.compile().Succeeded);
        INK_ASSERT_OK_AND_ASSIGN(const auto* Diag, Harness.findUniqueDiagnostic(core::DiagnosticKind::SemaControlFlowCrossesBoundary));
        EXPECT_EQ(Diag->Span.getBegin().getByteOffset(), Text.find("return"));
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

    // Hook-free dependencies unlock b before the first choice and a before the second, both ahead of c.
    TEST(SemaFlowRulesTest, SchedulesThroughHookFreeDependenciesBeforeBreakingTies)
    {
        const ProgramInitHookDesc Hooks[] = {
            {"app.c", "init_c", 0, 0U},
            {"app.a", "init_a", 0, 0U},
            {"app.b", "init_b", 0, 0U},
        };
        const ProgramModuleDepDesc Edges[] = {
            {"app.a", "app.middle"},
            {"app.middle", "app.b"},
            {"app.b", "app.leaf"},
        };
        INK_ASSERT_OK_AND_ASSIGN(const auto Plan, InitHookScheduler::scheduleProgramStartup(Hooks, {}, Edges, {}, {}));
        EXPECT_EQ(Plan.NonNegativeInitHooks, (std::vector<std::string>{"init_b", "init_a", "init_c"}));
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
