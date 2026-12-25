#include "builtin_fixture.h"
#include "sema_test_helpers.h"

namespace ink::sema::test
{
    // A single rejected signature identifies the first bad label or extra actual, and missing arguments point to the call.
    TEST(SemaOverloadDiagnosticTest, PreservesBindingReasonsAndSpans)
    {
        struct Case
        {
                const char* Call;
                const char* Span;
                const char* Reason;
        };
        constexpr Case Cases[] = {
            {"take(other = 1)", "other", "unknown named argument 'other'"},
            {"take(1, x = 2)", "x", "duplicate argument for parameter 'x'"},
            {"take(1, 23)", "23", "too many arguments"},
            {"take()", "take()", "missing required argument 'x'"},
        };
        for (const auto& Entry : Cases)
        {
            SCOPED_TRACE(Entry.Call);
            SemaTestHarness Harness;
            const auto Source = std::string("func take(x: i32) -> void {} func run() -> void { ") + Entry.Call + "; }";
            ASSERT_TRUE(Harness.addSourceModule("app", Source));
            ASSERT_TRUE(Harness.ParsedUnits.back().Succeeded) << Harness.dumpDiagnostics();
            EXPECT_FALSE(Harness.compile().Succeeded);
            EXPECT_EQ(Harness.countDiagnostic(core::DiagnosticKind::SemaNoMatchingOverload), 1U) << Harness.dumpDiagnostics();
            for (const auto& Diag : Harness.Collector.diagnostics())
            {
                if (Diag.Kind == core::DiagnosticKind::SemaNoMatchingOverload)
                {
                    EXPECT_EQ(core::sourceTextInRange(Source, Diag.Span), Entry.Span);
                    EXPECT_NE(core::formatDiagnosticMessage(Diag).Message.find(Entry.Reason), std::string::npos) << Harness.dumpDiagnostics();
                }
            }
        }
    }

    // Once a fixed argument fails, a later invalid variadic literal must not replace the original failure.
    TEST(SemaOverloadDiagnosticTest, StopsAtFirstRejectedFixedArgument)
    {
        SemaTestHarness Harness;
        bindTestBuiltins(*Harness.Session);
        const std::string Source = R"ink(#[abi("C"), linkImport] func take(x: i32, ...) -> void; func run() -> void { take(true, 42); })ink";
        ASSERT_TRUE(Harness.addSourceModule("app", Source));
        ASSERT_TRUE(Harness.ParsedUnits.back().Succeeded) << Harness.dumpDiagnostics();
        EXPECT_FALSE(Harness.compile().Succeeded);
        EXPECT_EQ(Harness.countDiagnostic(core::DiagnosticKind::SemaNoMatchingOverload), 1U) << Harness.dumpDiagnostics();
        EXPECT_FALSE(Harness.hasDiagnostic(core::DiagnosticKind::SemaInvalidCVariadicArg));
        EXPECT_FALSE(Harness.hasDiagnostic(core::DiagnosticKind::SemaTypeMismatch));
        for (const auto& Diag : Harness.Collector.diagnostics())
        {
            if (Diag.Kind == core::DiagnosticKind::SemaNoMatchingOverload)
            {
                EXPECT_EQ(core::sourceTextInRange(Source, Diag.Span), "true");
                EXPECT_NE(core::formatDiagnosticMessage(Diag).Message.find("argument 1"), std::string::npos);
            }
        }
    }

    // The selected diagnostic belongs to the first invalid variadic operand, including a null-only conditional.
    TEST(SemaOverloadDiagnosticTest, RetainsSpecificVariadicDiagnostics)
    {
        for (const auto* Bad : {"42", "nullptr", "if (b) nullptr else nullptr"})
        {
            SCOPED_TRACE(Bad);
            SemaTestHarness Harness;
            bindTestBuiltins(*Harness.Session);
            const auto Source = std::string(R"ink(#[abi("C"), linkImport] func take(x: i32, ...) -> void; func run(b: bool, x: i32) -> void { take(x, x, )ink") + Bad + ", 123); }";
            ASSERT_TRUE(Harness.addSourceModule("app", Source));
            ASSERT_TRUE(Harness.ParsedUnits.back().Succeeded) << Harness.dumpDiagnostics();
            EXPECT_FALSE(Harness.compile().Succeeded);
            EXPECT_EQ(Harness.countDiagnostic(core::DiagnosticKind::SemaInvalidCVariadicArg), 1U) << Harness.dumpDiagnostics();
            EXPECT_FALSE(Harness.hasDiagnostic(core::DiagnosticKind::SemaNoMatchingOverload));
            for (const auto& Diag : Harness.Collector.diagnostics())
            {
                if (Diag.Kind == core::DiagnosticKind::SemaInvalidCVariadicArg)
                {
                    EXPECT_EQ(core::sourceTextInRange(Source, Diag.Span), Bad);
                }
            }
        }
    }

    // Failed candidates retain independent binding or conversion reasons attached to the correct declarations.
    TEST(SemaOverloadDiagnosticTest, ExplainsEachRejectedCandidate)
    {
        SemaTestHarness Harness;
        const std::string Source = "func f(x: i32) -> void {} func f(y: bool) -> void {} func run() -> void { f(x = false); }";
        ASSERT_TRUE(Harness.addSourceModule("app", Source));
        ASSERT_TRUE(Harness.ParsedUnits.back().Succeeded) << Harness.dumpDiagnostics();
        EXPECT_FALSE(Harness.compile().Succeeded);
        EXPECT_EQ(Harness.countDiagnostic(core::DiagnosticKind::SemaNoMatchingOverload), 1U) << Harness.dumpDiagnostics();
        EXPECT_FALSE(Harness.hasDiagnostic(core::DiagnosticKind::SemaTypeMismatch));
        for (const auto& Diag : Harness.Collector.diagnostics())
        {
            if (Diag.Kind == core::DiagnosticKind::SemaNoMatchingOverload)
            {
                const auto Formatted = core::formatDiagnosticMessage(Diag);
                ASSERT_EQ(Formatted.Notes.size(), 2U);
                EXPECT_EQ(core::sourceTextInRange(Source, Diag.Span), "f(x = false)");
                for (std::size_t I = 0; I < Diag.Related.size(); ++I)
                {
                    EXPECT_EQ(Diag.Related[I].Kind, core::DiagnosticRelatedKind::ConflictCandidate);
                    const auto Decl = core::sourceTextInRange(Source, Diag.Related[I].Span);
                    const auto* Expected = Decl.find("x: i32") != std::string_view::npos ? "type mismatch" : "unknown named argument 'x'";
                    EXPECT_NE(Formatted.Notes[I].Message.find(Expected), std::string::npos) << Formatted.Notes[I].Message;
                }
            }
        }
    }

    // An FFI-unsafe variadic probe must stay silent if another candidate can consume the same argument.
    TEST(SemaOverloadDiagnosticTest, DoesNotPublishRejectedCandidateErrors)
    {
        SemaTestHarness Harness;
        bindTestBuiltins(*Harness.Session);
        ASSERT_TRUE(Harness.addSourceModule("app", R"ink(
#[abi("C"), linkImport] func take(x: i32, ...) -> void;
func take(x: i32, y: string) -> void {}
func run(x: i32, y: string) -> void { take(x, y); }
)ink"));
        ASSERT_TRUE(Harness.ParsedUnits.back().Succeeded) << Harness.dumpDiagnostics();
        EXPECT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        EXPECT_FALSE(Harness.hasDiagnostic(core::DiagnosticKind::SemaFfiUnsafeType));
    }

    // A deferred variadic conditional overflowing i64 reports INK-S0706 alone and is eliminated cleanly when an exact typed overload exists.
    TEST(SemaOverloadDiagnosticTest, EliminatesVariadicCandidateOnDeferredDefaultIntOverflow)
    {
        SemaTestHarness SoleVariadic;
        bindTestBuiltins(*SoleVariadic.Session);
        ASSERT_TRUE(SoleVariadic.addSourceModule("app", R"ink(
#[abi("C"), linkImport] func take(x: i32, ...) -> void;
func run(b: bool, x: i32) -> void { take(x, if (b) 10000000000000000000 else 1); }
)ink"));
        EXPECT_FALSE(SoleVariadic.compile().Succeeded);
        EXPECT_TRUE(SoleVariadic.hasDiagnostic(core::DiagnosticKind::SemaUntypedIntDefaultI64Overflow)) << SoleVariadic.dumpDiagnostics();

        SemaTestHarness WithTypedOverload;
        bindTestBuiltins(*WithTypedOverload.Session);
        ASSERT_TRUE(WithTypedOverload.addSourceModule("app", R"ink(
#[abi("C"), linkImport] func take(x: i32, ...) -> void;
func take(x: i32, y: u64) -> void {}
func run(b: bool, x: i32) -> void { take(x, if (b) 10000000000000000000 else 1); }
)ink"));
        EXPECT_TRUE(WithTypedOverload.compile().Succeeded) << WithTypedOverload.dumpDiagnostics();
        EXPECT_FALSE(WithTypedOverload.hasDiagnostic(core::DiagnosticKind::SemaUntypedIntDefaultI64Overflow));
    }
} // namespace ink::sema::test
