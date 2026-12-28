#include "ink/core/diagnostic/diagnostic_formatter.h"
#include "../diagnostic_coverage.h"
#include "ink/toolchain/workspace/workspace_graph.h"

#include <gtest/gtest.h>

namespace ink::toolchain::workspace::test
{
    // Verify workspace_model builds deterministic topological order, transitive closures, and diagnoses cycles, missing dependencies, duplicate names, and empty names without codegen/sema dependencies.
    TEST(WorkspaceModelClientTest, BuildsDeterministicDagAndDiagnosesGraphErrors)
    {
        // Valid 3-package DAG: app -> lib_b -> lib_a, app -> lib_a.
        const PackageSpecInput ValidSpecs[] = {
            PackageSpecInput{.PackageName = "app", .DirectDependencyNames = {"lib_b", "lib_a"}},
            PackageSpecInput{.PackageName = "lib_b", .DirectDependencyNames = {"lib_a"}},
            PackageSpecInput{.PackageName = "lib_a"},
        };
        const auto Graph = WorkspaceModelBuilder::buildGraph(ValidSpecs);
        ASSERT_TRUE(Graph.has_value());
        ASSERT_EQ(Graph->Nodes.size(), 3U);
        ASSERT_EQ(Graph->TopologicalOrder.size(), 3U);

        const auto IdA = Graph->findNode("lib_a");
        const auto IdB = Graph->findNode("lib_b");
        const auto IdApp = Graph->findNode("app");
        ASSERT_TRUE(IdA.has_value());
        ASSERT_TRUE(IdB.has_value());
        ASSERT_TRUE(IdApp.has_value());
        EXPECT_EQ(Graph->TopologicalOrder[0], *IdA);
        EXPECT_EQ(Graph->TopologicalOrder[1], *IdB);
        EXPECT_EQ(Graph->TopologicalOrder[2], *IdApp);

        const auto Closure = Graph->transitiveClosure(*IdApp);
        ASSERT_EQ(Closure.size(), 2U);
        EXPECT_EQ(Closure[0], *IdA);
        EXPECT_EQ(Closure[1], *IdB);

        PackageSpecInput NonSequential[] = {
            PackageSpecInput{.PackageName = "a", .DirectDependencyNames = {"c"}},
            PackageSpecInput{.PackageName = "b", .DirectDependencyNames = {"a"}},
            PackageSpecInput{.PackageName = "c", .DirectDependencyNames = {"d"}},
            PackageSpecInput{.PackageName = "d", .DirectDependencyNames = {"b"}},
        };
        for (int Round = 0; Round < 2; ++Round)
        {
            const auto Cycle = WorkspaceModelBuilder::buildGraph(NonSequential);
            ASSERT_FALSE(Cycle.has_value());
            EXPECT_NE(core::formatDiagnosticMessage(Cycle.error()).Message.find("a -> c -> d -> b -> a"), std::string::npos);
            std::swap(NonSequential[1], NonSequential[2]);
        }

        // Package dependency cycle -> INK-W0004.
        const PackageSpecInput CyclicSpecs[] = {
            PackageSpecInput{.PackageName = "pkg_a", .DirectDependencyNames = {"pkg_b"}},
            PackageSpecInput{.PackageName = "pkg_b", .DirectDependencyNames = {"pkg_a"}},
        };
        const auto CyclicRes = WorkspaceModelBuilder::buildGraph(CyclicSpecs);
        ASSERT_FALSE(CyclicRes.has_value());
        ink::test::expectDiagnostic(CyclicRes.error(), core::DiagnosticKind::WorkspacePackageCycle);

        // Missing dependency -> INK-W0005.
        const PackageSpecInput MissingDepSpecs[] = {
            PackageSpecInput{.PackageName = "app", .DirectDependencyNames = {"ghost"}},
        };
        const auto MissingRes = WorkspaceModelBuilder::buildGraph(MissingDepSpecs);
        ASSERT_FALSE(MissingRes.has_value());
        ink::test::expectDiagnostic(MissingRes.error(), core::DiagnosticKind::WorkspaceDependencyResolutionFailed);

        // Duplicate package name -> INK-W0006.
        const PackageSpecInput DupSpecs[] = {
            PackageSpecInput{.PackageName = "dup"},
            PackageSpecInput{.PackageName = "dup"},
        };
        const auto DupRes = WorkspaceModelBuilder::buildGraph(DupSpecs);
        ASSERT_FALSE(DupRes.has_value());
        ink::test::expectDiagnostic(DupRes.error(), core::DiagnosticKind::WorkspaceDuplicatePackageName);

        // Empty package name -> INK-W0002.
        const PackageSpecInput EmptySpecs[] = {
            PackageSpecInput{.PackageName = ""},
        };
        const auto EmptyRes = WorkspaceModelBuilder::buildGraph(EmptySpecs);
        ASSERT_FALSE(EmptyRes.has_value());
        ink::test::expectDiagnostic(EmptyRes.error(), core::DiagnosticKind::WorkspaceManifestParseFailed);
    }
} // namespace ink::toolchain::workspace::test
