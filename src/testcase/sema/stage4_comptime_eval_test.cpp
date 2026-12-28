#include "sema_test_helpers.h"

#include "ink/core/diagnostic/diagnostic.h"
#include "ink/core/numeric/integer_bits.h"
#include "ink/core/support/macro_utils.h"
#include "ink/hir/hir_builder.h"
#include "ink/sema/comptime/comptime_alloc_table.h"
#include "ink/sema/comptime/comptime_evaluator.h"
#include "ink/sema/comptime/comptime_value.h"
#include "ink/sema/comptime/sandbox_file_reader.h"
#include "ink/sema/comptime/value_materializer.h"
#include "ink/sema/query/query_engine.h"

#include <array>
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace ink::sema::test
{
    namespace
    {
        struct ScopedTempDir final
        {
                std::filesystem::path Root;

                explicit ScopedTempDir(std::string_view Prefix)
                {
                    static std::atomic<std::uint64_t> Counter{0U};
                    const auto Id = Counter.fetch_add(1U, std::memory_order_relaxed);
                    std::error_code Ec;
                    Root = std::filesystem::temp_directory_path(Ec) / (std::string(Prefix) + "_" + std::to_string(Id));
                    std::filesystem::remove_all(Root, Ec);
                    std::filesystem::create_directories(Root, Ec);
                }

                ~ScopedTempDir()
                {
                    std::error_code Ec;
                    std::filesystem::remove_all(Root, Ec);
                }

                void writeBytes(const std::filesystem::path& Rel, std::span<const std::uint8_t> Data) const
                {
                    const auto Full = Root / Rel;
                    std::error_code Ec;
                    std::filesystem::create_directories(Full.parent_path(), Ec);
                    std::ofstream Out(Full, std::ios::binary | std::ios::trunc);
                    Out.write(reinterpret_cast<const char*>(Data.data()), static_cast<std::streamsize>(Data.size()));
                }

                void writeText(const std::filesystem::path& Rel, std::string_view Text) const
                {
                    writeBytes(Rel, std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(Text.data()), Text.size()));
                }
        };

        std::optional<std::int64_t> readComptimeI32(const BuiltinSemaTestHarness& Harness, ModuleId Mod, std::string_view Name)
        {
            const auto Def = Harness.findDecl(Mod, Name);
            INK_RETURN_IF(!Def, std::nullopt);
            const auto ValId = Harness.Session->findComptimeConstVal(*Def, nullptr);
            INK_RETURN_IF(!ValId, std::nullopt);
            const auto& Val = Harness.Session->constValPool().get(*ValId);
            INK_RETURN_IF(Val.Kind != ComptimeValueKind::SignedInt, std::nullopt);
            return Val.intValue().tryGetInt64();
        }
    } // namespace

    // Raw, pooled and materialized evaluation share frame teardown and leave the next invocation independent of the previous result.
    TEST(Stage4ComptimeEvalTest, SharesExpressionFrameLifecycle)
    {
        BuiltinSemaTestHarness Harness;
        auto& Session = *Harness.Session;
        hir::HirBuilder Builder(Session.hirArena(), Session.typeTable());
        ComptimeEvaluator Evaluator(Session);
        const auto Ty = Session.typeTable().builtinString();
        Builder.beginFunction({.Signature = {.ReturnType = Ty}});
        const auto Id = Session.constValPool().intern(ComptimeValue::makeString(Ty, "three"));
        const auto* Expr = Builder.buildConstVal(Id, Ty, hir::PlaceCategory::Rvalue, {});
        const auto Raw = Evaluator.evaluateExpr(nullptr, Expr);
        ASSERT_TRUE(Raw);
        ASSERT_TRUE(std::holds_alternative<ComptimeValue>(*Raw));
        EXPECT_EQ(std::get<ComptimeValue>(*Raw).stringValue(), "three");
        const auto Pooled = Evaluator.evaluateExprToConstVal(nullptr, Expr, Ty, {}, {});
        ASSERT_TRUE(Pooled);
        EXPECT_EQ(Session.constValPool().get(*Pooled).stringValue(), "three");
        bool Diagnosed = true;
        const auto Stored = Evaluator.evaluateAndMaterialize(nullptr, Expr, Ty, MaterializeTargetKind::ReadonlyShared, {}, {}, {}, &Diagnosed);
        ASSERT_TRUE(Stored) << Harness.dumpDiagnostics();
        EXPECT_FALSE(Diagnosed);
        EXPECT_EQ(Session.constValPool().get(*Stored).stringValue(), "three");
        EXPECT_TRUE(Evaluator.evaluateExprToConstVal(nullptr, Expr, Ty, {}, {}));
        Builder.abandonDraft();
    }

    // Stage 4.1: ComptimeEvaluator executes regular Ink functions, recursion, loops, switch, defer, structs, virtual dispatch, and closures consistently across comptime const, comptime(...), array lengths, and Stage 1 attribute arguments.
    TEST(Stage4ComptimeEvalTest, EvaluatesFunctionsControlFlowVirtualDispatchAndAttributeArgs)
    {
        BuiltinSemaTestHarness Harness;
        const auto Mod = Harness.addSourceModule("app", R"ink(
#[align(calcAlign())]
struct AlignedBox {
    var v: i32;
}

#[deprecated(makeDeprecationMsg())]
func legacyApi() -> i32 {
    return 1;
}

func calcAlign() -> usize {
    var a: usize = 1;
    var i: i32 = 0;
    while (i < 4) {
        a = a * 2;
        i += 1;
    }
    return a;
}

func makeDeprecationMsg() -> string {
    return "use newApi";
}

func fact(n: i32) -> i32 {
    if (n <= 1) {
        return 1;
    }
    return n * fact(n - 1);
}

func loopWithDeferAndSwitch(limit: i32) -> i32 {
    var sum: i32 = 0;
    var drops: i32 = 0;
    for (var i: i32 = 0; i < limit; i += 1) {
        defer { drops += 1; }
        switch (i) {
        case 0: { sum += 10; }
        case 1: { sum += 20; }
        case 2: { break; }
        default: { sum += 100; }
        }
        if (i == 2) {
            break;
        }
    }
    return sum * 10 + drops;
}

class Base {
    #[virtual] public func score(&const self) -> i32 {
        return 10;
    }
}

class Derived : Base {
    #[override] public func score(&const self) -> i32 {
        return 42;
    }
}

func evalVirtual() -> i32 {
    const d = Derived();
    const b: &const Base = d;
    return b.score();
}

func evalClosure(base: i32) -> i32 {
    const add = lambda[base](x: i32) -> i32 {
        return base + x;
    };
    return add(7);
}

comptime const FACT5: i32 = fact(5);
comptime const LOOP_RES: i32 = loopWithDeferAndSwitch(5);
comptime const VIRT_RES: i32 = evalVirtual();
comptime const CLOS_RES: i32 = evalClosure(35);

func useInlineAndArrayLen() -> i32 {
    const arr: array[i32, calcAlign()] = [0; 16];
    const inlineVal: i32 = comptime(fact(4) + evalClosure(6));
    comptime const localSum: i32 = fact(3) + 1;
    return inlineVal + localSum + arr[0];
}
)ink");
        ASSERT_TRUE(Mod) << Harness.dumpDiagnostics();
        ASSERT_TRUE(Harness.ParsedUnits.back().Succeeded) << Harness.dumpDiagnostics();
        const auto Output = Harness.compile();
        ASSERT_TRUE(Output.Succeeded) << Harness.dumpDiagnostics();

        EXPECT_EQ(readComptimeI32(Harness, *Mod, "FACT5"), 120);
        // i=0 (+10, drop=1), i=1 (+20, drop=2), i=2 (switch break, then if break, drop=3) => sum=30, drops=3 => 303
        EXPECT_EQ(readComptimeI32(Harness, *Mod, "LOOP_RES"), 303);
        EXPECT_EQ(readComptimeI32(Harness, *Mod, "VIRT_RES"), 42);
        EXPECT_EQ(readComptimeI32(Harness, *Mod, "CLOS_RES"), 42);

        const auto BoxDef = Harness.findDecl(*Mod, "AlignedBox");
        ASSERT_TRUE(BoxDef);
        const auto BoxType = Harness.Session->typeTable().findNominal(*BoxDef);
        ASSERT_TRUE(BoxType);
        const auto* BoxLayout = Harness.Session->layoutTable().findLayout(*BoxType);
        ASSERT_NE(BoxLayout, nullptr);
        EXPECT_EQ(BoxLayout->ByteAlign, 16U);

        const auto LegacyDef = Harness.findDecl(*Mod, "legacyApi");
        ASSERT_TRUE(LegacyDef);
        const auto* LegacyAttrs = Harness.Session->findDecodedHeaderAttrs(*LegacyDef);
        ASSERT_NE(LegacyAttrs, nullptr);
        EXPECT_TRUE(LegacyAttrs->IsDeprecated);
        EXPECT_EQ(LegacyAttrs->DeprecatedMessage, "use newApi");
    }

    // Stage 4.1: Callable eligibility is checked after target resolution and before body lookup; untaken branches and address-of succeed while live calls to linkImport, C-ABI, or async functions fail with INK-S0902 / INK-S0901.
    TEST(Stage4ComptimeEvalTest, EnforcesCallableEligibilityGate)
    {
        {
            BuiltinSemaTestHarness Harness;
            const auto Mod = Harness.addSourceModule("app", R"ink(
#[linkImport]
#[abi("C")]
func extFn(x: i32) -> i32;

#[abi("C")]
func cFn(x: i32) -> i32 {
    return x + 1;
}

func probe(take: bool) -> i32 {
    if (take) {
        return extFn(1) + cFn(2);
    }
    const p = extFn;
    const q = cFn;
    if (p != nullptr && q != nullptr) {
        return 7;
    }
    return 0;
}

comptime const OK: i32 = probe(false);
)ink");
            ASSERT_TRUE(Mod) << Harness.dumpDiagnostics();
            ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
            EXPECT_EQ(readComptimeI32(Harness, *Mod, "OK"), 7);
        }

        expectSourceDiagnostic(R"ink(
#[linkImport]
#[abi("C")]
func extFn(x: i32) -> i32;
comptime const BAD: i32 = extFn(1);
)ink",
                               core::DiagnosticKind::SemaComptimeLinkImportAccess);

        expectSourceDiagnostic(R"ink(
#[abi("C")]
func cFn(x: i32) -> i32 {
    return x + 1;
}
comptime const BAD: i32 = cFn(1);
)ink",
                               core::DiagnosticKind::SemaComptimeForbiddenOperation);
    }

    // Stage 4.1: SelfNode verifies identical final object address and single drop across normal local, conditional, field, and by-value parameter construction without calling a user global allocator.
    TEST(Stage4ComptimeEvalTest, SelfNodeAddressStabilityAndSingleDrop)
    {
        BuiltinSemaTestHarness Harness;
        const auto Mod = Harness.addSourceModule("app", R"ink(
struct Tracked {
    var ctorAddr: *const Tracked;
    var dropCount: *i32;
    var addrMatch: *i32;

    func __construct__(&self, drops: *i32, matches: *i32) -> void {
        self.ctorAddr = nullptr;
        self.dropCount = drops;
        self.addrMatch = matches;
    }

    func __init__(&self) -> void {
        self.ctorAddr = addrOf(self);
    }

    func __deinit__(&self) -> void {
        *self.dropCount += 1;
        if (self.ctorAddr == addrOf(self)) {
            *self.addrMatch += 1;
        }
    }
}

struct Holder {
    var inner: Tracked;

    func __construct__(&self, drops: *i32, matches: *i32) -> void {
        self.inner = Tracked(drops, matches);
    }
}

func takeByValue(x: Tracked) -> i32 {
    if (x.ctorAddr == addrOf(x)) {
        return 1;
    }
    return 0;
}

func makeTracked(drops: *i32, matches: *i32) -> Tracked {
    return Tracked(drops, matches);
}

func verifyAll() -> i32 {
    var drops: i32 = 0;
    var matches: i32 = 0;
    var paramOk: i32 = 0;
    {
        const a = makeTracked(addrOf(drops), addrOf(matches));
        if (a.ctorAddr != addrOf(a)) {
            return -1;
        }
        const b = if (true) makeTracked(addrOf(drops), addrOf(matches)) else makeTracked(addrOf(drops), addrOf(matches));
        if (b.ctorAddr != addrOf(b)) {
            return -2;
        }
        const h = Holder(addrOf(drops), addrOf(matches));
        if (h.inner.ctorAddr != addrOf(h.inner)) {
            return -3;
        }
        paramOk = takeByValue(makeTracked(addrOf(drops), addrOf(matches)));
    }
    if (paramOk != 1) {
        return -4;
    }
    // 4 objects constructed (a, b, h.inner, param), each dropped once at its final address.
    return drops * 10 + matches;
}

comptime const RES: i32 = verifyAll();
)ink");
        ASSERT_TRUE(Mod) << Harness.dumpDiagnostics();
        ASSERT_TRUE(Harness.ParsedUnits.back().Succeeded) << Harness.dumpDiagnostics();
        ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        EXPECT_EQ(readComptimeI32(Harness, *Mod, "RES"), 44);
    }

    // Stage 4.1: ComptimeEvaluator re-runs Stage 2 [v; N] repeat semantics for N=0, 1, 2, distinguishing [sideEffect(); 0] from [] and comparing lvalue, rvalue, by-value push, and readonly borrow source identity, eval, copy, and drop counts and order.
    TEST(Stage4ComptimeEvalTest, RepeatSemanticsMatchesStage2ExecutionContract)
    {
        BuiltinSemaTestHarness Harness;
        const auto Mod = Harness.addSourceModule("app", R"ink(
struct Log {
    var nextId: i32;
    var evals: i32;
    var copies: i32;
    var drops: i32;
    var trace: i32;
}

struct Mark {
    var id: i32;
    var log: *Log;

    func __construct__(&self, log: *Log) -> void {
        log->nextId += 1;
        self.id = log->nextId;
        self.log = log;
        log->evals += 1;
        log->trace = log->trace * 10 + 1;
    }

    func __copy__(&const self) -> Mark {
        self.log->copies += 1;
        self.log->trace = self.log->trace * 10 + 2;
        return Mark(self.id, self.log);
    }

    func __construct__(&self, copiedId: i32, log: *Log) -> void {
        self.id = copiedId;
        self.log = log;
    }

    func __deinit__(&self) -> void {
        self.log->drops += 1;
        self.log->trace = self.log->trace * 10 + 3;
    }
}

func makeMark(log: *Log) -> Mark {
    return Mark(log);
}

func acceptValue(m: Mark) -> i32 {
    return m.id;
}

func borrowReadonly(m: &const Mark) -> i32 {
    return m.id;
}

func testEmptyVsZeroSideEffect() -> i32 {
    var logEmpty = Log(0, 0, 0, 0, 0);
    {
        const e: array[Mark, 0] = [];
    }
    var logZero = Log(0, 0, 0, 0, 0);
    {
        const z: array[Mark, 0] = [makeMark(addrOf(logZero)); 0];
    }
    if (logEmpty.evals != 0 || logEmpty.copies != 0 || logEmpty.drops != 0) {
        return -1;
    }
    // [sideEffect(); 0]: evaluates rvalue once, copies 0 times, drops temp once -> trace 13.
    if (logZero.evals != 1 || logZero.copies != 0 || logZero.drops != 1 || logZero.trace != 13) {
        return -2;
    }
    return 1;
}

func testLvalueRepeats() -> i32 {
    // N = 0: lvalue untouched (0 copies, 0 extra drops; only v drops at exit)
    var l0 = Log(0, 0, 0, 0, 0);
    {
        const v = Mark(addrOf(l0));
        const a: array[Mark, 0] = [v; 0];
    }
    if (l0.evals != 1 || l0.copies != 0 || l0.drops != 1) {
        return -10;
    }
    // N = 1: 1 copy of v, then array[0] drops, then v drops -> evals=1, copies=1, drops=2, trace=1233
    var l1 = Log(0, 0, 0, 0, 0);
    {
        const v = Mark(addrOf(l1));
        const a = [v; 1];
        if (a[0].id != v.id) {
            return -11;
        }
    }
    if (l1.evals != 1 || l1.copies != 1 || l1.drops != 2 || l1.trace != 1233) {
        return -12;
    }
    // N = 2: 2 copies of v, then 2 element drops, then v drop -> evals=1, copies=2, drops=3, trace=122333
    var l2 = Log(0, 0, 0, 0, 0);
    {
        const v = Mark(addrOf(l2));
        const a = [v; 2];
        if (a[0].id != v.id || a[1].id != v.id) {
            return -13;
        }
    }
    if (l2.evals != 1 || l2.copies != 2 || l2.drops != 3 || l2.trace != 122333) {
        return -14;
    }
    return 1;
}

func testRvalueRepeats() -> i32 {
    // N = 1 rvalue: constructed directly in place -> 1 eval, 0 copies, 1 drop, trace=13
    var r1 = Log(0, 0, 0, 0, 0);
    {
        const a = [makeMark(addrOf(r1)); 1];
        if (a[0].id != 1) {
            return -20;
        }
    }
    if (r1.evals != 1 || r1.copies != 0 || r1.drops != 1 || r1.trace != 13) {
        return -21;
    }
    // N = 2 rvalue: 1 eval into single source, 2 copies (never moving last copy), source drop then 2 elem drops -> trace=122333
    var r2 = Log(0, 0, 0, 0, 0);
    {
        const a = [makeMark(addrOf(r2)); 2];
        if (a[0].id != 1 || a[1].id != 1) {
            return -22;
        }
    }
    if (r2.evals != 1 || r2.copies != 2 || r2.drops != 3 || r2.trace != 122333) {
        return -23;
    }
    return 1;
}

func testPushAndBorrow() -> i32 {
    var lPush = Log(0, 0, 0, 0, 0);
    {
        const v = Mark(addrOf(lPush));
        const a = [v; 2];
        const sum = acceptValue(a[0]) + borrowReadonly(a[1]);
        if (sum != 2) {
            return -30;
        }
    }
    // v(1), a[0]=copy(1), a[1]=copy(1), acceptValue arg=copy(1) + drop, borrowReadonly=0 copies, then a[1], a[0], v drop -> evals=1, copies=3, drops=4
    if (lPush.evals != 1 || lPush.copies != 3 || lPush.drops != 4) {
        return -31;
    }
    return 1;
}

comptime const R_ZERO: i32 = testEmptyVsZeroSideEffect();
comptime const R_LVAL: i32 = testLvalueRepeats();
comptime const R_RVAL: i32 = testRvalueRepeats();
comptime const R_PUSH: i32 = testPushAndBorrow();
)ink");
        ASSERT_TRUE(Mod) << Harness.dumpDiagnostics();
        ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        EXPECT_EQ(readComptimeI32(Harness, *Mod, "R_ZERO"), 1);
        EXPECT_EQ(readComptimeI32(Harness, *Mod, "R_LVAL"), 1);
        EXPECT_EQ(readComptimeI32(Harness, *Mod, "R_RVAL"), 1);
        EXPECT_EQ(readComptimeI32(Harness, *Mod, "R_PUSH"), 1);
    }

    // Stage 4.1: ComptimeAllocTable enforces uninit read, double drop, inactive union, overwrite, readonly mutation, dangling borrow, padding read, double/mismatched free, heap leaks, budgets, and synthetic >4GiB array prechecks without real giant allocation.
    TEST(Stage4ComptimeEvalTest, AllocTableEnforcesLifetimeSafetyAndBudgets)
    {
        BuiltinSemaTestHarness Harness;
        const auto Mod = Harness.addSourceModule("app", R"ink(
struct Padded {
    var a: u8;
    var b: u32;
}
union U {
    var i: i32;
    var f: f32;
}
struct NonTrivial {
    var x: i32;
    func __deinit__(&self) -> void {}
}
)ink");
        ASSERT_TRUE(Mod);
        ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        auto& Session = *Harness.Session;
        auto& Types = Session.typeTable();
        auto& Layouts = Session.layoutTable();
        const auto U8 = Types.builtinInt(8U, hir::Signedness::Unsigned);
        const auto I32 = Types.builtinInt(32U, hir::Signedness::Signed);
        const auto PaddedTy = *Types.findNominal(*Harness.findDecl(*Mod, "Padded"));
        const auto UnionTy = *Types.findNominal(*Harness.findDecl(*Mod, "U"));
        const auto NonTrivTy = *Types.findNominal(*Harness.findDecl(*Mod, "NonTrivial"));

        ComptimeAllocTable Ledger(Types, Layouts, 1024U, 4U);
        const auto LocalA = Ledger.allocateLocalSlot(I32, false, {}, {});
        const ConstPtrVal PtrA = Ledger.makeRootPtr(LocalA, false);
        // Uninitialized read -> INK-S0910
        const auto UninitRead = Ledger.readAt(PtrA, I32, Session.constValPool(), {}, {});
        ASSERT_FALSE(UninitRead.has_value());
        ink::test::expectDiagnostic(UninitRead.error(), core::DiagnosticKind::SemaComptimeReadUninitializedSlot);

        ASSERT_FALSE(Ledger.writeAt(PtrA, ComptimeValue::makeSignedInt(I32, *core::IntegerBits::fromSigned(32U, 99)), false, {}, {}).has_value());
        // Readonly mutation -> INK-S0915
        ASSERT_FALSE(Ledger.setNodeReadonly(PtrA, true, {}, {}).has_value());
        const auto RoWrite = Ledger.writeAt(PtrA, ComptimeValue::makeSignedInt(I32, *core::IntegerBits::fromSigned(32U, 100)), false, {}, {});
        ASSERT_TRUE(RoWrite.has_value());
        ink::test::expectDiagnostic(*RoWrite, core::DiagnosticKind::SemaComptimeReadonlyMutation);
        ASSERT_FALSE(Ledger.setNodeReadonly(PtrA, false, {}, {}).has_value());

        // Double drop -> INK-S0911
        ASSERT_FALSE(Ledger.markSlotDeinited(PtrA, SlotEndKind::ExplicitDrop, {}, {}).has_value());
        const auto DoubleDrop = Ledger.markSlotDeinited(PtrA, SlotEndKind::ExplicitDrop, {}, {});
        ASSERT_TRUE(DoubleDrop.has_value());
        ink::test::expectDiagnostic(*DoubleDrop, core::DiagnosticKind::SemaComptimeInvalidDrop);

        // Dangling borrow after release -> INK-S0916, and double local release -> INK-S9904.
        ASSERT_FALSE(Ledger.releaseLocalSlot(LocalA, {}, {}).has_value());
        const auto Dangling = Ledger.validateBorrowChain(PtrA, {}, {});
        ASSERT_TRUE(Dangling.has_value());
        ink::test::expectDiagnostic(*Dangling, core::DiagnosticKind::SemaComptimeDanglingBorrow);
        const auto DoubleRelease = Ledger.releaseLocalSlot(LocalA, {}, {});
        ASSERT_TRUE(DoubleRelease.has_value());
        ink::test::expectDiagnostic(*DoubleRelease, core::DiagnosticKind::SemaIceComptimeLedgerCorruption);

        // Inactive union field read -> INK-S0912
        const auto UnionSlot = Ledger.allocateLocalSlot(UnionTy, false, {}, {});
        const ConstPtrVal UPtr = Ledger.makeRootPtr(UnionSlot, false);
        const auto F0 = Ledger.projectField(UPtr, UnionTy, 0U, I32, false, true, {}, {});
        ASSERT_TRUE(F0.has_value());
        ASSERT_FALSE(Ledger.writeAt(*F0, ComptimeValue::makeSignedInt(I32, *core::IntegerBits::fromSigned(32U, 7)), true, {}, {}).has_value());
        const auto F1 = Ledger.projectField(UPtr, UnionTy, 1U, Types.lookupBuiltin("f32"), true, false, {}, {});
        ASSERT_FALSE(F1.has_value());
        ink::test::expectDiagnostic(F1.error(), core::DiagnosticKind::SemaComptimeInactiveUnionField);
        ASSERT_FALSE(Ledger.releaseLocalSlot(UnionSlot, {}, {}).has_value());

        // Invalid overwrite of live non-trivial object -> INK-S0913
        const auto NtSlot = Ledger.allocateLocalSlot(NonTrivTy, false, {}, {});
        const ConstPtrVal NtPtr = Ledger.makeRootPtr(NtSlot, false);
        const ComptimeValue NtVal = ComptimeValue::makeAggregate(NonTrivTy, {ComptimeValue::makeSignedInt(I32, *core::IntegerBits::fromSigned(32U, 1))});
        ASSERT_FALSE(Ledger.writeAt(NtPtr, NtVal, false, {}, {}).has_value());
        const auto Overwrite = Ledger.writeAtPlacement(NtPtr, NtVal, false, {}, {});
        ASSERT_TRUE(Overwrite.has_value());
        ink::test::expectDiagnostic(*Overwrite, core::DiagnosticKind::SemaComptimeInvalidOverwrite);
        ASSERT_FALSE(Ledger.releaseLocalSlot(NtSlot, {}, {}).has_value());

        // Padding stepping: raw byte offset across padding is legal, reading padding byte fails INK-S0905.
        const auto PadSlot = Ledger.allocateLocalSlot(PaddedTy, false, {}, {});
        const ConstPtrVal PadPtr = Ledger.makeRootPtr(PadSlot, false);
        const ComptimeValue PadVal = ComptimeValue::makeAggregate(PaddedTy, {ComptimeValue::makeUnsignedInt(U8, *core::IntegerBits::fromUnsigned(8U, 0xABU)), ComptimeValue::makeUnsignedInt(Types.builtinInt(32U, hir::Signedness::Unsigned), *core::IntegerBits::fromUnsigned(32U, 0x11223344U))});
        ASSERT_FALSE(Ledger.writeAt(PadPtr, PadVal, false, {}, {}).has_value());
        const auto StepPad = Ledger.stepPointer(PadPtr, U8, 1, {}, {});
        ASSERT_TRUE(StepPad.has_value());
        const auto PadRead = Ledger.readAt(*StepPad, U8, Session.constValPool(), {}, {});
        ASSERT_FALSE(PadRead.has_value());
        ink::test::expectDiagnostic(PadRead.error(), core::DiagnosticKind::SemaComptimePtrOutOfBounds);
        const auto StepB = Ledger.stepPointer(PadPtr, U8, 4, {}, {});
        ASSERT_TRUE(StepB.has_value());
        const auto BRead = Ledger.readAt(*StepB, U8, Session.constValPool(), {}, {});
        ASSERT_TRUE(BRead.has_value());
        EXPECT_EQ(BRead->intValue().tryGetUInt64(), 0x44U);
        ASSERT_FALSE(Ledger.releaseLocalSlot(PadSlot, {}, {}).has_value());

        // Heap budgets (exact limit vs limit+1), double/mismatched free (INK-S0914), invalid buffer take (INK-S0935), and leak check (INK-S0924).
        const auto Epoch = Ledger.markEvaluationEpoch();
        const auto H1 = Ledger.allocateHeapBlock(ComptimeAllocKind::RawBuffer, I32, 4U, {}, {});
        ASSERT_TRUE(H1.has_value());
        // Invalid buffer element take on truncated buffer length (2 != capacity 4) -> INK-S0935.
        const auto BadTake = Ledger.takeBufferElement(Ledger.makeRootPtr(*H1, false), 2U, 0U, I32, {}, {});
        ASSERT_FALSE(BadTake.has_value());
        ink::test::expectDiagnostic(BadTake.error(), core::DiagnosticKind::SemaComptimeInvalidBufferTake);
        // Mismatched free kind -> INK-S0914
        const auto BadKind = Ledger.freeHeapBlock(*H1, ComptimeAllocKind::SingleObject, {}, {});
        ASSERT_TRUE(BadKind.has_value());
        ink::test::expectDiagnostic(*BadKind, core::DiagnosticKind::SemaComptimeInvalidHeapFree);
        // Unfreed heap block -> INK-S0924
        const auto Leak = Ledger.verifyNoUnfreedHeapBlocks(Epoch, {});
        ASSERT_TRUE(Leak.has_value());
        ink::test::expectDiagnostic(*Leak, core::DiagnosticKind::SemaComptimeHeapLeak);
        // Correct free then double free -> INK-S0914
        ASSERT_FALSE(Ledger.freeHeapBlock(*H1, ComptimeAllocKind::RawBuffer, {}, {}).has_value());
        const auto DoubleFree = Ledger.freeHeapBlock(*H1, ComptimeAllocKind::RawBuffer, {}, {});
        ASSERT_TRUE(DoubleFree.has_value());
        ink::test::expectDiagnostic(*DoubleFree, core::DiagnosticKind::SemaComptimeInvalidHeapFree);
        // Exceeding MaxHeapBytes (1024) -> INK-S0922
        const auto TooBigBytes = Ledger.allocateHeapBlock(ComptimeAllocKind::RawBuffer, U8, 1025U, {}, {});
        ASSERT_FALSE(TooBigBytes.has_value());
        ink::test::expectDiagnostic(TooBigBytes.error(), core::DiagnosticKind::SemaComptimeHeapBytesExceeded);
        // Exceeding MaxHeapSlots (4) with comptime-only logical-slot type -> INK-S0923
        const auto MetaTy = Types.builtinMetaType();
        std::vector<std::uint32_t> Four;
        for (int I = 0; I < 4; ++I)
        {
            const auto B = Ledger.allocateHeapBlock(ComptimeAllocKind::SingleObject, MetaTy, 1U, {}, {});
            ASSERT_TRUE(B.has_value());
            Four.push_back(*B);
        }
        const auto Fifth = Ledger.allocateHeapBlock(ComptimeAllocKind::SingleObject, MetaTy, 1U, {}, {});
        ASSERT_FALSE(Fifth.has_value());
        ink::test::expectDiagnostic(Fifth.error(), core::DiagnosticKind::SemaComptimeHeapSlotsExceeded);
        for (const auto Id : Four)
        {
            ASSERT_FALSE(Ledger.freeHeapBlock(Id, ComptimeAllocKind::SingleObject, {}, {}).has_value());
        }

        // Synthetic huge array[u8, 4294967297] sparse indexing at 4294967296 without allocating 4 GiB.
        const auto HugeArrayTy = Types.internArray(U8, 4294967297ULL);
        Session.storeComputedLayout({.Type = HugeArrayTy, .ByteSize = 4294967297ULL, .ByteAlign = 1U, .RequiredAlign = 1U});
        ComptimeAllocTable SparseLedger(Types, Layouts, 64ULL * 1024ULL * 1024ULL, 1024U);
        const auto HugeSlot = SparseLedger.allocateLocalSlot(HugeArrayTy, false, {}, {});
        const ConstPtrVal HugePtr = SparseLedger.makeRootPtr(HugeSlot, false);
        const auto LastElem = SparseLedger.projectIndex(HugePtr, HugeArrayTy, 4294967296ULL, 4294967297ULL, false, false, {}, {});
        ASSERT_TRUE(LastElem.has_value());
        ASSERT_FALSE(SparseLedger.writeAt(*LastElem, ComptimeValue::makeUnsignedInt(U8, *core::IntegerBits::fromUnsigned(8U, 0x5AU)), false, {}, {}).has_value());
        const auto ReadBack = SparseLedger.readAt(*LastElem, U8, Session.constValPool(), {}, {});
        ASSERT_TRUE(ReadBack.has_value());
        EXPECT_EQ(ReadBack->intValue().tryGetUInt64(), 0x5AU);
        ASSERT_FALSE(SparseLedger.releaseLocalSlot(HugeSlot, {}, {}).has_value());
    }

    // Stage 4.1: ComptimeEvaluator enforces step and recursion budgets at exact limit vs limit+1, and rejects inactive unions on materialization (INK-S0934).
    TEST(Stage4ComptimeEvalTest, EnforcesStepAndCallDepthBudgetsAndUnionMaterialization)
    {
        {
            core::SemaConfigLimits Limits;
            Limits.ComptimeMaxCallDepth = 4U;
            BuiltinSemaTestHarness Harness(Limits);
            const auto Mod = Harness.addSourceModule("app", R"ink(
func rec(n: i32) -> i32 {
    if (n <= 0) {
        return 0;
    }
    return 1 + rec(n - 1);
}
comptime const OK_DEPTH: i32 = rec(3);
)ink");
            ASSERT_TRUE(Mod);
            ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
            EXPECT_EQ(readComptimeI32(Harness, *Mod, "OK_DEPTH"), 3);
        }

        {
            core::SemaConfigLimits Limits;
            Limits.ComptimeMaxCallDepth = 4U;
            BuiltinSemaTestHarness Harness(Limits);
            const auto Mod = Harness.addSourceModule("app", R"ink(
func rec(n: i32) -> i32 {
    if (n <= 0) {
        return 0;
    }
    return 1 + rec(n - 1);
}
comptime const BAD_DEPTH: i32 = rec(10);
)ink");
            ASSERT_TRUE(Mod);
            EXPECT_FALSE(Harness.compile().Succeeded);
            EXPECT_TRUE(Harness.hasDiagnostic(core::DiagnosticKind::SemaComptimeCallDepthExceeded)) << Harness.dumpDiagnostics();
        }

        {
            core::SemaConfigLimits Limits;
            Limits.ComptimeMaxSteps = 20U;
            BuiltinSemaTestHarness Harness(Limits);
            const auto Mod = Harness.addSourceModule("app", R"ink(
func spin() -> i32 {
    var i: i32 = 0;
    while (i < 100) {
        i += 1;
    }
    return i;
}
comptime const BAD_STEPS: i32 = spin();
)ink");
            ASSERT_TRUE(Mod);
            EXPECT_FALSE(Harness.compile().Succeeded);
            EXPECT_TRUE(Harness.hasDiagnostic(core::DiagnosticKind::SemaComptimeStepLimitExceeded)) << Harness.dumpDiagnostics();
        }

        // Inactive union materialization -> INK-S0934; active union succeeds.
        {
            BuiltinSemaTestHarness Harness;
            const auto Mod = Harness.addSourceModule("app", "union U { var a: i32; var b: f32; }");
            ASSERT_TRUE(Mod);
            ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
            auto& Session = *Harness.Session;
            const auto UnionTy = *Session.typeTable().findNominal(*Harness.findDecl(*Mod, "U"));
            ValueMaterializer Mat(Session);
            const ComptimeValue Active = ComptimeValue::makeUnion(UnionTy, 0U, ComptimeValue::makeSignedInt(Session.typeTable().builtinInt(32U, hir::Signedness::Signed), *core::IntegerBits::fromSigned(32U, 12)));
            EXPECT_TRUE(Mat.materializeToRuntimeConst(Active, UnionTy, MaterializeTargetKind::OwnedTargetSlot, {}, {}).has_value());
            const ComptimeValue Inactive = ComptimeValue::makeUninitialized(UnionTy);
            EXPECT_FALSE(Mat.materializeToRuntimeConst(Inactive, UnionTy, MaterializeTargetKind::OwnedTargetSlot, {}, {}).has_value());
            EXPECT_TRUE(Harness.hasDiagnostic(core::DiagnosticKind::SemaMaterializeInactiveUnion)) << Harness.dumpDiagnostics();
        }
    }

    // Stage 4.1: SandboxFileReader enforces dual-package permissions, root containment, UTF-8 vs raw bytes (missing, empty, 0xFF, modified, permission revoked), and records QueryEngine dependencies for invalidation.
    TEST(Stage4ComptimeEvalTest, SandboxFileReaderPermissionsValidationAndInvalidation)
    {
        ScopedTempDir Tmp("ink_stage4_sandbox");
        const auto PkgRoot = Tmp.Root / "pkg";
        const auto Outside = Tmp.Root / "secret.txt";
        Tmp.writeText("secret.txt", "outside");
        Tmp.writeText("pkg/src/main.ink", "const x = 1;");

        SemaSessionOptions Opts;
        Opts.CurrentPackageName = "app";
        Opts.PackageRootDir = PkgRoot.string();
        Opts.PackageResourceRoots.emplace("app", PkgRoot.string());
        SemaTestHarness Harness(makeTestTarget(), std::move(Opts));
        const auto SrcPath = (PkgRoot / "src/main.ink").string();
        const auto Added = Harness.Sources.tryAddSource(SrcPath, "const x = 1;");
        ASSERT_TRUE(Added.has_value());
        const auto Mod = Harness.Session->registerSourceModule("app", "app", SrcPath, false, *Added, nullptr);
        ASSERT_TRUE(Mod.has_value());

        auto& Reader = Harness.Session->sandboxFileReader();

        // Absolute path without AllowComptimeAbsIo -> INK-S0930.
        const auto AbsErr = Reader.readUtf8File(Outside.string(), *Mod, *Mod, *Added, {});
        ASSERT_FALSE(AbsErr.has_value());
        ink::test::expectDiagnostic(AbsErr.error(), core::DiagnosticKind::SemaSandboxAbsolutePathDenied);

        // Parent escape outside package root without AllowComptimeOutsideIo -> INK-S0931.
        const auto EscErr = Reader.readUtf8File("../../secret.txt", *Mod, *Mod, *Added, {});
        ASSERT_FALSE(EscErr.has_value());
        ink::test::expectDiagnostic(EscErr.error(), core::DiagnosticKind::SemaSandboxOutsidePackageDenied);

        // Missing file inside package root -> recoverable std::nullopt, dependency recorded!
        const QueryKey TestKey = QueryKey::makeDecl(QueryKind::ComptimeConstEval, hir::DefId{Mod->Index, 1U});
        {
            QueryGuard Guard(Harness.Session->queryEngine(), TestKey, *Added, {});
            const auto Missing = Reader.readUtf8File("../res/data.bin", *Mod, *Mod, *Added, {});
            ASSERT_TRUE(Missing.has_value());
            EXPECT_FALSE(Missing->has_value());
            static_cast<void>(Guard.finish(QueryOutcome::Success));
        }
        EXPECT_FALSE(Reader.recordedDeps(*Mod).empty());
        auto& Queries = Harness.Session->queryEngine();
        ASSERT_EQ(Queries.fileReadsOf(TestKey).size(), 1U);
        std::size_t Recomputations = 0;
        std::optional<std::string> Cached;
        const auto Request = [&]()
        {
            return runQuery(Queries, TestKey, *Added, {}, [&]()
                            {
                                return Cached;
                            },
                            [&]()
                            {
                                ++Recomputations;
                                const auto Current = Reader.readUtf8File("../res/data.bin", *Mod, *Mod, *Added, {});
                                INK_RETURN_IF(!Current, QueryOutcome::Failure);
                                Cached = *Current;
                                return QueryOutcome::Success;
                            },
                            []()
                            {
                                return std::optional<std::string>{};
                            });
        };
        EXPECT_FALSE(Request());
        EXPECT_EQ(Recomputations, 0U);

        // Empty file -> returns empty string and empty raw blob.
        Tmp.writeText("pkg/res/data.bin", "");
        EXPECT_EQ(Request(), std::optional<std::string>(""));
        EXPECT_EQ(Request(), std::optional<std::string>(""));
        EXPECT_EQ(Recomputations, 1U);
        const auto EmptyUtf8 = Reader.readUtf8File("../res/data.bin", *Mod, *Mod, *Added, {});
        ASSERT_TRUE(EmptyUtf8.has_value());
        ASSERT_TRUE(EmptyUtf8->has_value());
        EXPECT_TRUE((*EmptyUtf8)->empty());
        const auto EmptyRaw = Reader.readRawBytesBlob("../res/data.bin", *Mod, *Mod, *Added, {});
        ASSERT_TRUE(EmptyRaw.has_value());
        ASSERT_TRUE(EmptyRaw->has_value());
        EXPECT_TRUE(Harness.Session->constValPool().getReadonlyBytes(**EmptyRaw).empty());

        // Single byte 0xFF -> invalid UTF-8 (readUtf8File returns nullopt), valid raw bytes ({0xFF}).
        const std::array<std::uint8_t, 1U> BadUtf8{0xFFU};
        Tmp.writeBytes("pkg/res/data.bin", BadUtf8);
        EXPECT_FALSE(Request());
        EXPECT_EQ(Recomputations, 2U);
        const auto InvalidUtf8 = Reader.readUtf8File("../res/data.bin", *Mod, *Mod, *Added, {});
        ASSERT_TRUE(InvalidUtf8.has_value());
        EXPECT_FALSE(InvalidUtf8->has_value());
        const auto RawFF = Reader.readRawBytesBlob("../res/data.bin", *Mod, *Mod, *Added, {});
        ASSERT_TRUE(RawFF.has_value());
        ASSERT_TRUE(RawFF->has_value());
        const auto BytesFF = Harness.Session->constValPool().getReadonlyBytes(**RawFF);
        ASSERT_EQ(BytesFF.size(), 1U);
        EXPECT_EQ(BytesFF[0], 0xFFU);

        // Modified to valid UTF-8 -> reads updated content.
        Tmp.writeText("pkg/res/data.bin", "hello-ink");
        EXPECT_EQ(Request(), std::optional<std::string>("hello-ink"));
        EXPECT_EQ(Recomputations, 3U);
        Tmp.writeText("pkg/res/data.bin", "HELLO-INK");
        EXPECT_EQ(Request(), std::optional<std::string>("HELLO-INK"));
        EXPECT_EQ(Recomputations, 4U);
        Tmp.writeText("pkg/res/data.bin", "hello-ink");
        const auto ValidUtf8 = Reader.readUtf8File("../res/data.bin", *Mod, *Mod, *Added, {});
        ASSERT_TRUE(ValidUtf8.has_value());
        ASSERT_TRUE(ValidUtf8->has_value());
        EXPECT_EQ(**ValidUtf8, "hello-ink");
        std::error_code Ec;
        ASSERT_TRUE(std::filesystem::remove(PkgRoot / "res/data.bin", Ec));
        EXPECT_FALSE(Request());
        EXPECT_EQ(Recomputations, 5U);

        // Outside-package access requires BOTH source and executing package permissions.
        {
            SemaSessionOptions AllowOpts;
            AllowOpts.CurrentPackageName = "app";
            AllowOpts.PackageRootDir = PkgRoot.string();
            AllowOpts.PackageResourceRoots.emplace("app", PkgRoot.string());
            AllowOpts.ComptimeFileRequest.AllowComptimeOutsideIo = true;
            AllowOpts.PackageFileAccess["app"] = PackageFilePermission{.AllowComptimeAbsIo = true, .AllowComptimeOutsideIo = true};
            SemaTestHarness AllowHarness(makeTestTarget(), std::move(AllowOpts));
            const auto AllowAdded = AllowHarness.Sources.tryAddSource(SrcPath, "const x = 1;");
            ASSERT_TRUE(AllowAdded.has_value());
            const auto AllowMod = AllowHarness.Session->registerSourceModule("app", "app", SrcPath, false, *AllowAdded, nullptr);
            ASSERT_TRUE(AllowMod.has_value());
            const auto EscOk = AllowHarness.Session->sandboxFileReader().readUtf8File("../../secret.txt", *AllowMod, *AllowMod, *AllowAdded, {});
            ASSERT_TRUE(EscOk.has_value());
            ASSERT_TRUE(EscOk->has_value());
            EXPECT_EQ(**EscOk, "outside");
        }

        // Unmapped dependency package without resource root -> INK-S0932.
        {
            SemaSessionOptions NoRootOpts;
            NoRootOpts.CurrentPackageName = "app";
            SemaTestHarness NoRootHarness(makeTestTarget(), std::move(NoRootOpts));
            const auto DepAdded = NoRootHarness.Sources.tryAddSource("dep.ink", "const d = 1;");
            ASSERT_TRUE(DepAdded.has_value());
            const auto DepMod = NoRootHarness.Session->registerSourceModule("dep", "dep", "dep.ink", false, *DepAdded, nullptr);
            ASSERT_TRUE(DepMod.has_value());
            const auto NoRootErr = NoRootHarness.Session->sandboxFileReader().readUtf8File("res.txt", *DepMod, *DepMod, *DepAdded, {});
            ASSERT_FALSE(NoRootErr.has_value());
            ink::test::expectDiagnostic(NoRootErr.error(), core::DiagnosticKind::SemaSandboxResourceRootUnavailable);
        }
    }

    // Stage 4.1: Comptime safety boundaries reject runtime static mutation (INK-S0903), null/invalid fromRawParts (INK-S0908/S0919), failing checkCast (INK-S0909), static move (INK-S0928), and null func_ptr call (INK-S0929).
    TEST(Stage4ComptimeEvalTest, ComptimeSafetyBoundaryDiagnostics)
    {
        // INK-S0903: mutating runtime static storage during comptime evaluation.
        expectSourceDiagnostic(R"ink(
var G: i32 = 1;
func writeG() -> i32 {
    G = 2;
    return 0;
}
comptime const BAD: i32 = writeG();
)ink",
                               core::DiagnosticKind::SemaComptimeWriteRuntimeStatic);

        // INK-S0908 & INK-S0919: fromRawParts with nullptr+non-zero or oversized capacity against real std.builtin.
        const std::filesystem::path BuiltinPath = std::filesystem::path(INK_REPO_SOURCE_DIR) / "src/std/builtin.ink";
        std::ifstream BuiltinIn(BuiltinPath, std::ios::binary);
        std::ostringstream BuiltinBuf;
        BuiltinBuf << BuiltinIn.rdbuf();
        const std::string BuiltinSrc = BuiltinBuf.str();
        ASSERT_FALSE(BuiltinSrc.empty());

        const auto CheckWithRealBuiltin = [&](std::string_view Code, core::DiagnosticKind Expected)
        {
            SemaSessionOptions Opts;
            Opts.CurrentPackageName = "app";
            Opts.Mode = BootstrapMode::Normal;
            SemaTestHarness Harness(makeTestTarget(), Opts);
            ASSERT_TRUE(Harness.addSourceModule("std.builtin", BuiltinSrc, "std.builtin").has_value());
            ASSERT_TRUE(Harness.addSourceModule("app", std::string(Code), "app").has_value());
            EXPECT_FALSE(Harness.compile().Succeeded);
            EXPECT_TRUE(Harness.hasDiagnostic(Expected)) << Harness.dumpDiagnostics();
        };

        // INK-S0908: fromRawParts(nullptr, non-zero) at compile time.
        CheckWithRealBuiltin(R"ink(
comptime func badNullSlice() -> usize {
    const s = slice[i32].fromRawParts(nullptr, 1);
    return s.len();
}
comptime const BAD: usize = badNullSlice();
)ink",
                             core::DiagnosticKind::SemaComptimeFromRawPartsNull);

        // INK-S0909: checkCast failure on null pointer at compile time.
        expectSourceDiagnostic(R"ink(
comptime func badCheckCast() -> i32 {
    const p: *const i32 = nullptr;
    return *checkCast[*const i32](p);
}
comptime const BAD: i32 = badCheckCast();
)ink",
                               core::DiagnosticKind::SemaComptimeCheckCastFailed);

        // INK-S0919: fromRawParts exceeding allocation capacity at compile time.
        CheckWithRealBuiltin(R"ink(
comptime func badOversizeSlice() -> usize {
    const x: i32 = 5;
    const s = slice[i32].fromRawParts(&x, 2);
    return s.len();
}
comptime const BAD: usize = badOversizeSlice();
)ink",
                             core::DiagnosticKind::SemaComptimeFromRawPartsInvalid);

        // INK-S0928: move out of static storage via pointer dereference at compile time.
        expectSourceDiagnostic(R"ink(
struct Res {
    var x: i32;
    func __deinit__(&self) -> void {}
}
var G: Res = Res(1);
func takeG() -> i32 {
    const p: *Res = addrOf(G);
    const r = move(*p);
    return r.x;
}
comptime const BAD: i32 = takeG();
)ink",
                               core::DiagnosticKind::SemaComptimeMoveFromStaticStorage);

        // INK-S0929: calling null func_ptr at compile time.
        expectSourceDiagnostic(R"ink(
comptime func callNullFn() -> i32 {
    const f: func_ptr() -> i32 = nullptr;
    return f();
}
comptime const BAD: i32 = callNullFn();
)ink",
                               core::DiagnosticKind::SemaComptimeNullFuncPtr);
    }

    // Stage 4.1: compileError and compileWarning fire only on executed paths and respect #[allow(compile_warning)].
    TEST(Stage4ComptimeEvalTest, CompileErrorAndCompileWarningRespectBranchAndAllowScope)
    {
        {
            BuiltinSemaTestHarness Harness;
            const auto Mod = Harness.addSourceModule("app", R"ink(
comptime func checkBranch(bad: bool) -> i32 {
    if (bad) {
        compileError("must not trigger");
    }
    compileWarning("executed warning");
    return 9;
}

#[allow(compile_warning)]
comptime func silentWarn() -> i32 {
    compileWarning("suppressed");
    return 1;
}

comptime const A: i32 = checkBranch(false);
comptime const B: i32 = silentWarn();
)ink");
            ASSERT_TRUE(Mod);
            ASSERT_TRUE(Harness.ParsedUnits.back().Succeeded) << Harness.dumpDiagnostics();
            ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
            EXPECT_EQ(readComptimeI32(Harness, *Mod, "A"), 9);
            EXPECT_EQ(readComptimeI32(Harness, *Mod, "B"), 1);
            EXPECT_EQ(Harness.countDiagnostic(core::DiagnosticKind::SemaUserCompileWarning), 1U) << Harness.dumpDiagnostics();
            EXPECT_FALSE(Harness.hasDiagnostic(core::DiagnosticKind::SemaUserCompileError));
        }

        expectSourceDiagnostic(R"ink(
comptime func failNow() -> i32 {
    compileError("boom");
    return 0;
}
comptime const X: i32 = failNow();
)ink",
                               core::DiagnosticKind::SemaUserCompileError);
    }
} // namespace ink::sema::test
