#include "builtin_fixture.h"
#include "sema_test_helpers.h"

#include <string>

namespace ink::sema::test
{
    // Test-only declarations are excluded before body checking under either attribute spelling.
    TEST(TypeResolutionTest, RecognizesQualifiedAndShortBuiltinAttributes)
    {
        SemaTestHarness Harness;
        bindTestBuiltins(*Harness.Session);
        ASSERT_TRUE(Harness.addSourceModule("app", R"ink(
#[test] func hidden() -> i32 { return unknown; }
#[std.builtin.test] func alsoHidden() -> i32 { return missing; }
public func visible() -> std.builtin.i32 { return 1; }
)ink"));
        EXPECT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
    }

    // Every unsupported suffix must be reported at the bracketed expression, even on an otherwise valid type path.
    TEST(TypeResolutionTest, RejectsUnconsumedTypeSuffixes)
    {
        constexpr const char* Cases[] = {
            "func f(x: i32[Missing]) -> void {}",
            "func f(x: std.builtin.i32[Missing]) -> void {}",
            "func f(x: std[Missing].builtin.i32) -> void {}",
            "func f(x: std.builtin[Missing].i32) -> void {}",
            "using Int = i32; func f(x: Int[Missing]) -> void {}",
            "func f(x: slice[i32][Missing]) -> void {}",
            "using Bad = std.builtin.i32[Missing];",
            "func f(x: i32) -> i32 { return cast[std.builtin.i32[Missing]](x); }",
        };
        for (const auto* Source : Cases)
        {
            SCOPED_TRACE(Source);
            SemaTestHarness Harness;
            bindTestBuiltins(*Harness.Session);
            ASSERT_TRUE(Harness.addSourceModule("app", Source));
            ASSERT_TRUE(Harness.ParsedUnits.back().Succeeded) << Harness.dumpDiagnostics();
            const auto Output = Harness.compile();
            EXPECT_FALSE(Output.Succeeded);
            EXPECT_TRUE(Output.HirModules.empty());
            EXPECT_EQ(Harness.countDiagnostic(core::DiagnosticKind::SemaUnsupportedSyntax), 1U) << Harness.dumpDiagnostics();
            EXPECT_FALSE(Harness.hasDiagnostic(core::DiagnosticKind::SemaUndefinedSymbol));
            for (const auto& Diag : Harness.Collector.diagnostics())
            {
                if (Diag.Kind == core::DiagnosticKind::SemaUnsupportedSyntax)
                {
                    EXPECT_EQ(core::sourceTextInRange(Source, Diag.Span), "[Missing]");
                }
            }
        }
    }

    // A qualified alias consumes exactly the last path component, never a prefix before a trailing member.
    TEST(TypeResolutionTest, RejectsTrailingMemberAfterImportedAlias)
    {
        SemaTestHarness Harness;
        ASSERT_TRUE(Harness.addSourceModule("app.lib", "public using Int = i32;"));
        ASSERT_TRUE(Harness.ParsedUnits.back().Succeeded) << Harness.dumpDiagnostics();
        ASSERT_TRUE(Harness.addSourceModule("app.main", "import app.lib; func f(x: app.lib.Int.Missing) -> void {}"));
        ASSERT_TRUE(Harness.ParsedUnits.back().Succeeded) << Harness.dumpDiagnostics();
        EXPECT_FALSE(Harness.compile().Succeeded);
        EXPECT_TRUE(Harness.hasDiagnostic(core::DiagnosticKind::SemaUndefinedSymbol)) << Harness.dumpDiagnostics();
    }

    // A previous declaration's error cannot suppress independent alias errors or duplicate a failing lookup.
    TEST(TypeResolutionTest, AliasDiagnosticsAreLocalToEachExpansion)
    {
        SemaTestHarness Harness;
        ASSERT_TRUE(Harness.addSourceModule("app", "using A = 1; using B = 2; using C = Missing;"));
        ASSERT_TRUE(Harness.ParsedUnits.back().Succeeded) << Harness.dumpDiagnostics();
        EXPECT_FALSE(Harness.compile().Succeeded);
        EXPECT_EQ(Harness.countDiagnostic(core::DiagnosticKind::SemaTypeAliasNotAType), 2U) << Harness.dumpDiagnostics();
        EXPECT_EQ(Harness.countDiagnostic(core::DiagnosticKind::SemaUndefinedSymbol), 1U) << Harness.dumpDiagnostics();
    }

    // Looking up a failed alias through another alias must not report the dependent aliases as non-types.
    TEST(TypeResolutionTest, CachedAliasFailuresDoNotCascade)
    {
        SemaTestHarness Harness;
        ASSERT_TRUE(Harness.addSourceModule("app", "using Bad = 1; using Direct = Bad; using Indirect = *Bad;"));
        ASSERT_TRUE(Harness.ParsedUnits.back().Succeeded) << Harness.dumpDiagnostics();
        EXPECT_FALSE(Harness.compile().Succeeded);
        EXPECT_EQ(Harness.countDiagnostic(core::DiagnosticKind::SemaTypeAliasNotAType), 1U) << Harness.dumpDiagnostics();
        EXPECT_FALSE(Harness.hasDiagnostic(core::DiagnosticKind::SemaUndefinedSymbol));
    }

    // Qualified names and nested type expressions share resolution in aliases, parameters and cast arguments.
    TEST(TypeResolutionTest, ResolvesQualifiedTypesInsideAliasesSlicesAndCasts)
    {
        SemaTestHarness Harness;
        bindTestBuiltins(*Harness.Session);
        ASSERT_TRUE(Harness.addSourceModule("app", R"ink(
using Num = std.builtin.i32;
using Ptr = *const std.builtin.i32;
using Buffer = slice[Ptr];
func take(xs: std.builtin.mut_slice[slice[Num]]) -> void {}
func widen(x: Num) -> i64 { return cast[std.builtin.i64](x); }
)ink"));
        ASSERT_TRUE(Harness.ParsedUnits.back().Succeeded) << Harness.dumpDiagnostics();
        EXPECT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
    }
} // namespace ink::sema::test
