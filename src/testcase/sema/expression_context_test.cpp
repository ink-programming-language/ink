#include "sema_test_helpers.h"

#include "ink/hir/hir_stmt.h"

namespace ink::sema::test
{
    // The matching function need not be the first declaration, and parameter names and defaults are not part of its signature.
    TEST(ExpressionContextTest, SelectsOverloadedFunctionFromTheTargetSignature)
    {
        BuiltinSemaTestHarness Harness;
        const auto Module = Harness.addSourceModule("app", R"ink(
func choose(b: bool) -> bool { return b; }
func choose(value: i32 = 1) -> i32 { return value; }
public const callback: func_ptr(i32) -> i32 = choose;
public func selected() -> func_ptr(i32) -> i32 { return (choose); }
public func erased() -> func(i32) -> i32 { return choose; }
public func convert() -> func_ptr(i32) -> i32 { return cast[func_ptr(i32) -> i32](choose); }
public func use(b: bool) -> i32 {
    var p: func_ptr(i32) -> i32 = nullptr;
    p = choose;
    const q: func_ptr(i32) -> i32 = if (b) choose else p;
    return q(4) + choose(1);
}
)ink");
        ASSERT_TRUE(Module);
        ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        const auto Def = Harness.findDecl(*Module, "selected");
        ASSERT_TRUE(Def);
        const auto* Body = Harness.Session->findLoweredBody(BodyLookupKey{*Def});
        ASSERT_NE(Body, nullptr);
        ASSERT_EQ(Body->RootBlock->Statements.size(), 1U);
        const auto* Return = hir::dynCast<hir::HirReturnStmt>(Body->RootBlock->Statements.front());
        ASSERT_NE(Return, nullptr);
        const auto* Ref = hir::dynCast<hir::HirFuncRefExpr>(Return->Value);
        ASSERT_NE(Ref, nullptr);
        const auto* Function = Harness.Session->findFunctionDetail(Ref->FuncDef);
        ASSERT_NE(Function, nullptr);
        const auto I32 = Harness.Session->typeTable().builtinInt(32U, hir::Signedness::Signed);
        ASSERT_EQ(Function->Signature.Params.size(), 1U);
        EXPECT_EQ(Function->Signature.Params.front().Type, I32);
        EXPECT_EQ(Function->Signature.CanonicalSig.ReturnType, I32);
        EXPECT_EQ(Ref->type(), Harness.Session->findFunctionDetail(*Def)->Signature.CanonicalSig.ReturnType);
    }

    // A rejected call candidate must not commit its choice of callback or its diagnostics.
    TEST(ExpressionContextTest, ResolvesCallbackArgumentsSeparatelyForEachCandidate)
    {
        SemaTestHarness Harness;
        ASSERT_TRUE(Harness.addSourceModule("app", R"ink(
func g(x: bool) -> bool { return x; }
func g(x: i32) -> i32 { return x; }
func consume(cb: func_ptr(i64) -> i64) -> i64 { return cb(1); }
func consume(cb: func_ptr(i32) -> i32) -> i32 { return cb(2); }
public func direct(c: bool) -> i32 { return consume(g) + consume(if (c) g else g); }
public func indirect(apply: func_ptr(func_ptr(i32) -> i32) -> i32) -> i32 { return apply(g); }
)ink"));
        ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        EXPECT_EQ(Harness.countDiagnostic(core::DiagnosticKind::SemaNoMatchingOverload), 0U);

        SemaTestHarness Ambiguous;
        ASSERT_TRUE(Ambiguous.addSourceModule("app", R"ink(
func g(x: bool) -> bool { return x; }
func g(x: i32) -> i32 { return x; }
func consume(cb: func_ptr(bool) -> bool) -> void {}
func consume(cb: func_ptr(i32) -> i32) -> void {}
public func run() -> void { consume(g); }
)ink"));
        EXPECT_FALSE(Ambiguous.compile().Succeeded);
        EXPECT_EQ(Ambiguous.countDiagnostic(core::DiagnosticKind::SemaAmbiguousOverload), 1U) << Ambiguous.dumpDiagnostics();
    }

    // No expected signature, wrong return type, reference qualifier, arity and ABI each reject an otherwise visible set.
    TEST(ExpressionContextTest, RejectsUnresolvedOrIncompatibleFunctionValuesAtTheName)
    {
        for (const auto* Type : {"", ": func_ptr(i32) -> bool", ": func_ptr(&i32) -> i32", ": func_ptr() -> i32", R"ink(: #[abi("C")] func(i32) -> i32)ink"})
        {
            SCOPED_TRACE(Type);
            BuiltinSemaTestHarness Harness;
            const std::string Source = std::string("func g(x: bool) -> bool { return x; } func g(x: i32) -> i32 { return x; } public func f() -> void { const p") + Type + " = g; }";
            ASSERT_TRUE(Harness.addSourceModule("app", Source));
            EXPECT_FALSE(Harness.compile().Succeeded);
            const auto Kind = *Type == '\0' ? core::DiagnosticKind::SemaAmbiguousOverload : core::DiagnosticKind::SemaNoMatchingOverload;
            INK_ASSERT_OK_AND_ASSIGN(const auto* Error, Harness.findUniqueDiagnostic(Kind));
            EXPECT_EQ(core::sourceTextInRange(Source, Error->Span), "g");
        }
    }

    // Either side of equality may supply the single-slot type. A stored two-slot value cannot turn back into a function pointer.
    TEST(ExpressionContextTest, ComparesFunctionNamesAndPointersSymmetrically)
    {
        SemaTestHarness Harness;
        ASSERT_TRUE(Harness.addSourceModule("app", R"ink(
func g(x: i32) -> i32 { return x; }
func h(x: bool) -> bool { return x; }
func h(x: i32) -> i32 { return x; }
public func f(p: func_ptr(i32) -> i32) -> bool {
    const q: func_ptr(i32) -> i32 = g;
    return p == g || g != p || h == p || p != h || p == q || p == nullptr || nullptr != q;
}
)ink"));
        ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();

        for (const auto* Expr : {"p == g", "g != p", "p == stored", "stored != p", "p < p"})
        {
            SCOPED_TRACE(Expr);
            SemaTestHarness Invalid;
            const std::string Source = std::string("func g(x: bool) -> bool { return x; } public func f(p: func_ptr(i32) -> i32, stored: func(i32) -> i32) -> bool { return ") + Expr + "; }";
            ASSERT_TRUE(Invalid.addSourceModule("app", Source));
            EXPECT_FALSE(Invalid.compile().Succeeded);
            const auto Kind = std::string_view(Expr) == "p < p" ? core::DiagnosticKind::SemaInvalidUnaryOrBinaryOp : core::DiagnosticKind::SemaTypeMismatch;
            EXPECT_EQ(Invalid.countDiagnostic(Kind), 1U) << Invalid.dumpDiagnostics();
        }
    }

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
        BuiltinSemaTestHarness Harness;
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

    // The selected parameter fixes a shift width or a null-only branch without probing the right operand twice.
    TEST(ExpressionContextTest, SuppliesShiftAndPointerContextsForBothCallPaths)
    {
        BuiltinSemaTestHarness Harness;
        ASSERT_TRUE(Harness.addSourceModule("app", R"ink(
#[std.builtin.deprecated] func count() -> u8 { return 3; }
func take(x: u32) -> u32 { return x; }
func ptr(x: *i32) -> *i32 { return x; }
func choose(x: u32) -> u32 { return x; }
func choose(x: i64) -> i64 { return x; }
public func direct(n: u8) -> u32 { return take(1 << n); }
public func nested(n: u8, b: bool) -> u32 { return take(if (b) 1 << n else 0); }
public func best() -> i64 { return choose(1 << count()); }
public func indirect(n: u8, p: func_ptr(u32) -> u32) -> u32 { return p(4 >> n); }
public func nulls(b: bool) -> *i32 { return ptr(if (b) nullptr else nullptr); }
public func indirectNulls(b: bool, p: func_ptr(*i32) -> *i32) -> *i32 { return p(if (b) nullptr elif (!b) nullptr else nullptr); }
)ink"));
        EXPECT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        EXPECT_EQ(Harness.countDiagnostic(core::DiagnosticKind::SemaWarnDeprecatedUse), 1U);
    }

    // A fixed arm and a provisional shift width are combined only after probing the candidate's target type.
    TEST(ExpressionContextTest, DefersShiftWidthInMixedConditionalArms)
    {
        BuiltinSemaTestHarness Harness;
        ASSERT_TRUE(Harness.addSourceModule("app", R"ink(
#[deprecated] func count() -> u8 { return 2; }
func take(x: i32) -> i32 { return x; }
func pick(x: i32) -> i32 { return x; }
func pick(x: i64) -> i64 { return x; }
public func direct(c: bool, x: i32, n: u8) -> i32 { return if (c) x else (1 << n); }
public func named(c: bool, x: i32, n: u8) -> i32 { return take(x = if (c) x else (1 << n)); }
public func overloaded(c: bool, x: i32) -> i32 { return pick(if (c) (1 << count()) else x); }
public func via(c: bool, x: i32, n: u8, fp: func_ptr(i32) -> i32) -> i32 { return fp(if (c) x else (1 << n)); }
public func nested(c: bool, d: bool, x: i32, n: u8) -> i32 { return take(if (c) (if (d) x else (1 << n)) else (2 << n)); }
)ink"));
        EXPECT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        EXPECT_EQ(Harness.countDiagnostic(core::DiagnosticKind::SemaWarnDeprecatedUse), 1U);

        SemaTestHarness Incompatible;
        ASSERT_TRUE(Incompatible.addSourceModule("app", "func take(x: u8) -> void {} func f(c: bool, x: i32, n: u8) -> void { take(if (c) x else (1 << n)); }"));
        EXPECT_FALSE(Incompatible.compile().Succeeded);
        EXPECT_EQ(Incompatible.countDiagnostic(core::DiagnosticKind::SemaNoMatchingOverload), 1U) << Incompatible.dumpDiagnostics();
        EXPECT_FALSE(Incompatible.hasDiagnostic(core::DiagnosticKind::SemaBranchTypeUnifyFailed));
    }

    // Fixed signatures can type a nested null arm, including a function name converted to a single-slot pointer.
    TEST(ExpressionContextTest, ContextualizesNestedNullAgainstTheSelectedParameter)
    {
        SemaTestHarness Harness;
        ASSERT_TRUE(Harness.addSourceModule("app", R"ink(
func identity(x: i32) -> i32 { return x; }
func take(p: func_ptr(i32) -> i32) -> void {}
func run(b: bool, c: bool, ptr: *i32, fp: func_ptr(*const i32) -> void) -> void {
    take(if (b) identity else (if (c) nullptr else nullptr));
    fp(if (b) (if (c) nullptr else nullptr) else ptr);
}
)ink"));
        EXPECT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
    }

    // Retyping requires the exact left operand to fit and must not accept a null-only argument as an integer.
    TEST(ExpressionContextTest, RejectsIncompatibleDeferredArguments)
    {
        for (const auto* Arg : {"256 << n", "if (b) nullptr else nullptr"})
        {
            SemaTestHarness Harness;
            ASSERT_TRUE(Harness.addSourceModule("app", std::string("func take(x: u8) -> void {} func f(n: u8, b: bool) -> void { take(") + Arg + "); }"));
            EXPECT_FALSE(Harness.compile().Succeeded);
            EXPECT_EQ(Harness.countDiagnostic(core::DiagnosticKind::SemaNoMatchingOverload), 1U) << Harness.dumpDiagnostics();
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

    // Nested conditionals with incompatible arms fail branch unification in argument and value positions, while wide unsigned literals and nullptr conditionals rank cleanly without retyping penalties.
    TEST(ExpressionContextTest, RejectsMixedNestedConditionalAndRanksWideLiteralAndNullptrBranches)
    {
        SemaTestHarness MixedArg;
        ASSERT_TRUE(MixedArg.addSourceModule("app", "func take(x: i64) -> void {}\nfunc f(c: bool, c2: bool) -> void { take(if (c) (if (c2) 1.0 else 2.0) else 1); }\n"));
        EXPECT_FALSE(MixedArg.compile().Succeeded);
        EXPECT_TRUE(MixedArg.hasDiagnostic(core::DiagnosticKind::SemaBranchTypeUnifyFailed)) << MixedArg.dumpDiagnostics();

        SemaTestHarness MixedVal;
        ASSERT_TRUE(MixedVal.addSourceModule("app", "func f(c: bool, c2: bool) -> void { const x = if (c) (if (c2) 1.0 else 2.0) else 1; _ = x; }\n"));
        EXPECT_FALSE(MixedVal.compile().Succeeded);
        EXPECT_TRUE(MixedVal.hasDiagnostic(core::DiagnosticKind::SemaTypeMismatch)) << MixedVal.dumpDiagnostics();

        SemaTestHarness Ranked;
        ASSERT_TRUE(Ranked.addSourceModule("app", R"ink(
func takeNum(x: u64) -> i32 { return 1; }
func takeNum(x: i64) -> i32 { return 2; }
func takePtr(p: *const i32) -> i32 { return 3; }
func f(b: bool) -> i32
{
    const a = takeNum(10000000000000000000);
    const c = takePtr(if (b) nullptr else nullptr);
    return a + c;
}
)ink"));
        EXPECT_TRUE(Ranked.compile().Succeeded) << Ranked.dumpDiagnostics();
    }
} // namespace ink::sema::test
