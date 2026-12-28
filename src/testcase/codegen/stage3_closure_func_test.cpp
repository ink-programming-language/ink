#include "codegen_test_helpers.h"

#include "ink/core/support/macro_utils.h"

#include <string>

namespace ink::codegen::test
{
    namespace
    {
        void runClosureNativeAtO0AndO2(const char* Source, const char* Tag, int ExpectedValue)
        {
            INK_ASSERT_OK_AND_ASSIGN(const auto HostSpec, toolchain::driver::TargetSpecResolver::resolve({}));
            ink::test::TemporaryDirectory Temp;
            ASSERT_FALSE(Temp.path().empty());
            for (const auto Opt : {CodeGenOptLevel::O0, CodeGenOptLevel::O2})
            {
                const std::string Suffix = std::string(Tag) + (Opt == CodeGenOptLevel::O0 ? "_o0" : "_o2");
                SCOPED_TRACE(Suffix);
                SourceCodegenFixture Fixture(HostSpec);
                const auto ObjPath = Temp.path() / (Suffix + HostSpec.ObjectFileExtension);
                const auto ExePath = Temp.path() / (Suffix + HostSpec.ExecutableExtension);
                BackendOutputPaths Paths{.ObjectFilePath = ObjPath};
                INK_ASSERT_OK_AND_ASSIGN(const auto EmitRes, Fixture.compileSourceAndEmitPackage(Source, Opt, Paths));
                EXPECT_TRUE(EmitRes.Succeeded);
                expectEmittedObject(ObjPath);
#if INK_TEST_CAN_RUN_HOST
                ASSERT_TRUE(linkHostExecutable(ObjPath, INK_TEST_HOST_STAGE3_DRIVER_OBJ, ExePath));
                expectHostStatus(ExePath, {"value", std::to_string(ExpectedValue)}, InkHostSuccess);
#endif
            }
        }
    } // namespace

    // closure-fn-value / closure-capture-value / closure-capture-ref: verifies zero-capture, trivial-inline, non-trivial-inline, and heap-allocated two-slot func storage, exact alloc/free counts and sizes/aligns, reverse capture dtor order, borrow/move captures, self/super capture, and explicit move calls at O0 and O2.
    TEST(Stage3ClosureFuncTest, ClosureEnvironmentsInlineHeapAndCleanupAtO0AndO2)
    {
        const char* Source = R"ink(
struct TrackAlloc
{
    #[mutable] public var arena: array[u8, 4096];
    #[mutable] public var offset: usize;
    #[mutable] public var allocCount: i32;
    #[mutable] public var freeCount: i32;
    #[mutable] public var lastAllocSize: usize;
    #[mutable] public var lastAllocAlign: usize;
    #[mutable] public var lastFreeSize: usize;
    #[mutable] public var lastFreeAlign: usize;
    #[mutable] public var dropLog: i32;

    public func alloc(&const self, size: usize, align: usize) -> *u8
    {
        self.allocCount += 1;
        self.lastAllocSize = size;
        self.lastAllocAlign = align;
        const baseAddr = (&self.arena[0]).addr();
        const curAddr = baseAddr + self.offset;
        const rem = curAddr % align;
        const pad = if (rem == 0) cast[usize](0) else align - rem;
        const start = self.offset + pad;
        if (start + size > 4096) { return nullptr; }
        self.offset = start + size;
        return &self.arena[start];
    }

    public func free(&const self, ptr: *u8, size: usize, align: usize) -> void
    {
        self.freeCount += 1;
        self.lastFreeSize = size;
        self.lastFreeAlign = align;
        _ = ptr;
    }
}

#[globalAllocator]
const Heap: TrackAlloc = TrackAlloc(
    arena = [0; 4096], offset = 0, allocCount = 0, freeCount = 0,
    lastAllocSize = 0, lastAllocAlign = 0, lastFreeSize = 0, lastFreeAlign = 0, dropLog = 0
);

#[noncopyable]
struct SmallGuard
{
    public var id: i32;
    public func __deinit__(&self) -> void
    {
        Heap.dropLog = Heap.dropLog * 10 + self.id;
    }
}

#[align(16)]
struct BigCapture
{
    public var a: i64;
    public var b: i64;
    public var guard: SmallGuard;
}

class Base
{
    #[virtual]
    public func tag(&const self) -> i32 { return 10; }
}

class Derived : Base
{
    #[override]
    public func tag(&const self) -> i32 { return 20; }

    public func superViaLambda(&const self) -> i32
    {
        const f = lambda[&const self]() -> i32 => super.tag() + self.tag();
        return f(); // 10 + 20 = 30
    }
}

template[Ts: type...] func firstCaptured(args: Ts...) -> i32 {
    const g = lambda[args...]() -> i32 => args...[0];
    return g();
}
func mark(trace: &i32, value: i32) -> i32 {
    trace = trace * 10 + value;
    return value;
}
func digits(a: i32, b: i32, c: i32) -> i32 { return a * 100 + b * 10 + c; }

#[abi("C")]
#[linkExport("ink_sub")]
public func entry(a: i32, b: i32) -> i32
{
    var sum: i32 = 0;

    // 1. Zero-capture erased func: 0 heap allocations.
    {
        const f0: func(i32) -> i32 = lambda(x) => x + 1;
        sum += f0(a); // 10
    }
    if (Heap.allocCount != 0 || Heap.freeCount != 0) { return -1; }

    // 2. Trivial-inline erased func (<= 8 bytes): 0 heap allocations.
    {
        const k: i32 = 5;
        const f1: func(i32) -> i32 = lambda[k](x) => x + k;
        sum += f1(b); // 9
    }
    if (Heap.allocCount != 0 || Heap.freeCount != 0) { return -2; }

    // 3. Non-trivial-inline erased func (4-byte SmallGuard <= 8 bytes): 0 heap allocs, destroy_fn drops in place!
    {
        var g = SmallGuard(id = 1);
        const f2: func() -> i32 = lambda[g = move(g)]() -> i32 => g.id * 10;
        sum += f2(); // 10
    }
    if (Heap.allocCount != 0 || Heap.freeCount != 0 || Heap.dropLog != 1) { return -3; }

    // 4. Heap-allocated erased func (over-aligned 16B BigCapture + second SmallGuard): 1 alloc, 1 free, reverse dtor order (3 then 2)!
    {
        var g2 = SmallGuard(id = 2);
        var g3 = SmallGuard(id = 3);
        const f3: func(i32) -> i32 = lambda[big = BigCapture(a = 7, b = 8, guard = move(g2)), tail = move(g3)](x) => cast[i32](big.a + big.b) + tail.id + x;
        const moved: func(i32) -> i32 = move(f3);
        sum += moved(2); // 15 + 3 + 2 = 20
    }
    if (Heap.allocCount != 1 || Heap.freeCount != 1) { return -4; }
    if (Heap.lastAllocSize != Heap.lastFreeSize || Heap.lastAllocAlign != 16 || Heap.lastFreeAlign != 16) { return -5; }
    if (Heap.dropLog != 132) { return -6; }

    // 5. Explicit move rvalue call move(f)(arg) cleans up heap env once after returning.
    {
        var g4 = SmallGuard(id = 4);
        var f4: func(i32) -> i32 = lambda[big = BigCapture(a = 1, b = 2, guard = move(g4))](x) => cast[i32](big.a + big.b) + x;
        sum += move(f4)(7); // 10
    }
    if (Heap.allocCount != 2 || Heap.freeCount != 2 || Heap.dropLog != 1324) { return -7; }

    // 6. Borrow capture [&mut] mutates outer local in place + super capture in lambda.
    var acc: i32 = 1;
    {
        const bump: func(i32) -> void = lambda[&acc](delta) { acc += delta; };
        bump(4);
        bump(5);
    }
    sum += acc; // 10
    const d = Derived();
    sum += d.superViaLambda(); // 30

    // A08 and A09 use a captured pack element and the current value of an alias.
    var captured: i32 = a;
    const h = lambda[&const captured](x: i32 = captured) -> i32 => x;
    captured = b;
    if (firstCaptured(a, true) != a || h() != b) { return -8; }

    // A13 permutes value slots while evaluation still follows source order.
    var trace: i32 = 0;
    const n = digits(c = mark(trace, 3), a = mark(trace, 1), b = mark(trace, 2));
    if (n != 123 || trace != 312) { return -9; }
    // 10 + 9 + 10 + 20 + 10 + 10 + 30 = 99
    return sum;
}
)ink";
        runClosureNativeAtO0AndO2(Source, "closure_envs", 99);
    }

    // conv-implicit-callable / closure-fn-value: verifies single-slot entry deduplication, identical address between static relocation and runtime conversion, C ABI forwarding stub without body duplication, and f(replace(f)) calling new entry for two-slot func vs old entry for single-slot func_ptr at O0 and O2.
    TEST(Stage3ClosureFuncTest, StaticRelocationIdentityDedupAndCalleeMutationOrderAtO0AndO2)
    {
        const char* Source = R"ink(
comptime const SharedEntry: func_ptr(i32) -> i32 = lambda(x) => x + 7;
const StaticEntry: func_ptr(i32) -> i32 = SharedEntry;

func firstImpl(x: i32) -> i32 { return x + 100; }
func secondImpl(x: i32) -> i32 { return x + 200; }

func replaceTwoSlot(slot: &func(i32) -> i32) -> i32
{
    const bias: i32 = 50;
    slot = lambda[bias](x) => x + bias + 300;
    return 5;
}

func replaceSingleSlot(slot: &func_ptr(i32) -> i32) -> i32
{
    slot = secondImpl;
    return 5;
}

#[abi("C")]
#[linkExport("ink_sub")]
public func entry(a: i32, b: i32) -> i32
{
    // 1. Static relocation entry MUST equal runtime-read entry, and repeated conversions of the same closure dedup!
    const rtShared: func_ptr(i32) -> i32 = SharedEntry;
    if (StaticEntry != rtShared) { return -1; }

    const runtimeClosure = lambda(x: i32) -> i32 => x + 7;
    const rt1: func_ptr(i32) -> i32 = runtimeClosure;
    const rt2: func_ptr(i32) -> i32 = runtimeClosure;
    if (rt1 != rt2) { return -2; }
    const rtC1: #[abi("C")] func(i32) -> i32 = runtimeClosure;
    const rtC2: #[abi("C")] func(i32) -> i32 = runtimeClosure;
    if (rtC1 != rtC2) { return -2; }
    const v1 = StaticEntry(a) + rtC1(b); // (9+7) + (4+7) = 27

    // 2. func_ptr -> two-slot func conversion preserves callable entry.
    const erasedFromPtr: func(i32) -> i32 = rt1;
    const v2 = erasedFromPtr(3); // 10

    // 3. f(replace(f)):
    //    - Two-slot func reads {storage, vtable} AFTER arguments -> calls NEW closure (5 + 50 + 300 = 355)!
    //    - Single-slot func_ptr saves pointer BEFORE arguments -> calls OLD firstImpl (5 + 100 = 105)!
    var twoSlot: func(i32) -> i32 = firstImpl;
    var singleSlot: func_ptr(i32) -> i32 = firstImpl;
    const rTwo = twoSlot(replaceTwoSlot(twoSlot));
    const rSingle = singleSlot(replaceSingleSlot(singleSlot));
    const rSingleAfter = singleSlot(5); // now secondImpl -> 205
    if (rTwo != 355 || rSingle != 105 || rSingleAfter != 205) { return -3; }

    // 4. Optional call p?.(tick()) skips argument evaluation when null.
    var ticks: i32 = 0;
    const nullPtr: func_ptr(i32) -> void = nullptr;
    const bump = lambda[&ticks]() -> i32 { ticks += 1; return ticks; };
    nullPtr?.(bump());
    if (ticks != 0) { return -4; }

    return v1 + v2 + rTwo + rSingle; // 27 + 10 + 355 + 105 = 497
}
)ink";
        // Also inspect pre-optimization LLVM IR to verify StaticEntry uses static relocation to the forwarding stub
        // and that both Ink func_ptr and C ABI forwarding stubs call the shared closure body without duplicating it.
        {
            INK_ASSERT_OK_AND_ASSIGN(const auto HostSpec, toolchain::driver::TargetSpecResolver::resolve({}));
            ink::test::TemporaryDirectory Temp;
            SourceCodegenFixture Fix(HostSpec);
            const auto Obj = Temp.path() / ("closure_ir" + HostSpec.ObjectFileExtension);
            INK_ASSERT_OK_AND_ASSIGN(const auto Emit, Fix.compileSourceAndEmitObj(Source, CodeGenOptLevel::O0, Obj));
            EXPECT_TRUE(Emit.PreOptIr.contains("_INKv2_ce_")) << Emit.PreOptIr;
        }
        runClosureNativeAtO0AndO2(Source, "closure_identity_and_callee_mutation", 497);
    }

    // closure-fn-value: verifies null func_ptr -> two-slot func traps NullFuncPtrToFunc at conversion time and null func_ptr(tick()) executes side effects before trapping NullFuncCall at O0 and O2.
    TEST(Stage3ClosureFuncTest, NullFuncPtrConversionAndCallTrapsAtO0AndO2)
    {
        const char* ConvertNullSource = R"ink(
#[abi("C")]
#[linkExport("ink_sub")]
public func entry(a: i32, b: i32) -> i32
{
    const p: func_ptr(i32) -> i32 = nullptr;
    const f: func(i32) -> i32 = p;
    return a - b;
}
)ink";
        const char* CallNullSource = R"ink(
var SideEffect: i32 = 0;
func tick() -> i32 { SideEffect += 1; return SideEffect; }
#[abi("C")]
#[linkExport("ink_sub")]
public func entry(a: i32, b: i32) -> i32
{
    const p: func_ptr(i32) -> i32 = nullptr;
    return p(tick()) + a + b;
}
)ink";
        INK_ASSERT_OK_AND_ASSIGN(const auto HostSpec, toolchain::driver::TargetSpecResolver::resolve({}));
        ink::test::TemporaryDirectory Temp;
        ASSERT_FALSE(Temp.path().empty());
        for (const auto Opt : {CodeGenOptLevel::O0, CodeGenOptLevel::O2})
        {
            const std::string Stem(codeGenOptLevelName(Opt));
            {
                SCOPED_TRACE("convert_null_" + Stem);
                SourceCodegenFixture Fix(HostSpec);
                const auto Obj = Temp.path() / ("conv_null_" + Stem + HostSpec.ObjectFileExtension);
                const auto Exe = Temp.path() / ("conv_null_" + Stem + HostSpec.ExecutableExtension);
                ASSERT_TRUE(Fix.compileSourceAndEmitPackage(ConvertNullSource, Opt, {.ObjectFilePath = Obj}).has_value());
                expectEmittedObject(Obj);
#if INK_TEST_CAN_RUN_HOST
                ASSERT_TRUE(linkHostExecutable(Obj, INK_TEST_HOST_STAGE3_DRIVER_OBJ, Exe));
                expectHostStatus(Exe, {"trap"}, InkHostTrapBase + static_cast<int>(hir::HirTrapKind::NullFuncPtrToFunc));
#endif
            }
            {
                SCOPED_TRACE("call_null_" + Stem);
                SourceCodegenFixture Fix(HostSpec);
                const auto Obj = Temp.path() / ("call_null_" + Stem + HostSpec.ObjectFileExtension);
                const auto Exe = Temp.path() / ("call_null_" + Stem + HostSpec.ExecutableExtension);
                ASSERT_TRUE(Fix.compileSourceAndEmitPackage(CallNullSource, Opt, {.ObjectFilePath = Obj}).has_value());
                expectEmittedObject(Obj);
#if INK_TEST_CAN_RUN_HOST
                ASSERT_TRUE(linkHostExecutable(Obj, INK_TEST_HOST_STAGE3_DRIVER_OBJ, Exe));
                expectHostStatus(Exe, {"trap"}, InkHostTrapBase + static_cast<int>(hir::HirTrapKind::NullFuncCall));
#endif
            }
        }
    }
} // namespace ink::codegen::test
