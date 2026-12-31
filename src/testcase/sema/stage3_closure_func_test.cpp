#include "builtin_fixture.h"
#include "coroutine_test_helpers.h"
#include "sema_test_helpers.h"

#include "ink/sema/emission/reachability_collector.h"

#include <string>

namespace ink::sema::test
{
    namespace
    {
        void expectDiag(const std::string& Source, core::DiagnosticKind Expected)
        {
            BuiltinSemaTestHarness Harness;
            ASSERT_TRUE(Harness.addSourceModule("app", Source));
            const auto Out = Harness.compile();
            EXPECT_FALSE(Out.Succeeded) << "Expected compile failure for:\n"
                                        << Source;
            EXPECT_TRUE(Harness.hasDiagnostic(Expected)) << "Missing expected diagnostic for:\n"
                                                         << Source << "\nActual:\n"
                                                         << Harness.dumpDiagnostics();
        }
    } // namespace

    // closure-type-inference: verifies expected FuncType pushdown, partial annotation, orelse pushdown, overload consensus vs conflict (INK-S0753 without trial), IIFE inference, multi-return unification, and invalid mixed/incomplete returns.
    TEST(Stage3ClosureFuncTest, LambdaContextualInferenceAndMultiReturnRules)
    {
        {
            BuiltinSemaTestHarness Harness;
            ASSERT_TRUE(Harness.addSourceModule("app", R"ink(
func takeSameParam(f: func(i32) -> i32) -> i32 { return f(10); }
func takeSameParam(f: func(i32) -> bool) -> i32 { return if (f(10)) 1 else 0; }

public func validInference(cb: func_ptr(i32) -> i32, cond: bool) -> i32
{
    const f1: func(i32, i32) -> i32 = lambda(a: i32, b) => a + b;
    const f2 = cb orelse (lambda(x) => x + 1);
    const f3 = lambda(x = 1) => x + 1;
    const r0 = takeSameParam(lambda(x) => x + 1);
    const r1 = (lambda(x) => x + 1)(5);
    var acc: i32 = 0;
    (lambda[&acc](delta) { acc += delta; })(cast[i32](3));
    const r2: i32 = (lambda[cond]()
    {
        if (cond) { return 1; }
        return 2;
    })();
    const g1 = lambda(c: bool, n: i32)
    {
        if (c) { return n; }
        return 0;
    };
    const g2 = lambda(c: bool, p: *i32)
    {
        if (c) { return p; }
        return nullptr;
    };
    const g3 = lambda(c: bool)
    {
        if (c) { return 1; }
        while (true) {}
    };
    return f1(1, 2) + f2(3) + cast[i32](f3()) + r0 + cast[i32](r1) + acc + r2 + g1(cond, 4) + cast[i32](g3(true)) + cast[i32](if (g2(false, nullptr) == nullptr) 0 else 1);
}
)ink"));
            const auto Out = Harness.compile();
            ASSERT_TRUE(Out.Succeeded) << Harness.dumpDiagnostics();
            ASSERT_NE(Out.Reachability, nullptr);
            EXPECT_FALSE(Out.Reachability->closureEntryPlans().empty());
        }

        // Overloaded call candidates disagree on omitted lambda parameter type -> INK-S0753 (no speculative trial).
        expectDiag(R"ink(
func takeOverload(f: func(i32) -> i32) -> void {}
func takeOverload(f: func(bool) -> i32) -> void {}
public func run() -> void { takeOverload(lambda(x) => x + 1); }
)ink",
                   core::DiagnosticKind::SemaLambdaTypeInferenceFailed);

        // Omitted parameter type with no context or default -> INK-S0753.
        expectDiag("public func run() -> void { const f = lambda(x) => x + 1; _ = f; }\n", core::DiagnosticKind::SemaLambdaTypeInferenceFailed);

        // Missing reference modifier on omitted parameter expecting &i32 -> INK-S0753.
        expectDiag("public func run() -> void { const f: func(&i32) -> void = lambda(x) { _ = x; }; _ = move(f); }\n", core::DiagnosticKind::SemaLambdaTypeInferenceFailed);

        // Mixing void and non-void return statements in unannotated lambda -> INK-S0753.
        expectDiag("public func run(c: bool) -> void { const f = lambda(b: bool) { if (b) { return 1; } return; }; _ = f(c); }\n", core::DiagnosticKind::SemaLambdaTypeInferenceFailed);

        // Incompatible multi-return types (*DerivedA vs *DerivedB) -> INK-S0753 (no common base synthesis).
        expectDiag(R"ink(
class Base {}
class DA : Base {}
class DB : Base {}
public func run(c: bool, a: *DA, b: *DB) -> void
{
    const f = lambda(flag: bool, pa: *DA, pb: *DB)
    {
        if (flag) { return pa; }
        return pb;
    };
    _ = f(c, a, b);
}
)ink",
                   core::DiagnosticKind::SemaLambdaTypeInferenceFailed);
    }

    // closure-capture-value / closure-capture-ref / conv-implicit-callable: verifies capture legality, implicit outer local rejection, self/super capture rules, and valid vs forbidden closure/func/func_ptr conversions.
    TEST(Stage3ClosureFuncTest, CaptureConstraintsAndCallableConversionBoundaries)
    {
        // Implicit capture of outer runtime local is forbidden.
        expectDiag("public func run() -> i32 { const x: i32 = 1; const f = lambda() -> i32 => x; return f(); }\n", core::DiagnosticKind::SemaBlockedOuterLocalCapture);

        // Duplicate capture name -> INK-S0750.
        expectDiag("public func run() -> i32 { const x: i32 = 1; const f = lambda[x, x]() -> i32 => x; return f(); }\n", core::DiagnosticKind::SemaLambdaCaptureInvalid);

        // Capture colliding with lambda parameter -> INK-S0750.
        expectDiag("public func run() -> i32 { const x: i32 = 1; const f = lambda[x](x: i32) -> i32 => x; return f(2); }\n", core::DiagnosticKind::SemaLambdaCaptureInvalid);

        // Reference capture of rvalue -> INK-S0750.
        expectDiag("public func run() -> i32 { const f = lambda[&const x = 1 + 2]() -> i32 => x; return f(); }\n", core::DiagnosticKind::SemaLambdaCaptureInvalid);

        // Mutable reference capture of const binding -> INK-S0750.
        expectDiag("public func run() -> i32 { const x: i32 = 1; const f = lambda[&x]() -> i32 => x; return f(); }\n", core::DiagnosticKind::SemaLambdaCaptureInvalid);

        // Capturing lambda cannot convert to single-slot func_ptr.
        expectDiag("public func run() -> void { const x: i32 = 1; const p: func_ptr() -> i32 = lambda[x]() -> i32 => x; _ = p; }\n", core::DiagnosticKind::SemaTypeMismatch);

        // Two-slot func cannot convert back to single-slot func_ptr.
        expectDiag("func one() -> i32 { return 1; }\npublic func run() -> void { const f: func() -> i32 = one; const p: func_ptr() -> i32 = f; _ = p; }\n", core::DiagnosticKind::SemaTypeMismatch);

        // Non-movable closure cannot erase to two-slot func.
        expectDiag(R"ink(
#[nonmovable]
struct Pin { public var v: i32; }
public func run() -> void
{
    const f: func() -> i32 = lambda[p = Pin(v = 1)]() -> i32 => p.v;
    _ = move(f);
}
)ink",
                   core::DiagnosticKind::SemaTypeMismatch);

        // Erasing non-copyable lvalue closure without move() is rejected.
        expectDiag(R"ink(
#[noncopyable]
struct Token { public var v: i32; }
public func run() -> void
{
    const c = lambda[t = Token(v = 1)]() -> i32 => t.v;
    const f: func() -> i32 = c;
    _ = move(f);
}
)ink",
                   core::DiagnosticKind::SemaNotCopyConstructible);

        // Two-slot func cannot be implicitly copied.
        expectDiag(R"ink(
func one() -> i32 { return 1; }
public func run() -> i32
{
    const f: func() -> i32 = one;
    const g: func() -> i32 = f;
    return f() + g();
}
)ink",
                   core::DiagnosticKind::SemaNotCopyConstructible);

        // super inside lambda requires explicit self capture.
        expectDiag(R"ink(
class Base { #[virtual] public func tag(&const self) -> i32 { return 1; } }
class Derived : Base
{
    #[override] public func tag(&const self) -> i32 { return 2; }
    public func bad(&const self) -> i32
    {
        const f = lambda() -> i32 => super.tag();
        return f();
    }
}
)ink",
                   core::DiagnosticKind::SemaInvalidSuperOrNewDeleteUse);

        // f(replace(f)) emits INK-S9021 warning for both two-slot func and single-slot func_ptr.
        {
            BuiltinSemaTestHarness Harness;
            ASSERT_TRUE(Harness.addSourceModule("app", R"ink(
func one(x: i32) -> i32 { return x + 1; }
func two(x: i32) -> i32 { return x + 2; }
func replaceFn(slot: &func(i32) -> i32) -> i32 { slot = two; return 10; }
func replacePtr(slot: &func_ptr(i32) -> i32) -> i32 { slot = two; return 10; }
public func run() -> i32
{
    var f: func(i32) -> i32 = one;
    var p: func_ptr(i32) -> i32 = one;
    return f(replaceFn(f)) + p(replacePtr(p));
}
)ink"));
            const auto Out = Harness.compile();
            ASSERT_TRUE(Out.Succeeded) << Harness.dumpDiagnostics();
            EXPECT_EQ(Harness.countDiagnostic(core::DiagnosticKind::SemaWarnCalleeMutation), 2U) << Harness.dumpDiagnostics();
        }
    }

    // async-closure-env / mem-raii-move: verifies semantic negative diagnostics for non-copyable async closure erasure (INK-S0751), lvalue direct call on non-copyable async closure, and illegal move of non-movable types (diagnostics only, no execution).
    TEST(Stage3ClosureFuncTest, AsyncClosureAndCoroutineNegativeDiagnostics)
    {
        auto ExpectCoroutineDiag = [](const std::string& Source, core::DiagnosticKind Expected)
        {
            BuiltinSemaTestHarness Harness;
            const auto AppMod = Harness.addSourceModule("app", Source);
            ASSERT_TRUE(AppMod.has_value());
            ASSERT_TRUE(bindCoroutineTemplates(*Harness.Session, *AppMod));
            const auto Out = Harness.compile();
            EXPECT_FALSE(Out.Succeeded) << Source;
            EXPECT_TRUE(Harness.hasDiagnostic(Expected)) << Source << "\nActual:\n"
                                                         << Harness.dumpDiagnostics();
        };

        // INK-S0751: erasing an async capturing closure with non-copyable capture to func -> Task[i32].
        ExpectCoroutineDiag(R"ink(
#[noncopyable] struct Guard { public var id: i32; }
public func run() -> void
{
    const c = async lambda[g = Guard(id = 1)]() -> Task[i32] { return g.id; };
    const f: func() -> Task[i32] = move(c);
    _ = move(f);
}
)ink",
                            core::DiagnosticKind::SemaAsyncClosureNotCopyable);

        // Lvalue direct call c() on non-copyable async closure -> SemaAsyncClosureNotCopyable (INK-S0751 per async-closure-env).
        ExpectCoroutineDiag(R"ink(
#[noncopyable] struct Guard { public var id: i32; }
public func run() -> void
{
    const c = async lambda[g = Guard(id = 1)]() -> Task[i32] { return g.id; };
    const t = c();
    _ = move(t);
}
)ink",
                            core::DiagnosticKind::SemaAsyncClosureNotCopyable);

        // Passing a #[noncopyable] lvalue by value into an async function without move -> SemaNotCopyConstructible (INK-S0819).
        ExpectCoroutineDiag(R"ink(
#[noncopyable] struct Guard { public var id: i32; }
async func takeGuard(g: Guard) -> Task[i32] { return g.id; }
public async func run() -> Task[i32]
{
    const g = Guard(id = 1);
    return await takeGuard(g);
}
)ink",
                            core::DiagnosticKind::SemaNotCopyConstructible);

        // Moving a #[nonmovable] value into send(move(pinned), ...) -> SemaMoveNonMovableType.
        ExpectCoroutineDiag(R"ink(
#[nonmovable] struct Pinned { public var id: i32; }
async func send(p: Pinned) -> Task[i32] { return p.id; }
public async func run() -> Task[i32]
{
    const p = Pinned(id = 1);
    return await send(move(p));
}
)ink",
                            core::DiagnosticKind::SemaMoveNonMovableType);
    }
} // namespace ink::sema::test
