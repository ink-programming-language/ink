#include "sema_test_helpers.h"

#include "ink/sema/comptime/comptime_evaluator.h"
#include "ink/sema/emission/reachability_collector.h"
#include "ink/sema/query/query_engine.h"

#include <algorithm>
#include <string>

namespace ink::sema::test
{
    namespace
    {
        std::optional<std::int64_t> evalIntFunction(SemaTestHarness& Harness, ModuleId Mod, std::string_view FuncName)
        {
            const auto Def = Harness.findDecl(Mod, FuncName);
            if (!Def)
            {
                return std::nullopt;
            }
            const auto* Body = Harness.Session->findLoweredBody(BodyLookupKey{*Def});
            if (!Body)
            {
                return std::nullopt;
            }
            TestSemaServices Services(*Harness.Session);
            const auto Res = Services.Evaluator.invokeFunction(Body, {}, Body->Source, Body->Span);
            if (!Res.has_value())
            {
                return std::nullopt;
            }
            const auto* Val = std::get_if<ComptimeValue>(&*Res);
            if (Val == nullptr || (Val->Kind != ComptimeValueKind::SignedInt && Val->Kind != ComptimeValueKind::UnsignedInt))
            {
                return std::nullopt;
            }
            return Val->intValue().tryGetInt64();
        }
    } // namespace

    // gen-inst-sfinae-boundary. Signature/where errors are SFINAE-eliminated, whereas selected function bodies and post-where nominal bodies produce hard errors.
    TEST(Stage4InstantiationTest, DistinguishesSfinaeFromSelectedBodyAndPostWhereNominalHardErrors)
    {
        // Signature substitution failure (T.Missing) eliminates the generic candidate so the fallback wins.
        {
            BuiltinSemaTestHarness Harness;
            const auto Mod = Harness.addSourceModule("app", R"ink(
template[T: type]
func pick(x: T) -> T.Missing { _ = x; return 0; }
func pick(x: i32) -> i32 { return x + 40; }
public func run() -> i32 { return pick(2); }
)ink");
            ASSERT_TRUE(Mod);
            ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
            const auto Val = evalIntFunction(Harness, *Mod, "run");
            ASSERT_TRUE(Val.has_value());
            EXPECT_EQ(*Val, 42);
        }

        // Once a template overload is selected, an error in its body is a hard error (never falls back).
        expectSourceDiagnostic(R"ink(
template[T: type]
func selectedBad(x: T) -> i32 { return x.noSuchField; }
public func run() -> i32 { return selectedBad(5); }
)ink",
                               core::DiagnosticKind::SemaMemberNotFound);

        // Once a nominal type's where-clause passes, a body error inside that nominal type is a HARD error even when triggered inside another overload candidate's signature.
        expectSourceDiagnostic(R"ink(
template[T: type] where (true)
struct BadNominal
{
    var broken: T.NoSuchMember;
}

template[T: type]
func probe(x: T) -> BadNominal[T] { _ = x; return BadNominal[T](); }
func probe(x: i32) -> i32 { return x; }

public func run() -> i32 { return probe(1); }
)ink",
                               core::DiagnosticKind::SemaUndefinedSymbol);
    }

    // gen-deduction. Explicit specialization values (inspect[i32]) and expected function-pointer conversions instantiate and enqueue specializations.
    TEST(Stage4InstantiationTest, ExplicitFunctionValueAndExpectedFunctionTypeInstantiation)
    {
        BuiltinSemaTestHarness Harness;
        const auto Mod = Harness.addSourceModule("app", R"ink(
template[T: type]
func inspect(x: T) -> T { return x; }

template[T: type]
func addOne(x: T) -> T { return x + 1; }

public func run() -> i32
{
    const f1 = inspect[i32];
    const f2: func_ptr(i32) -> i32 = addOne;
    return f1(20) + f2(21);
}
)ink");
        ASSERT_TRUE(Mod);
        const auto Output = Harness.compile();
        ASSERT_TRUE(Output.Succeeded) << Harness.dumpDiagnostics();
        const auto Val = evalIntFunction(Harness, *Mod, "run");
        ASSERT_TRUE(Val.has_value());
        EXPECT_EQ(*Val, 42);

        // Both generic specializations must be emitted as LinkOnceOdr runtime symbols.
        const auto InspectDef = Harness.findDecl(*Mod, "inspect");
        const auto AddOneDef = Harness.findDecl(*Mod, "addOne");
        ASSERT_TRUE(InspectDef && AddOneDef);
        std::size_t InspectCount = 0U;
        std::size_t AddOneCount = 0U;
        ASSERT_NE(Output.Reachability, nullptr);
        for (const auto& Plan : Output.Reachability->symbolPlans())
        {
            if (Plan.Def == *InspectDef && Plan.InstanceKey != nullptr)
            {
                EXPECT_EQ(Plan.Linkage, MachineLinkageKind::LinkOnceOdr);
                EXPECT_TRUE(Plan.EmitRuntimeMachineCode);
                ++InspectCount;
            }
            if (Plan.Def == *AddOneDef && Plan.InstanceKey != nullptr)
            {
                EXPECT_EQ(Plan.Linkage, MachineLinkageKind::LinkOnceOdr);
                EXPECT_TRUE(Plan.EmitRuntimeMachineCode);
                ++AddOneCount;
            }
        }
        EXPECT_EQ(InspectCount, 1U);
        EXPECT_EQ(AddOneCount, 1U);
    }

    // gen-inst-recursion. Mutually recursive generic types succeed, repeated requests hit cache/dedup, and infinite recursion hits INK-S0640.
    TEST(Stage4InstantiationTest, RecursiveTypesCacheDedupAndDepthLimit)
    {
        // Mutually recursive generic pointer graph + repeated calls sharing one LinkOnceOdr specialization.
        {
            BuiltinSemaTestHarness Harness;
            const auto Mod = Harness.addSourceModule("app", R"ink(
template[T: type]
struct NodeA { var next: *NodeB[T]; var val: T; }

template[T: type]
struct NodeB { var back: *NodeA[T]; var val: T; }

template[T: type]
func id(x: T) -> T { return x; }

public func run() -> i32
{
    var a = NodeA[i32](nullptr, 10);
    var b = NodeB[i32](&a, 32);
    a.next = &b;
    return id(a.val) + id(b.val);
}
)ink");
            ASSERT_TRUE(Mod);
            const auto Output = Harness.compile();
            const auto RunDef = Harness.findDecl(*Mod, "run");
            const bool HasRunBody = RunDef && Harness.Session->findLoweredBody(BodyLookupKey{*RunDef}) != nullptr;
            ASSERT_TRUE(Output.Succeeded) << "phase=" << static_cast<int>(Harness.Driver->currentPhase()) << " runBody=" << HasRunBody << "\n"
                                          << Harness.dumpDiagnostics();
            const auto Val = evalIntFunction(Harness, *Mod, "run");
            ASSERT_TRUE(Val.has_value());
            EXPECT_EQ(*Val, 42);

            const auto IdDef = Harness.findDecl(*Mod, "id");
            ASSERT_TRUE(IdDef);
            std::size_t IdSpecCount = 0U;
            ASSERT_NE(Output.Reachability, nullptr);
            for (const auto& Plan : Output.Reachability->symbolPlans())
            {
                if (Plan.Def == *IdDef && Plan.InstanceKey != nullptr)
                {
                    ++IdSpecCount;
                }
            }
            EXPECT_EQ(IdSpecCount, 1U);
        }

        // Unbounded recursive generic instantiation hits TemplateMaxInstantiationDepth -> INK-S0640 (never SFINAE!).
        {
            core::SemaConfigLimits Limits;
            Limits.TemplateMaxInstantiationDepth = 8U;
            BuiltinSemaTestHarness Harness(Limits);
            ASSERT_TRUE(Harness.addSourceModule("app", R"ink(
template[T: type]
struct Wrap { var v: T; }

template[T: type]
func recurse(x: T) -> i32
{
    const w = Wrap[T](x);
    return recurse(w);
}

public func run() -> i32 { return recurse(cast[i32](1)); }
)ink"));
            const auto Output = Harness.compile();
            EXPECT_FALSE(Output.Succeeded);
            EXPECT_TRUE(Harness.hasDiagnostic(core::DiagnosticKind::SemaTemplateInstantiationDepthExceeded)) << Harness.dumpDiagnostics();
        }
    }

    // arch-sema-reachability. Separates different instances, enforces static-init-only generic static fields (INK-S0968), and separates runtime vs comptime-only reachability.
    TEST(Stage4InstantiationTest, InstanceIsolationGenericStaticFieldsAndComptimeReachability)
    {
        {
            BuiltinSemaTestHarness Harness;
            const auto Mod = Harness.addSourceModule("app", R"ink(
template[T: type]
struct Box
{
    static const Zero: T = 0;
    static comptime const CtZero: T = 0;
    var value: T;
    func get(&const self) -> T { return self.value; }
}

template[T: type]
comptime func ctDouble(x: T) -> T { return x + x; }

public func runRuntime() -> i32
{
    const bi = Box[i32](10);
    return bi.get() + Box[i32].Zero;
}

public func run() -> i32
{
    const bi = Box[i32](10);
    const bl = Box[i64](5);
    comptime const c = ctDouble(cast[i32](11));
    return bi.get() + cast[i32](bl.get()) + Box[i32].CtZero + c;
}
)ink");
            ASSERT_TRUE(Mod);
            const auto Output = Harness.compile();
            ASSERT_TRUE(Output.Succeeded) << Harness.dumpDiagnostics();
            const auto Val = evalIntFunction(Harness, *Mod, "run");
            ASSERT_TRUE(Val.has_value());
            EXPECT_EQ(*Val, 37);

            bool FoundStaticZero = false;
            for (const auto& HirMod : Output.HirModules)
            {
                for (const auto& Global : HirMod->globals())
                {
                    if (Global.HostInstanceKey != nullptr && Global.InitKind == hir::GlobalInitKind::StaticMaterialized)
                    {
                        FoundStaticZero = true;
                    }
                }
            }
            EXPECT_TRUE(FoundStaticZero);

            const auto CtDef = Harness.findDecl(*Mod, "ctDouble");
            ASSERT_TRUE(CtDef);
            bool FoundCtPlan = false;
            ASSERT_NE(Output.Reachability, nullptr);
            for (const auto& Plan : Output.Reachability->symbolPlans())
            {
                if (Plan.Def == *CtDef && Plan.InstanceKey != nullptr)
                {
                    FoundCtPlan = true;
                    EXPECT_FALSE(Plan.EmitRuntimeMachineCode);
                    EXPECT_TRUE(Plan.ExportInInkMetaEvalBody);
                }
            }
            EXPECT_TRUE(FoundCtPlan);
        }

        // Dynamic runtime initializer on a generic static field is rejected with INK-S0968.
        expectSourceDiagnostic(R"ink(
func runtimeValue() -> i32 { return 7; }
template[T: type]
struct BadStatic
{
    static const Value: i32 = runtimeValue();
    var x: T;
}
public func run() -> i32
{
    const b = BadStatic[i32](1);
    return BadStatic[i32].Value + b.x;
}
)ink",
                               core::DiagnosticKind::SemaGenericStaticFieldNotStaticInit);
    }

    // arch-sema-candidate-effects. Reproduces Probe[T].Ready: clean shareable compileWarning survives losing candidate once, hits cache on formal request, preserves independent evaluations, and discards candidate-private warnings.
    TEST(Stage4InstantiationTest, ProbeReadyShareableWarningAndCandidatePrivateIsolation)
    {
        // 1. Losing candidate evaluates Probe[i32].Ready -> INK-S9015 delivered ONCE; formal request hits cache (still ONCE).
        {
            BuiltinSemaTestHarness Harness;
            const auto Mod = Harness.addSourceModule("app", R"ink(
comptime func emitProbeWarning() -> bool
{
    compileWarning("probe-ready");
    return true;
}

template[T: type]
struct Probe
{
    static comptime const Ready: bool = emitProbeWarning();
}

template[T: type] where (Probe[T].Ready, false)
func trySelect(x: T) -> i32
{
    _ = x;
    return 1;
}

func trySelect(x: i32) -> i32
{
    return x + 10;
}

public func run() -> i32
{
    const a = trySelect(cast[i32](5));
    comptime const formalHit = Probe[i32].Ready;
    return if (formalHit) a else 0;
}
)ink");
            ASSERT_TRUE(Mod);
            ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
            EXPECT_EQ(Harness.countDiagnostic(core::DiagnosticKind::SemaUserCompileWarning), 1U) << Harness.dumpDiagnostics();
            const auto Val = evalIntFunction(Harness, *Mod, "run");
            ASSERT_TRUE(Val.has_value());
            EXPECT_EQ(*Val, 15);
        }

        // 2. Two independent evaluations (Probe[i32].Ready and Probe[i64].Ready) keep both warnings.
        {
            BuiltinSemaTestHarness Harness;
            const auto Mod = Harness.addSourceModule("app", R"ink(
comptime func emitProbeWarning() -> bool
{
    compileWarning("probe-ready");
    return true;
}

template[T: type]
struct Probe
{
    static comptime const Ready: bool = emitProbeWarning();
}

public func run() -> i32
{
    comptime const p1 = Probe[i32].Ready;
    comptime const p2 = Probe[i64].Ready;
    return if (p1 && p2) 2 else 0;
}
)ink");
            ASSERT_TRUE(Mod);
            ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
            EXPECT_EQ(Harness.countDiagnostic(core::DiagnosticKind::SemaUserCompileWarning), 2U) << Harness.dumpDiagnostics();
        }

        // 3. Candidate-private warning (#[deprecated]) on a losing overload candidate is discarded, while a normal direct request still emits it and retains read dependencies.
        {
            BuiltinSemaTestHarness Harness;
            const auto Mod = Harness.addSourceModule("app", R"ink(
template[T: type] where (false)
#[deprecated("losing-candidate")]
func pick(x: T) -> i32
{
    _ = x;
    return 1;
}

func pick(x: i32) -> i32
{
    return x + 1;
}

#[deprecated("direct-call")]
func oldDirect() -> i32 { return 3; }

public func run() -> i32
{
    return pick(4) + oldDirect();
}
)ink");
            ASSERT_TRUE(Mod);
            ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
            const auto Messages = Harness.dumpDiagnostics();
            EXPECT_EQ(Harness.countDiagnostic(core::DiagnosticKind::SemaWarnDeprecatedUse), 1U) << Messages;
            EXPECT_FALSE(Messages.contains("losing-candidate")) << Messages;
            EXPECT_TRUE(Messages.contains("direct-call")) << Messages;
        }
    }
} // namespace ink::sema::test
