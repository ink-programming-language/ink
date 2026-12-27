#include "sema_test_helpers.h"

#include "ink/sema/query/query_engine.h"

namespace ink::sema::test
{
    // Recursive queries retain the diagnostic of the repeated operation, including class/interface hierarchy, layout, and protocol requests.
    TEST(SemaDiagnosticRouteTest, QueryCycles)
    {
        using enum core::DiagnosticKind;
        struct Case
        {
                QueryKind Query;
                core::DiagnosticKind Expected;
                bool IsInterface = false;
        };
        constexpr Case Cases[] = {
            {QueryKind::GlobalInitValue, SemaGlobalInitCycle, false},
            {QueryKind::ExpandDeclScope, SemaExpansionOrderCycle, false},
            {QueryKind::ProtocolCapability, SemaProtocolQueryCycle, false},
            {QueryKind::EnumDiscriminant, SemaEnumDiscriminantCycle, false},
            {QueryKind::TypeLayoutCompute, SemaRecursiveValueLayoutCycle, false},
            {QueryKind::ClassOrInterfaceHierarchy, SemaClassInheritanceCycle, false},
            {QueryKind::ClassOrInterfaceHierarchy, SemaInterfaceInheritanceCycle, true},
        };
        for (const auto& Entry : Cases)
        {
            SemaTestHarness Harness;
            const auto Source = Harness.Sources.tryAddSource("cycle.ink", "x");
            ASSERT_TRUE(Source);
            const auto Mod = Harness.Session->registerSourceModule("app", "app", "", false, *Source, nullptr);
            ASSERT_TRUE(Mod);
            auto& Engine = Harness.Session->queryEngine();
            QueryKey Key;
            if (Entry.Query == QueryKind::ClassOrInterfaceHierarchy)
            {
                SemDeclHeader Header;
                Header.Kind = Entry.IsInterface ? SemDeclKind::Interface : SemDeclKind::Class;
                const hir::DefId NominalDef = Harness.Session->allocateDefId(*Mod, std::move(Header));
                const hir::TypeId NominalType = Harness.Session->typeTable().internNominal(NominalDef, hir::TypeFlags::None);
                Key = QueryKey::makeType(Entry.Query, NominalType);
            }
            else if (Entry.Query == QueryKind::ProtocolCapability)
            {
                Key = QueryKey::makeProtocol(ProtocolOpKind::HasEq, Harness.Session->typeTable().builtinBool(), *Mod);
            }
            else if (Entry.Query == QueryKind::TypeLayoutCompute)
            {
                Key = QueryKey::makeType(Entry.Query, Harness.Session->typeTable().builtinBool());
            }
            else
            {
                Key = QueryKey::makeDecl(Entry.Query, hir::DefId{0U, 1U});
            }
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
