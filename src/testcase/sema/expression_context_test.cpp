#include "builtin_fixture.h"
#include "sema_test_helpers.h"

#include "ink/hir/hir_stmt.h"

namespace ink::sema::test
{
    // A runtime operand or condition cannot survive a request for compile-time evaluation.
    TEST(ExpressionContextTest, RejectsRuntimeDependencies)
    {
        for (const auto* Source : {"public func f(a: i32) -> i32 { return comptime(a + 1); }", "public func f(b: bool) -> i32 { return comptime if (b) 1 else 2; }"})
        {
            SemaTestHarness Harness;
            const auto Mod = Harness.addSourceModule("app", Source);
            ASSERT_TRUE(Mod.has_value());
            EXPECT_FALSE(Harness.compile().Succeeded);
            EXPECT_EQ(Harness.countDiagnostic(core::DiagnosticKind::SemaComptimeForbiddenOperation), 1U) << Harness.dumpDiagnostics();
            const auto Def = Harness.findDecl(*Mod, "f");
            ASSERT_TRUE(Def.has_value());
            EXPECT_EQ(Harness.Session->findLoweredBody(BodyLookupKey{*Def}), nullptr);
        }
    }

    // Dead arms are never resolved, and an exact intermediate may exceed the default integer width.
    TEST(ExpressionContextTest, EvaluatesOnlySelectedCompileTimeArm)
    {
        SemaTestHarness Harness;
        const auto Mod = Harness.addSourceModule("app", R"ink(
public func f() -> i32 { return comptime if (false) missing elif (true) 42 else unknown; }
public func folded() -> i32 { return comptime(if (true) 1 else 2); }
public func wide() -> i32 { return comptime(1 << 100) >> 100; }
public func selected(x: i32) -> i32 { return comptime if (true) x else missing; }
)ink");
        ASSERT_TRUE(Mod.has_value());
        ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        const auto Def = Harness.findDecl(*Mod, "f");
        ASSERT_TRUE(Def.has_value());
        const auto* Body = Harness.Session->findLoweredBody(BodyLookupKey{*Def});
        ASSERT_NE(Body, nullptr);
        ASSERT_EQ(Body->RootBlock->Statements.size(), 1U);
        ASSERT_EQ(Body->RootBlock->Statements.front()->kind(), hir::HirStmtKind::Return);
        const auto* Ret = static_cast<const hir::HirReturnStmt*>(Body->RootBlock->Statements.front());
        ASSERT_NE(Ret->Value, nullptr);
        EXPECT_EQ(Ret->Value->kind(), hir::HirExprKind::ConstVal);
    }

    // Both call paths can target i32, but a matching independent i64 result wins over retyping.
    TEST(ExpressionContextTest, MatchesConditionalsWithoutReevaluatingTheCondition)
    {
        SemaTestHarness Harness;
        bindTestBuiltins(*Harness.Session);
        const auto Mod = Harness.addSourceModule("app", R"ink(
#[std.builtin.deprecated] func condition() -> bool { return true; }
func narrow(x: i32) -> i32 { return x; }
func choose(x: i32) -> i32 { return x; }
func choose(x: i64) -> i64 { return x; }
public func direct(b: bool) -> i32 { return narrow((if (b) 1 elif (!b) 2 else 3)); }
public func nested(b: bool, x: i32) -> i32 { return narrow(if (b) x elif (!b) 2 else 3); }
public func indirect(b: bool, p: func_ptr(i32) -> i32) -> i32 { return p(if (b) 1 else 2); }
public func best() -> i64 { return choose(if (condition()) 1 else 2); }
)ink");
        ASSERT_TRUE(Mod.has_value());
        ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        EXPECT_EQ(Harness.countDiagnostic(core::DiagnosticKind::SemaWarnDeprecatedUse), 1U);
        for (const auto* Name : {"direct", "nested", "indirect", "best"})
        {
            const auto Def = Harness.findDecl(*Mod, Name);
            ASSERT_TRUE(Def.has_value());
            const auto* Body = Harness.Session->findLoweredBody(BodyLookupKey{*Def});
            ASSERT_NE(Body, nullptr);
            ASSERT_EQ(Body->RootBlock->Statements.size(), 1U);
            ASSERT_EQ(Body->RootBlock->Statements.front()->kind(), hir::HirStmtKind::Return);
            const auto* Ret = static_cast<const hir::HirReturnStmt*>(Body->RootBlock->Statements.front());
            ASSERT_NE(Ret->Value, nullptr);
            ASSERT_EQ(Ret->Value->kind(), hir::HirExprKind::Call);
            const auto* Call = static_cast<const hir::HirCallExpr*>(Ret->Value);
            ASSERT_EQ(Call->OrderedEvalArgs.size(), 1U);
            const auto* Arg = Call->OrderedEvalArgs.front();
            ASSERT_EQ(Arg->kind(), hir::HirExprKind::Conditional);
            EXPECT_EQ(Arg->type(), Harness.Session->typeTable().builtinInt(std::string_view(Name) == "best" ? 64U : 32U, hir::Signedness::Signed));
        }
    }

    // Equal retyping ranks remain ambiguous, and a hard error in an arm is reported once.
    TEST(ExpressionContextTest, PreservesAmbiguityAndOperandErrors)
    {
        SemaTestHarness Ambiguous;
        ASSERT_TRUE(Ambiguous.addSourceModule("app", "func f(x: i32) -> void {} func f(x: u32) -> void {} func g(b: bool) -> void { f(if (b) 1 else 2); }"));
        EXPECT_FALSE(Ambiguous.compile().Succeeded);
        EXPECT_EQ(Ambiguous.countDiagnostic(core::DiagnosticKind::SemaAmbiguousOverload), 1U) << Ambiguous.dumpDiagnostics();

        SemaTestHarness Invalid;
        ASSERT_TRUE(Invalid.addSourceModule("app", "func f(x: i32) -> void {} func f(x: i64) -> void {} func g(b: bool) -> void { f(if (b) unknown else 2); }"));
        EXPECT_FALSE(Invalid.compile().Succeeded);
        EXPECT_EQ(Invalid.countDiagnostic(core::DiagnosticKind::SemaUndefinedSymbol), 1U) << Invalid.dumpDiagnostics();
        EXPECT_EQ(Invalid.countDiagnostic(core::DiagnosticKind::SemaNoMatchingOverload), 0U);
    }

    // Binding a value fixes its type and every branch must fit the candidate parameter.
    TEST(ExpressionContextTest, RejectsBoundIntegersAndOutOfRangeArms)
    {
        for (const auto* Body : {"const x = if (b) 1 else 2; return narrow(x);", "return narrow(if (b) 1 else 2147483648);"})
        {
            SemaTestHarness Harness;
            const auto Mod = Harness.addSourceModule("app", std::string("func narrow(x: i32) -> i32 { return x; } func f(b: bool) -> i32 { ") + Body + " }");
            ASSERT_TRUE(Mod.has_value());
            EXPECT_FALSE(Harness.compile().Succeeded);
            EXPECT_EQ(Harness.countDiagnostic(core::DiagnosticKind::SemaNoMatchingOverload), 1U) << Harness.dumpDiagnostics();
        }
    }
} // namespace ink::sema::test
