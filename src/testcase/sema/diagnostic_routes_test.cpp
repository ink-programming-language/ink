#include "sema_test_helpers.h"

#include "ink/sema/query/query_engine.h"

namespace ink::sema::test
{
    // Recursive queries retain the diagnostic of the repeated operation, including layout and protocol requests.
    TEST(SemaDiagnosticRouteTest, QueryCycles)
    {
        using enum core::DiagnosticKind;
        struct Case
        {
                QueryKind Query;
                core::DiagnosticKind Expected;
        };
        constexpr Case Cases[] = {
            {QueryKind::GlobalInitValue, SemaGlobalInitCycle},
            {QueryKind::ExpandDeclScope, SemaExpansionOrderCycle},
            {QueryKind::ProtocolCapability, SemaProtocolQueryCycle},
            {QueryKind::EnumDiscriminant, SemaEnumDiscriminantCycle},
            {QueryKind::TypeLayoutCompute, SemaRecursiveValueLayoutCycle},
            {QueryKind::ClassOrInterfaceHierarchy, SemaClassInheritanceCycle},
        };
        for (const auto& Entry : Cases)
        {
            SemaTestHarness Harness;
            const auto Source = Harness.Sources.tryAddSource("cycle.ink", "x");
            ASSERT_TRUE(Source);
            auto& Engine = Harness.Session->queryEngine();
            const auto TypeQuery = Entry.Query == QueryKind::TypeLayoutCompute || Entry.Query == QueryKind::ProtocolCapability;
            const auto Key = TypeQuery ? QueryKey::makeType(Entry.Query, Harness.Session->typeTable().builtinBool()) : QueryKey::makeDecl(Entry.Query, hir::DefId{0U, 1U});
            const auto Span = core::SourceRange::fromByteOffsets(0U, 1U);
            QueryGuard Root(Engine, Key, *Source, Span);
            ASSERT_EQ(Root.enterResult(), QueryEnterResult::Entered);
            {
                QueryGuard Repeated(Engine, Key, *Source, Span);
                EXPECT_EQ(Repeated.enterResult(), QueryEnterResult::CycleDetected);
            }
            EXPECT_EQ(Root.finish(QueryOutcome::Failure), QueryStatus::Failed);
            EXPECT_EQ(Harness.countDiagnostic(Entry.Expected), 1U) << Harness.dumpDiagnostics();
        }
    }

    // Failures resolving module paths must survive the import retry pass.
    TEST(SemaDiagnosticRouteTest, ModulePaths)
    {
        struct Case
        {
                const char* Source;
                core::DiagnosticKind Expected;
        };
        constexpr Case Cases[] = {
            {"import app.mod;", core::DiagnosticKind::SemaReservedModSegment},
            {"import app.main;", core::DiagnosticKind::SemaSelfModuleImport},
            {"import app.missing;", core::DiagnosticKind::SemaModuleNotFound},
        };
        for (const auto& Entry : Cases)
        {
            SemaTestHarness Harness;
            ASSERT_TRUE(Harness.addSourceModule("app.main", Entry.Source));
            EXPECT_FALSE(Harness.compile().Succeeded);
            EXPECT_TRUE(Harness.hasDiagnostic(Entry.Expected)) << Entry.Source << Harness.dumpDiagnostics();
        }
    }

    // The executable-root contract rejects an otherwise valid library that has no entry function.
    TEST(SemaDiagnosticRouteTest, MissingMain)
    {
        SemaSessionOptions Options;
        Options.IsExecutableRoot = true;
        SemaTestHarness Harness(makeTestTarget(), std::move(Options));
        ASSERT_TRUE(Harness.addSourceModule("app", "func f() -> i32 { return 1; }"));
        EXPECT_FALSE(Harness.compile().Succeeded);
        EXPECT_TRUE(Harness.hasDiagnostic(core::DiagnosticKind::SemaInvalidProgramEntry)) << Harness.dumpDiagnostics();
    }
} // namespace ink::sema::test
