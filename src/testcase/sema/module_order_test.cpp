#include "sema_test_helpers.h"

#include "ink/sema/expand/decl_expander.h"
#include "ink/sema/query/query_engine.h"

namespace ink::sema::test
{
    // Expansion cache entries belong to individual modules even when imports form a cycle.
    TEST(ModuleOrderTest, IsolatesExpansionFailuresAndCacheHits)
    {
        for (const bool Reverse : {false, true})
        {
            SemaTestHarness Harness;
            const auto Bad = Harness.addSourceModule(Reverse ? "app.z" : "app.a", Reverse ? "import app.a; using X = i32; using X = bool;" : "import app.z; using X = i32; using X = bool;");
            const auto Good = Harness.addSourceModule(Reverse ? "app.a" : "app.z", Reverse ? "import app.z; using Y = i32;" : "import app.a; using Y = i32;");
            ASSERT_TRUE(Bad && Good);
            EXPECT_FALSE(Harness.compile().Succeeded);
            for (const auto Module : {*Bad, *Good})
            {
                const bool Failed = Module == *Bad;
                const auto* Provider = Harness.Session->getSourceModule(Module);
                ASSERT_NE(Provider, nullptr);
                const auto Key = QueryKey::makeDecl(QueryKind::ExpandDeclScope, Provider->moduleDef());
                auto& Queries = Harness.Session->queryEngine();
                EXPECT_EQ(Queries.statusOf(Key), Failed ? QueryStatus::Failed : QueryStatus::Completed) << Harness.dumpDiagnostics();
                const auto* Record = Harness.Session->findExpandedContainer(Provider->moduleDef(), nullptr);
                ASSERT_NE(Record, nullptr);
                EXPECT_EQ(Record->ExpansionCompleted, !Failed);
                QueryGuard Repeat(Queries, Key, Provider->sourceId(), {});
                EXPECT_EQ(Repeat.enterResult(), Failed ? QueryEnterResult::CacheHitFailed : QueryEnterResult::CacheHitCompleted);
            }
        }
    }

    // Imported signatures in the same cycle must participate regardless of module names and registration order.
    TEST(ModuleOrderTest, ChecksOverloadsAfterAllSignaturesInCycle)
    {
        for (const bool ImportFirst : {false, true})
        {
            const std::string Importer = ImportFirst ? "app.a" : "app.z";
            const std::string Exporter = ImportFirst ? "app.z" : "app.a";
            for (const bool Reverse : {false, true})
            {
                for (const bool Conflict : {false, true})
                {
                    SemaTestHarness Harness;
                    const auto Local = "from " + Exporter + " import f; func f(x: " + (Conflict ? "i32" : "i64") + ") -> i32 { return 3; }";
                    const auto Remote = "import " + Importer + "; public func f(x: i32) -> i32 { return x; }";
                    ASSERT_TRUE(Harness.addSourceModule(Reverse ? Exporter : Importer, Reverse ? Remote : Local));
                    ASSERT_TRUE(Harness.addSourceModule(Reverse ? Importer : Exporter, Reverse ? Local : Remote));
                    EXPECT_EQ(Harness.compile().Succeeded, !Conflict) << Harness.dumpDiagnostics();
                    EXPECT_EQ(Harness.hasDiagnostic(core::DiagnosticKind::SemaDuplicateDeclaration), Conflict) << Harness.dumpDiagnostics();
                }
            }
        }
    }

    // A dependency precedes its user, while unrelated ready modules use their canonical paths.
    TEST(ModuleOrderTest, OrdersReadyComponentsByPathAfterDependencies)
    {
        for (const bool Reverse : {false, true})
        {
            SemaTestHarness Harness;
            const auto First = Harness.addSourceModule(Reverse ? "app.z" : "app.a", Reverse ? "using Z = 1;" : "import app.z; using A = 1;");
            const auto Second = Harness.addSourceModule("app.b", "using B = 1;");
            const auto Third = Harness.addSourceModule(Reverse ? "app.a" : "app.z", Reverse ? "import app.z; using A = 1;" : "using Z = 1;");
            ASSERT_TRUE(First && Second && Third);
            EXPECT_FALSE(Harness.compile().Succeeded);
            std::vector<core::SourceId> Sources;
            for (const auto& Diagnostic : Harness.Collector.diagnostics())
            {
                if (Diagnostic.Kind == core::DiagnosticKind::SemaTypeAliasNotAType)
                {
                    Sources.push_back(Diagnostic.Source);
                }
            }
            ASSERT_EQ(Sources.size(), 3U) << Harness.dumpDiagnostics();
            EXPECT_EQ(Sources[0], Harness.Session->getSourceModule(*Second)->sourceId());
            EXPECT_EQ(Sources[1], Harness.Session->getSourceModule(Reverse ? *First : *Third)->sourceId());
            EXPECT_EQ(Sources[2], Harness.Session->getSourceModule(Reverse ? *Third : *First)->sourceId());
        }
    }
} // namespace ink::sema::test
