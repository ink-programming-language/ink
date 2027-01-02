#include "sema_test_helpers.h"

#include "ink/sema/comptime/comptime_evaluator.h"

namespace ink::sema::test
{
    // Resolve a conditional type independently for each pack element and reject a selected value in type position.
    TEST(Stage4GenericsTest, ConditionalTupleElementTypes)
    {
        BuiltinSemaTestHarness Harness;
        ASSERT_TRUE(Harness.addSourceModule("app", R"ink(
template[Ts: type...]
func choose() -> tuple[(comptime if (Ts == void) tuple[] elif (Ts == bool) u8 else Ts)...] {
    return ((), 7, 42);
}
func check() -> tuple[tuple[], u8, i32] { return choose[void, bool, i32](); }
)ink"));
        EXPECT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        expectSourceDiagnostic("func bad(v: tuple[(comptime if (true) 3 else i32)]) -> void { _ = v; }", core::DiagnosticKind::SemaUnsupportedSyntax);
    }

    // gen-two-phase. Non-dependent errors fail at definition time while dependent branches wait for instantiation; parameter shadowing and definition-site bindings are enforced.
    TEST(Stage4GenericsTest, TwoPhaseCheckingShadowingAndIndependentDefaultSyntaxRoots)
    {
        // Uninstantiated template with a non-dependent undefined name must fail in Phase 1.
        expectSourceDiagnostic(R"ink(
template[T: type]
func brokenNonDependent(x: T) -> i32
{
    _ = x;
    return missingNonDependentName;
}
)ink",
                               core::DiagnosticKind::SemaUndefinedSymbol);

        // Uninstantiated template with a dependent member access stays valid until instantiated.
        {
            BuiltinSemaTestHarness Harness;
            ASSERT_TRUE(Harness.addSourceModule("app", R"ink(
template[T: type]
func readField(x: T) -> i32
{
    return x.value;
}
)ink"));
            EXPECT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        }

        // Shadowing an outer template parameter with an inner template parameter or local variable is rejected with INK-S0215.
        expectSourceDiagnostic(R"ink(
template[T: type]
struct Outer
{
    template[T: type]
    func bad(&const self, x: T) -> T { return x; }
}
)ink",
                               core::DiagnosticKind::SemaTemplateParamShadowed);

        expectSourceDiagnostic(R"ink(
template[T: type]
func shadowLocal(x: T) -> i32
{
    const T: i32 = 1;
    _ = x;
    return T;
}
)ink",
                               core::DiagnosticKind::SemaTemplateParamShadowed);

        // Definition-site binding and independent default-argument syntax roots must not collide on node ordinal 0 or pick up caller-side shadowing declarations.
        {
            BuiltinSemaTestHarness Harness;
            const auto ModDef = Harness.addSourceModule("app.defs", R"ink(
public struct Tag { public var v: i32; }
func helper() -> i32 { return 7; }
template[T: type, U: type = Tag]
public struct Holder
{
    public var x: T;
    public var y: U;
    public func read(&const self) -> i32 { return helper() + self.y.v; }
}
)ink");
            const auto ModUse = Harness.addSourceModule("app", R"ink(
from app.defs import Holder, Tag;
func helper() -> i32 { return 999; }
public func run() -> i32
{
    const h = Holder[i32](10, Tag(5));
    return h.read() + h.x;
}
)ink",
                                                        "app", "app/mod.ink");
            ASSERT_TRUE(ModDef && ModUse);
            ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
            const auto Val = evalIntFunction(Harness, *ModUse, "run");
            ASSERT_TRUE(Val.has_value()) << Harness.dumpDiagnostics();
            EXPECT_EQ(*Val, 22);
        }

        // Nested templates and dependent member aliases resolve through intermediate generic segments (Outer[i32].Elem).
        {
            BuiltinSemaTestHarness Harness;
            const auto Mod = Harness.addSourceModule("app", R"ink(
template[T: type]
struct Outer
{
    using Elem = T;
    var first: T;
    template[U: type]
    func combine(&const self, other: U) -> tuple[T, U]
    {
        return (self.first, other);
    }
}
public func run() -> i32
{
    const o = Outer[i32](11);
    const a: Outer[i32].Elem = 4;
    const (p0, p1) = o.combine(true);
    return if (p1) p0 + a else 0;
}
)ink");
            ASSERT_TRUE(Mod);
            ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
            const auto Val = evalIntFunction(Harness, *Mod, "run");
            ASSERT_TRUE(Val.has_value());
            EXPECT_EQ(*Val, 15);
        }
    }

    // gen-deduction. Unified 5-step deduction handles explicit [], named args, structural patterns, dependent aliases, literals, nullptr, value params, and outer type deduction.
    TEST(Stage4GenericsTest, UnifiedFiveStepDeductionExplicitNamedAliasValueAndOuterTypes)
    {
        BuiltinSemaTestHarness Harness;
        const auto Mod = Harness.addSourceModule("app", R"ink(
template[T: type]
struct Box
{
    var val: T;
    static func make(v: T) -> Box[T] { return Box[T](v); }
}

template[K: type, V: type]
struct Pair
{
    var k: K;
    var v: V;
}

template[T: type]
using SamePair = Pair[T, T];

template[T: type]
using BoxRef = &const Box[T];

func choose(x: i32) -> i32 { return x + 100; }
template[T: type]
func choose(x: T) -> i32 { _ = x; return 7; }

template[T: type]
func unboxRef(r: BoxRef[T]) -> T { return r.val; }

template[T: type, N: usize]
func arrayLen(a: array[T, N]) -> i32
{
    _ = a;
    return cast[i32](N);
}

template[T: type]
func ptrCheck(p: *const T, fallback: T) -> T
{
    if (p == nullptr) { return fallback; }
    return *p;
}

public func run() -> i32
{
    const nonTmpl = choose(cast[i32](1));
    const forcedTmpl = choose[](cast[i32](1));
    const b = Box(cast[i32](10));
    const b2 = Box.make(cast[i32](20));
    const sp = SamePair(cast[i32](2), cast[i32](3));
    const namedPair = Pair[V = i32, K = bool](true, 5);
    const unboxed = unboxRef(b);
    const arr: array[i32, 3] = [1, 2, 3];
    const len = arrayLen(arr);
    const pval = ptrCheck(nullptr, cast[i32](9));
    return nonTmpl + forcedTmpl + b2.val + sp.k + sp.v + (if (namedPair.k) namedPair.v else 0) + unboxed + len + pval;
}
)ink");
        ASSERT_TRUE(Mod);
        ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        const auto Val = evalIntFunction(Harness, *Mod, "run");
        ASSERT_TRUE(Val.has_value());
        // 101 + 7 + 20 + 2 + 3 + 5 + 10 + 3 + 9 = 160
        EXPECT_EQ(*Val, 160);

        // Invalid value generic parameter types (e.g. f64 or user-lifecycle struct) must report INK-S0605.
        expectSourceDiagnostic(R"ink(
template[X: f64]
func badFloatParam() -> i32 { return 0; }
)ink",
                               core::DiagnosticKind::SemaInvalidValueGenericType);

        expectSourceDiagnostic(R"ink(
struct Tracked
{
    var id: i32;
    func __deinit__(&self) -> void {}
}
template[X: Tracked]
func badDropParam() -> i32 { return 0; }
)ink",
                               core::DiagnosticKind::SemaInvalidValueGenericType);
    }

    // gen-packs-and-value-params / call-param-forward. Forward parameters preserve lvalue/const/rvalue modes, allow move via forward(x), catch double move, and keep typeof(forward(x)) non-consuming.
    TEST(Stage4GenericsTest, ForwardParametersModesDoubleMoveAndTypeofNonConsuming)
    {
        {
            BuiltinSemaTestHarness Harness;
            const auto Mod = Harness.addSourceModule("app", R"ink(
struct Counter
{
    var n: i32;
    func __copy__(&const self) -> Counter { return Counter(self.n + 100); }
}

func sink(c: Counter) -> i32 { return c.n; }
func sinkMut(c: &Counter) -> i32 { c.n += 5; return c.n; }
func sinkConst(c: &const Counter) -> i32 { return c.n; }

template[T: type]
func relayValue(forward x: T) -> i32
{
    const _probe: (typeof(forward(x))) = Counter(0);
    _ = _probe;
    return sink(forward(x));
}

template[T: type]
func relayMut(forward x: T) -> i32
{
    return sinkMut(forward(x));
}

template[T: type]
func relayConst(forward x: T) -> i32
{
    return sinkConst(forward(x));
}

public func run() -> i32
{
    var a = Counter(3);
    const r1 = relayMut(a);
    const r2 = relayConst(a);
    const r3 = relayValue(Counter(40));
    return r1 * 100 + r2 * 10 + r3;
}
)ink");
            ASSERT_TRUE(Mod);
            ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
            const auto Val = evalIntFunction(Harness, *Mod, "run");
            ASSERT_TRUE(Val.has_value());
            // r1 = 8, r2 = 8, r3 = 40 (moved, no copy +100!) -> 800 + 80 + 40 = 920
            EXPECT_EQ(*Val, 920);
        }

        // Calling forward(x) twice on an OwnedRvalue forward parameter must trigger use-after-move (INK-S0801).
        expectSourceDiagnostic(R"ink(
struct Res
{
    var n: i32;
    func __deinit__(&self) -> void {}
}
func consume(r: Res) -> i32 { return r.n; }
template[T: type]
func badDoubleForward(forward x: T) -> i32
{
    const a = consume(forward(x));
    const b = consume(forward(x));
    return a + b;
}
public func run() -> i32 { return badDoubleForward(Res(1)); }
)ink",
                               core::DiagnosticKind::SemaUseAfterMove);
    }

    // gen-deduction. Where-clause short-circuits on false and contextual lambda deduction resumes from the where cursor without replaying earlier constraints.
    TEST(Stage4GenericsTest, WhereShortCircuitAndContextualLambdaBarrierNoReplay)
    {
        BuiltinSemaTestHarness Harness;
        const auto Mod = Harness.addSourceModule("app", R"ink(
comptime func warnOnce(flag: bool) -> bool
{
    compileWarning("pre-barrier-where");
    return flag;
}

comptime func failIfEvaluated() -> bool
{
    compileError("short-circuit-must-not-run");
    return false;
}

template[T: type] where (false, failIfEvaluated())
func shortCircuit(x: T) -> i32
{
    _ = x;
    return 1;
}

func shortCircuit(x: i32) -> i32
{
    return x + 5;
}

template[T: type, R: type] where (warnOnce(true), isCopyConstructible(R))
func applyWithBarrier(x: T, f: func(T) -> R) -> R
{
    return f(x);
}

public func run() -> i32
{
    const a = shortCircuit(10);
    const b = applyWithBarrier(cast[i32](7), lambda(v) => v * 3);
    return a + b;
}
)ink");
        ASSERT_TRUE(Mod);
        ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        // Pre-barrier where constraint must have executed ONCE (never replayed after contextual lambda check!).
        EXPECT_EQ(Harness.countDiagnostic(core::DiagnosticKind::SemaUserCompileWarning), 1U) << Harness.dumpDiagnostics();
        const auto Val = evalIntFunction(Harness, *Mod, "run");
        ASSERT_TRUE(Val.has_value());
        // 15 + 21 = 36
        EXPECT_EQ(*Val, 36);
    }

    // gen-packs-and-value-params. Covers empty packs, single-element tuples, simultaneous multi-pack expansion, pack indexing, mismatch/missing/oob diagnostics, and double move of pack element.
    TEST(Stage4GenericsTest, ParameterPacksExpansionIndexingAndDiagnostics)
    {
        {
            BuiltinSemaTestHarness Harness;
            const auto Mod = Harness.addSourceModule("app", R"ink(
template[Ts: type...]
func countArgs(xs: Ts...) -> i32
{
    return cast[i32](packLen(Ts));
}

template[Ts: type...]
func wrapTuple(xs: Ts...) -> tuple[Ts...]
{
    return (xs...);
}

func sum3(a: i32, b: i32, c: i32) -> i32 { return a + b * 10 + c * 100; }

template[Ts: type...]
func relayAll(xs: Ts...) -> i32
{
    const arr: array[i32, 3] = [xs...];
    const (a, b, c) = (xs...);
    return sum3(xs...) + (arr[0] - a) + (arr[1] - b) + (arr[2] - c);
}

template[Ts: type...]
func secondOf(xs: Ts...) -> Ts...[1]
{
    return xs...[1];
}

public func run() -> i32
{
    const c0 = countArgs();
    const c2 = countArgs(cast[i32](1), true);
    const (t0,) = wrapTuple(cast[i32](9));
    const s = relayAll(cast[i32](1), cast[i32](2), cast[i32](3));
    const sec = secondOf(true, cast[i32](42), false);
    return c0 * 10000 + c2 * 1000 + t0 * 100 + s + sec;
}
)ink");
            ASSERT_TRUE(Mod);
            ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
            const auto Val = evalIntFunction(Harness, *Mod, "run");
            ASSERT_TRUE(Val.has_value());
            // 0 + 2000 + 900 + 321 + 42 = 3263
            EXPECT_EQ(*Val, 3263);
        }

        // Pack length mismatch in simultaneous expansion -> INK-S0630.
        expectSourceDiagnostic(R"ink(
template[Ts: type...]
struct TupleOf
{
    template[Us: type...]
    static func pairUp() -> i32
    {
        var p: *const tuple[tuple[Ts, Us]...] = nullptr;
        _ = p;
        return 0;
    }
}
public func run() -> i32
{
    return TupleOf[i32, i32].pairUp[i32]();
}
)ink",
                               core::DiagnosticKind::SemaPackLengthMismatch);

        // Pack index out of bounds -> INK-S0632.
        expectSourceDiagnostic(R"ink(
template[Ts: type...]
func badIdx(xs: Ts...) -> i32
{
    return xs...[2];
}
public func run() -> i32 { return badIdx(cast[i32](1), cast[i32](2)); }
)ink",
                               core::DiagnosticKind::SemaPackIndexOutOfBounds);

        // Double move on forward(args...[0]) -> INK-S0801.
        expectSourceDiagnostic(R"ink(
struct Res
{
    var n: i32;
    func __deinit__(&self) -> void {}
}
func consume(r: Res) -> i32 { return r.n; }
template[Ts: type...]
func badPackForward(forward args: Ts...) -> i32
{
    const a = consume(forward(args...[0]));
    const b = consume(forward(args...[0]));
    return a + b;
}
public func run() -> i32 { return badPackForward(Res(5)); }
)ink",
                               core::DiagnosticKind::SemaUseAfterMove);
    }

    // extend-template-params / arch-sema-extend. Generic extensions deduce the host type, respect where applicability, prioritize primary members, and report conflicting generic extensions.
    TEST(Stage4GenericsTest, GenericExtendHostDeductionPriorityAndConflict)
    {
        {
            BuiltinSemaTestHarness Harness;
            const auto Mod = Harness.addSourceModule("app", R"ink(
template[T: type]
struct Wrap
{
    var inner: T;
    func tag(&const self) -> i32 { return 10; }
}

template[T: type]
extend Wrap[T]
{
    func get(&const self) -> T { return self.inner; }
    func tag(&const self, extra: i32 = 1) -> i32 { return 999; }
}

template[T: type] where (isCopyConstructible(T))
extend Wrap[T]
{
    func doubled(&const self) -> tuple[T, T] { return (self.inner, self.inner); }
}

public func run() -> i32
{
    const w = Wrap[i32](7);
    const (d0, d1) = w.doubled();
    return w.tag() + w.get() + d0 + d1;
}
)ink");
            ASSERT_TRUE(Mod);
            ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
            const auto Val = evalIntFunction(Harness, *Mod, "run");
            ASSERT_TRUE(Val.has_value());
            // primary tag()=10 + get()=7 + 7 + 7 = 31
            EXPECT_EQ(*Val, 31);
        }

        // Conflicting generic extensions for the same method on the same host type -> INK-S0731.
        expectSourceDiagnostic(R"ink(
template[T: type]
struct Box { var v: T; }

template[T: type]
extend Box[T]
{
    func clash(&const self) -> i32 { return 1; }
}

template[U: type]
extend Box[U]
{
    func clash(&const self) -> i32 { return 2; }
}

public func run() -> i32
{
    const b = Box[i32](0);
    return b.clash();
}
)ink",
                               core::DiagnosticKind::SemaAmbiguousOverload);
    }

    // gen-two-phase. Template headers, parameter packs, forward expressions, generic extend heads, and where clauses report their exact Stage 4.2 diagnostics (INK-S0572, S0573, S0601-S0603, S0606-S0610, S0620-S0621).
    TEST(Stage4GenericsTest, TemplateHeaderExtendAndConstraintDiagnostics)
    {
        // INK-S0572: dependent computation in generic extend target head.
        expectSourceDiagnostic("template[T: type, N: usize] extend array[T, N + 1] { func m(&const self) -> void {} }", core::DiagnosticKind::SemaExtendDependentTargetExpr);
        // INK-S0573: undeducible template param in generic extend.
        expectSourceDiagnostic("template[T: type] struct Box { var x: T; } template[T: type, U: type] extend Box[T] { func m(&const self) -> void {} }", core::DiagnosticKind::SemaExtendParamNotDeducible);
        // INK-S0601: empty template parameter list (directly via TemplatePhase1Checker).
        {
            BuiltinSemaTestHarness Harness;
            const auto Mod = Harness.addSourceModule("app", "func ok() -> void {}");
            ASSERT_TRUE(Mod.has_value());
            ASSERT_TRUE(Harness.compile().Succeeded);
            frontend::ast::TemplateHeader EmptyHdr{};
            frontend::ast::DeclModifiers EmptyMods;
            EmptyMods.Template = &EmptyHdr;
            frontend::ast::FuncDecl SynthFn(frontend::ast::DeclSlotKind::TopLevel, &EmptyMods, nullptr, frontend::ast::DeclName::makeIdentifier(core::NamePool::instance().intern("bad"), {}), std::nullopt, frontend::ast::ParamList{}, nullptr, nullptr, {}, {});
            SemDeclHeader Hdr;
            Hdr.Kind = SemDeclKind::Function;
            Hdr.Name = core::NamePool::instance().intern("bad");
            Hdr.IsTemplate = true;
            Hdr.Origin.Source = Harness.Session->getSourceModule(*Mod)->sourceId();
            Hdr.AstDecl = &SynthFn;
            const auto Def = Harness.Session->allocateDefId(*Mod, std::move(Hdr));
            auto Services = Harness.Driver->passes();
            TemplatePhase1Checker Phase1(*Harness.Session, Services.Types, Services.Services);
            static_cast<void>(Phase1.checkTemplateDefinition(Def, &SynthFn, Harness.Session->getSourceModule(*Mod)->rootScope()));
            EXPECT_TRUE(Harness.hasDiagnostic(core::DiagnosticKind::SemaEmptyTemplateParams)) << Harness.dumpDiagnostics();
        }
        // INK-S0602: template parameter pack not last.
        expectSourceDiagnostic("template[Ts: type..., U: type] func badPack() -> void {}", core::DiagnosticKind::SemaTemplatePackConstraint);
        // INK-S0603: multiple function parameter packs.
        expectSourceDiagnostic("template[Ts: type...] func badTwoPacks(a: Ts..., b: Ts...) -> void {}", core::DiagnosticKind::SemaMultipleFunctionParamPacks);
        // INK-S0606: constructor template parameter not deducible.
        expectSourceDiagnostic("struct S { template[U: type] func __construct__(&self, x: i32) -> void {} }", core::DiagnosticKind::SemaCtorTemplateParamNotDeducible);
        // INK-S0607: forward(...) applied to non-forward parameter.
        expectSourceDiagnostic("func badFwd(x: i32) -> i32 { return forward(x); }", core::DiagnosticKind::SemaInvalidForwardExpr);
        // INK-S0608: required anonymous parameter after function parameter pack.
        expectSourceDiagnostic("template[Ts: type...] func badAnon(xs: Ts..., _: i32) -> void {}", core::DiagnosticKind::SemaRequiredAnonymousParamAfterPack);
        // INK-S0609: template parameter splice mentioning sibling parameter from same header.
        expectSourceDiagnostic("template[T: type, $(T)] struct BadSelfDep { var x: i32; }", core::DiagnosticKind::SemaSelfDependentTemplateHeader);
        // INK-S0610: generic type explicit argument count mismatch / deduction failure.
        expectSourceDiagnostic("template[T: type] struct Box { var x: T; } func f() -> Box[i32, i64] { return Box[i32, i64](1); }", core::DiagnosticKind::SemaGenericArgBindOrDeduceFailed);
        // INK-S0620: unsatisfied where constraint on explicit nominal type instantiation.
        expectSourceDiagnostic("template[T: type] where (false) struct NeverBox { var x: T; } func f() -> NeverBox[i32] { return NeverBox[i32](1); }", core::DiagnosticKind::SemaWhereConstraintUnsatisfied);
        // INK-S0621: non-bool where constraint expression.
        expectSourceDiagnostic("template[T: type] where (123) func badWhere(x: T) -> T { return x; }", core::DiagnosticKind::SemaWhereConstraintNotBool);
    }

    // gen-deduction. Outer template arguments are deduced for static methods returning or taking contextual Self on generic types and generic extensions.
    TEST(Stage4GenericsTest, OuterStaticMethodAndExtendSelfDeduction)
    {
        BuiltinSemaTestHarness Harness;
        const auto Mod = Harness.addSourceModule("app", R"ink(
template[T: type]
public struct Wrapper
{
    public var value: T;

    public static func make(v: T) -> Self { return Self(v); }
    public static func unwrap(w: &const Self) -> T { return w.value; }
}

template[T: type]
public struct Box
{
    public var inner: T;
}

template[U: type]
extend Box[U]
{
    public static func fromVal(x: U) -> Self { return Self(x); }
    public static func readVal(b: &const Self) -> U { return b.inner; }
}

public func run() -> i32
{
    const w = Wrapper.make(cast[i32](7));
    const b = Box.fromVal(cast[i32](13));
    return Wrapper.unwrap(w) + Box.readVal(b);
}
)ink");
        ASSERT_TRUE(Mod);
        ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        const auto Val = evalIntFunction(Harness, *Mod, "run");
        ASSERT_TRUE(Val.has_value());
        EXPECT_EQ(*Val, 20);
    }
} // namespace ink::sema::test
