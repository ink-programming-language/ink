#include "sema_test_helpers.h"

#include "ink/sema/diagnostics/sema_diag_emitter.h"
#include "ink/sema/query/query_engine.h"

#include <algorithm>

namespace ink::sema::test
{
    // arch-sema-candidate-effects. A hard error stops either candidate order and discards earlier tentative results, retaining signature reads.
    TEST(SemaOverloadDiagnosticTest, StopsOnCandidateHardError)
    {
        for (const bool Hard : {false, true})
        {
            for (const bool Reverse : {false, true})
            {
                SCOPED_TRACE(Hard);
                SCOPED_TRACE(Reverse);
                BuiltinSemaTestHarness Harness;
                const auto Module = Harness.addSourceModule("app", R"ink(
func choose(x: i32) -> i32 { return x; }
#[deprecated("winner")]
func choose(x: bool) -> bool { return x; }
)ink");
                ASSERT_TRUE(Module && Harness.compile().Succeeded) << Harness.dumpDiagnostics();
                auto& Session = *Harness.Session;
                auto& Engine = Session.queryEngine();
                auto& Diags = Session.diagEmitter();
                auto Services = Harness.Driver->passes();
                OverloadResolver Resolver(Session, Services.Ffi);
                const auto Bool = Session.typeTable().builtinBool();
                std::vector<hir::DefId> Candidates;
                for (const auto& Header : Session.declHeadersInModule(*Module))
                {
                    if (core::NamePool::instance().text(Header.Name) == "choose")
                    {
                        Candidates.push_back(Header.Def);
                    }
                }
                ASSERT_EQ(Candidates.size(), 2U);
                if (Reverse)
                {
                    std::ranges::reverse(Candidates);
                }
                const auto Source = Harness.Sources.tryAddSource("call.ink", "choose(true)");
                ASSERT_TRUE(Source);
                const auto Span = core::SourceRange::fromByteOffsets(0U, 12U);
                const frontend::ast::Argument Arg{.Span = Span};
                const CheckedExprResult Value{.Type = Bool, .Payload = static_cast<const hir::HirExpr*>(nullptr)};
                const auto Child = QueryKey::makeProtocol(ProtocolOpKind::HasEq, Bool, *Module);
                ASSERT_EQ(Engine.statusOf(Child), QueryStatus::NotStarted);
                const auto Outer = QueryKey::makeBody({Candidates.front()});
                Engine.invalidateSubgraph(Outer);
                QueryGuard Guard(Engine, Outer, *Source, Span);
                ASSERT_EQ(Guard.enterResult(), QueryEnterResult::Entered);
                unsigned Visits = 0;
                const auto Probe = [&](std::size_t, hir::TypeId Param) -> std::optional<ConversionPlan>
                {
                    ++Visits;
                    if (Param != Bool)
                    {
                        if (Hard)
                        {
                            SfinaeDiagTrap Nested(Diags);
                            Diags.reportError<core::DiagnosticKind::SemaDependencyCycle>(*Source, Span, "nested argument");
                        }
                        else
                        {
                            Diags.reportError<core::DiagnosticKind::SemaTypeMismatch>(*Source, Span, "i32", "bool");
                        }
                        return ConversionPlan{};
                    }
                    Diags.reportWarning<core::DiagnosticKind::SemaWarnUnusedVariable>(*Source, Span, "private");
                    EXPECT_EQ(Services.Checker.queryProtocol(ProtocolOpKind::HasEq, Bool, *Module, {}, *Source, Span), true);
                    return ConversionPlan{ConversionRank::Exact, IdentityConversion{}};
                };
                const auto Plan = Resolver.resolveDirectCall("choose", Candidates, {&Arg, 1U}, {&Value, 1U}, false, *Source, Span, true, nullptr, Probe);
                EXPECT_EQ(Plan.has_value(), !Hard);
                EXPECT_EQ(Guard.finish(Plan ? QueryOutcome::Success : QueryOutcome::Failure), Hard ? QueryStatus::Failed : QueryStatus::Completed);
                EXPECT_EQ(Visits, Hard && !Reverse ? 1U : 2U);
                EXPECT_TRUE(std::ranges::contains(Engine.dependenciesOf(Outer), QueryKey::makeDecl(QueryKind::DeclSignature, Candidates.front()), &QueryEdge::Callee));
                EXPECT_EQ(Engine.statusOf(Child), Hard ? QueryStatus::NotStarted : QueryStatus::Completed);
                EXPECT_EQ(Session.findProtocolCapability(Child).has_value(), !Hard);
                EXPECT_EQ(Harness.countDiagnostic(core::DiagnosticKind::SemaDependencyCycle), Hard ? 1U : 0U);
                EXPECT_EQ(Harness.countDiagnostic(core::DiagnosticKind::SemaWarnUnusedVariable), Hard ? 0U : 1U);
                EXPECT_EQ(Harness.countDiagnostic(core::DiagnosticKind::SemaWarnDeprecatedUse), Hard ? 0U : 1U);
                EXPECT_EQ(Harness.countDiagnostic(core::DiagnosticKind::SemaTypeMismatch), 0U);
                EXPECT_EQ(Harness.countDiagnostic(core::DiagnosticKind::SemaNoMatchingOverload), 0U);
            }
        }
    }

    // References do not distinguish overloads. Only differing explicit parameter labels do, and init hooks cannot overload.
    TEST(SemaOverloadDiagnosticTest, ComparesLabelsAndReferentsForCoexistence)
    {
        struct Case
        {
                const char* Source;
                bool Conflict;
        };
        constexpr Case Cases[] = {
            {"func f(x: i32) -> void {} func f(x: &const i32) -> void {}", true},
            {"func f(x: i32) -> void {} func f(y: i32) -> void {}", false},
            {"func f(x: i32) -> void {} func f(_: i32) -> void {}", true},
            {"func f(x: i32) -> void {} func f(x: i32, y: i32) -> void {}", false},
            {"#[init] func f() -> void {} func f(x: i32) -> void {}", true},
        };
        for (const auto& Entry : Cases)
        {
            SCOPED_TRACE(Entry.Source);
            BuiltinSemaTestHarness Harness;
            ASSERT_TRUE(Harness.addSourceModule("app", Entry.Source));
            ASSERT_TRUE(Harness.ParsedUnits.back().Succeeded) << Harness.dumpDiagnostics();
            EXPECT_EQ(Harness.compile().Succeeded, !Entry.Conflict) << Harness.dumpDiagnostics();
            EXPECT_EQ(Harness.hasDiagnostic(core::DiagnosticKind::SemaDuplicateDeclaration), Entry.Conflict) << Harness.dumpDiagnostics();
        }
    }

    // Direct and indirect calls consume the same failed probe and keep the original operand span.
    TEST(SemaOverloadDiagnosticTest, PreservesVariadicFailureAcrossCallPaths)
    {
        struct InvalidArgument
        {
                const char* Text;
                core::DiagnosticKind Kind;
        };
        constexpr InvalidArgument Cases[] = {
            {"nullptr", core::DiagnosticKind::SemaInvalidCVariadicArg},
            {"10000000000000000000 << n", core::DiagnosticKind::SemaUntypedIntDefaultI64Overflow},
            {"s", core::DiagnosticKind::SemaFfiUnsafeType},
            {"if (b) x else (1 << n)", core::DiagnosticKind::SemaBranchTypeUnifyFailed},
            {"if (b) x else (if (c) nullptr else nullptr)", core::DiagnosticKind::SemaBranchTypeUnifyFailed},
            {"if (b) (if (c) nullptr else nullptr) else x", core::DiagnosticKind::SemaBranchTypeUnifyFailed},
            {"if (b) callable else (if (c) nullptr else nullptr)", core::DiagnosticKind::SemaBranchTypeUnifyFailed},
        };
        for (const auto& Entry : Cases)
        {
            for (const auto* Target : {"take", "fp"})
            {
                BuiltinSemaTestHarness Harness;
                const auto Source = std::string(R"ink(
#[abi("C"), linkImport] func take(x: i32, ...) -> void;
func run(x: i32, n: u8, b: bool, c: bool, s: string, callable: func(i32) -> void, fp: #[abi("C")] func(i32, ...) -> void) -> void {
)ink") + Target + "(x, " + Entry.Text +
                                    "); }";
                SCOPED_TRACE(Source);
                ASSERT_TRUE(Harness.addSourceModule("app", Source));
                ASSERT_TRUE(Harness.ParsedUnits.back().Succeeded) << Harness.dumpDiagnostics();
                EXPECT_FALSE(Harness.compile().Succeeded);
                INK_ASSERT_OK_AND_ASSIGN(const auto* Diag, Harness.findUniqueDiagnostic(Entry.Kind));
                EXPECT_EQ(core::sourceTextInRange(Source, Diag->Span), Entry.Text);
                EXPECT_FALSE(Harness.hasDiagnostic(core::DiagnosticKind::SemaNoMatchingOverload));
                EXPECT_EQ(Harness.hasDiagnostic(core::DiagnosticKind::SemaUntypedIntDefaultI64Overflow), Entry.Kind == core::DiagnosticKind::SemaUntypedIntDefaultI64Overflow);
            }
        }
    }

    // A pointer or a C callback supplies a legal default to an otherwise untyped null-only arm.
    TEST(SemaOverloadDiagnosticTest, AcceptsNullableDefaultsInNestedVariadicArguments)
    {
        BuiltinSemaTestHarness Harness;
        ASSERT_TRUE(Harness.addSourceModule("app", R"ink(
#[abi("C"), linkImport] func take(x: i32, ...) -> void;
func run(x: i32, b: bool, c: bool, p: *i32, callback: #[abi("C")] func(i32) -> void, fp: #[abi("C")] func(i32, ...) -> void) -> void {
    take(x, if (b) p else (if (c) nullptr else nullptr));
    fp(x, if (b) (if (c) nullptr else nullptr) else callback);
}
)ink"));
        EXPECT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
    }

    // A deferred expression is materialized once, then C promotions apply to the remaining arguments.
    TEST(SemaOverloadDiagnosticTest, PreservesVariadicActionsAndPromotions)
    {
        BuiltinSemaTestHarness Harness;
        const auto Module = Harness.addSourceModule("app", R"ink(
#[abi("C"), linkImport] func take(x: i32, ...) -> void;
#[deprecated] func count() -> u8 { return 1; }
public func run(x: i32, n: u8, y: f32) -> void { take(x, 1 << count(), n, y); }
)ink");
        ASSERT_TRUE(Module);
        ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        EXPECT_EQ(Harness.countDiagnostic(core::DiagnosticKind::SemaWarnDeprecatedUse), 1U);
        const auto Def = Harness.findDecl(*Module, "run");
        ASSERT_TRUE(Def);
        const auto* Body = Harness.Session->findLoweredBody(BodyLookupKey{*Def});
        ASSERT_NE(Body, nullptr);
        ASSERT_EQ(Body->RootBlock->Statements.size(), 1U);
        const auto* Statement = hir::dynCast<hir::HirExprStmt>(Body->RootBlock->Statements.front());
        ASSERT_NE(Statement, nullptr);
        const auto* Call = hir::dynCast<hir::HirCallExpr>(Statement->Expr);
        ASSERT_NE(Call, nullptr);
        ASSERT_EQ(Call->OrderedEvalArgs.size(), 4U);
        auto& Types = Harness.Session->typeTable();
        EXPECT_EQ(Call->OrderedEvalArgs[1]->type(), Types.builtinInt(64U, hir::Signedness::Signed));
        EXPECT_EQ(Call->OrderedEvalArgs[2]->type(), Types.builtinInt(32U, hir::Signedness::Signed));
        EXPECT_EQ(Call->OrderedEvalArgs[3]->type(), Types.builtinFloat(64U));
    }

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
            INK_ASSERT_OK_AND_ASSIGN(const auto* Diag, Harness.findUniqueDiagnostic(core::DiagnosticKind::SemaNoMatchingOverload));
            EXPECT_EQ(core::sourceTextInRange(Source, Diag->Span), Entry.Span);
            EXPECT_TRUE(core::formatDiagnosticMessage(*Diag).Message.contains(Entry.Reason)) << Harness.dumpDiagnostics();
        }
    }

    // Once a fixed argument fails, a later invalid variadic literal must not replace the original failure.
    TEST(SemaOverloadDiagnosticTest, StopsAtFirstRejectedFixedArgument)
    {
        BuiltinSemaTestHarness Harness;
        const std::string Source = R"ink(#[abi("C"), linkImport] func take(x: i32, ...) -> void; func run() -> void { take(true, 42); })ink";
        ASSERT_TRUE(Harness.addSourceModule("app", Source));
        ASSERT_TRUE(Harness.ParsedUnits.back().Succeeded) << Harness.dumpDiagnostics();
        EXPECT_FALSE(Harness.compile().Succeeded);
        EXPECT_FALSE(Harness.hasDiagnostic(core::DiagnosticKind::SemaInvalidCVariadicArg));
        EXPECT_FALSE(Harness.hasDiagnostic(core::DiagnosticKind::SemaTypeMismatch));
        INK_ASSERT_OK_AND_ASSIGN(const auto* Diag, Harness.findUniqueDiagnostic(core::DiagnosticKind::SemaNoMatchingOverload));
        EXPECT_EQ(core::sourceTextInRange(Source, Diag->Span), "true");
        EXPECT_TRUE(core::formatDiagnosticMessage(*Diag).Message.contains("argument 1")) << Harness.dumpDiagnostics();
    }

    // The selected diagnostic belongs to the first invalid variadic operand, including a null-only conditional.
    TEST(SemaOverloadDiagnosticTest, RetainsSpecificVariadicDiagnostics)
    {
        for (const auto* Bad : {"42", "nullptr", "if (b) nullptr else nullptr"})
        {
            SCOPED_TRACE(Bad);
            BuiltinSemaTestHarness Harness;
            const auto Source = std::string(R"ink(#[abi("C"), linkImport] func take(x: i32, ...) -> void; func run(b: bool, x: i32) -> void { take(x, x, )ink") + Bad + ", 123); }";
            ASSERT_TRUE(Harness.addSourceModule("app", Source));
            ASSERT_TRUE(Harness.ParsedUnits.back().Succeeded) << Harness.dumpDiagnostics();
            EXPECT_FALSE(Harness.compile().Succeeded);
            EXPECT_FALSE(Harness.hasDiagnostic(core::DiagnosticKind::SemaNoMatchingOverload));
            INK_ASSERT_OK_AND_ASSIGN(const auto* Diag, Harness.findUniqueDiagnostic(core::DiagnosticKind::SemaInvalidCVariadicArg));
            EXPECT_EQ(core::sourceTextInRange(Source, Diag->Span), Bad);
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
        EXPECT_FALSE(Harness.hasDiagnostic(core::DiagnosticKind::SemaTypeMismatch));
        INK_ASSERT_OK_AND_ASSIGN(const auto* Diag, Harness.findUniqueDiagnostic(core::DiagnosticKind::SemaNoMatchingOverload));
        const auto Formatted = core::formatDiagnosticMessage(*Diag);
        ASSERT_EQ(Formatted.Notes.size(), 2U);
        ASSERT_EQ(Diag->Related.size(), Formatted.Notes.size());
        EXPECT_EQ(core::sourceTextInRange(Source, Diag->Span), "f(x = false)");
        for (std::size_t I = 0; I < Diag->Related.size(); ++I)
        {
            EXPECT_EQ(Diag->Related[I].Kind, core::DiagnosticRelatedKind::ConflictCandidate);
            const auto Decl = core::sourceTextInRange(Source, Diag->Related[I].Span);
            const auto* Expected = Decl.contains("x: i32") ? "type mismatch" : "unknown named argument 'x'";
            EXPECT_TRUE(Formatted.Notes[I].Message.contains(Expected)) << Formatted.Notes[I].Message;
        }
    }

    // An FFI-unsafe variadic probe must stay silent if another candidate can consume the same argument.
    TEST(SemaOverloadDiagnosticTest, DoesNotPublishRejectedCandidateErrors)
    {
        BuiltinSemaTestHarness Harness;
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
        expectSourceDiagnostic(R"ink(
#[abi("C"), linkImport] func take(x: i32, ...) -> void;
func run(b: bool, x: i32) -> void { take(x, if (b) 10000000000000000000 else 1); }
)ink",
                               core::DiagnosticKind::SemaUntypedIntDefaultI64Overflow);

        BuiltinSemaTestHarness WithTypedOverload;
        ASSERT_TRUE(WithTypedOverload.addSourceModule("app", R"ink(
#[abi("C"), linkImport] func take(x: i32, ...) -> void;
func take(x: i32, y: u64) -> void {}
func run(b: bool, x: i32) -> void { take(x, if (b) 10000000000000000000 else 1); }
)ink"));
        EXPECT_TRUE(WithTypedOverload.compile().Succeeded) << WithTypedOverload.dumpDiagnostics();
        EXPECT_FALSE(WithTypedOverload.hasDiagnostic(core::DiagnosticKind::SemaUntypedIntDefaultI64Overflow));
    }
} // namespace ink::sema::test
