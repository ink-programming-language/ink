#include "codegen_test_helpers.h"
#include "../sema/coroutine_iteration_helpers.h"
#include "../sema/coroutine_test_helpers.h"

#include <string>

namespace ink::codegen::test
{
    namespace
    {
        bool bindIntCoroutines(sema::SemaSession& Session, sema::SemaDriver&, sema::ModuleId Module)
        {
            return sema::test::bindCoroutineIteration(Session, Module, Session.typeTable().builtinInt(32U, hir::Signedness::Signed));
        }

        void runStage3CoroutineAtO0AndO2(const char* Source, std::int32_t Expected, std::initializer_list<const char*> Markers, bool NeedIteration = false)
        {
            INK_ASSERT_OK_AND_ASSIGN(const auto Spec, toolchain::driver::TargetSpecResolver::resolve({}));
            ink::test::TemporaryDirectory Temp;
            ASSERT_FALSE(Temp.path().empty());
            for (const auto Level : {CodeGenOptLevel::O0, CodeGenOptLevel::O2})
            {
                const std::string Stem(codeGenOptLevelName(Level));
                SCOPED_TRACE(Stem);
                SourceCodegenFixture Fix(Spec);
                Fix.BindSourceModule = NeedIteration ? &bindIntCoroutines : [](sema::SemaSession& Session, sema::SemaDriver&, sema::ModuleId Module)
                {
                    return sema::test::bindCoroutineTemplates(Session, Module);
                };
                const auto Obj = Temp.path() / (Stem + Spec.ObjectFileExtension);
                INK_ASSERT_OK_AND_ASSIGN(const auto Result, Fix.compileSourceAndEmitObj(Source, Level, Obj));
                for (const char* Marker : Markers)
                {
                    EXPECT_THAT(Result.PreOptIr, ::testing::HasSubstr(Marker));
                }
                expectEmittedObject(Obj);
#if INK_TEST_CAN_RUN_HOST
                const auto Exe = Temp.path() / (Stem + Spec.ExecutableExtension);
                ASSERT_TRUE(linkHostExecutable(Obj, INK_TEST_HOST_SUB_DRIVER_OBJ, Exe));
                const auto Run = ink::test::runProcess(Exe, {"value", std::to_string(Expected)});
                ASSERT_TRUE(Run.Launched) << Run.Stderr;
                EXPECT_FALSE(Run.TimedOut);
                EXPECT_EQ(Run.ExitCode, InkHostSuccess) << "PreOptIr:\n"
                                                        << Result.PreOptIr;
                ink::test::detail::recordLayer("native");
#endif
            }
        }
    } // namespace

    // Stage 3 coroutine integration (3.3 + 3.4): verifies virtual class, interface, default interface, direct, func_ptr, and two-slot func calls to Task, Generator, and AsyncGenerator at O0 and O2.
    TEST(Stage3CoroutinePolyClosureTest, VirtualInterfaceAndIndirectCoroutinesAtO0AndO2)
    {
        const char* Source = R"ink(
#[abi("C")] #[linkImport("ink_drive")] func drive(address: usize, mode: i32) -> i32;

public interface IWorker
{
    async func compute(&const self, x: i32) -> Task[i32];
    generator func seq(&const self, base: i32) -> Generator[i32];
    async generator func stream(&const self, base: i32) -> AsyncGenerator[i32];
    async func defaultAsync(&const self, x: i32) -> Task[i32]
    {
        const r = await self.compute(x);
        return r + 1;
    }
}

public class Base : IWorker
{
    #[virtual]
    public async func compute(&const self, x: i32) -> Task[i32] { return x + 10; }

    #[virtual]
    public generator func seq(&const self, base: i32) -> Generator[i32]
    {
        yield base + 1;
        yield base + 2;
    }

    #[virtual]
    public async generator func stream(&const self, base: i32) -> AsyncGenerator[i32]
    {
        yield base + 3;
        yield base + 4;
    }
}

public class Derived : Base
{
    public var bonus: i32;

    public func __construct__(&self, bonus: i32) -> void
    {
        super();
        self.bonus = bonus;
    }

    #[override]
    public async func compute(&const self, x: i32) -> Task[i32] { return x + self.bonus; }

    #[override]
    public generator func seq(&const self, base: i32) -> Generator[i32]
    {
        yield base + 20;
        yield base + 30;
    }

    #[override]
    public async generator func stream(&const self, base: i32) -> AsyncGenerator[i32]
    {
        yield base + 40;
        yield base + 50;
    }
}

async func freeTask(x: i32) -> Task[i32] { return x * 3; }

async func runAll() -> Task[i32]
{
    const d = Derived(bonus = 100);
    const b: &const Base = d;
    const iw: &const IWorker = d;

    // 1. Class virtual async call: 5 + 100 = 105
    const v1 = await b.compute(5);
    // 2. Interface virtual async call: 7 + 100 = 107
    const v2 = await iw.compute(7);
    // 3. Interface default async method dispatching virtual compute: 2 + 100 + 1 = 103
    const v3 = await iw.defaultAsync(2);
    // 4. Interface async generator via for await: (1+40) + (1+50) = 92
    var streamSum: i32 = 0;
    for await (n in iw.stream(1))
    {
        streamSum += n;
    }
    // 5. func_ptr and two-slot func indirect calls to Task factory: 4*3 + (4*2+10) = 12 + 18 = 30
    const fp: func_ptr(i32) -> Task[i32] = freeTask;
    const f2: func(i32) -> Task[i32] = async lambda(k: i32) -> Task[i32] { return k * 2 + 10; };
    const v4 = (await fp(4)) + (await f2(4));
    return v1 + v2 + v3 + streamSum + v4;
}

#[abi("C")]
#[linkExport("ink_sub")]
public func entry(a: i32, b: i32) -> i32
{
    const d = Derived(bonus = 100);
    const bRef: &const Base = d;
    const iRef: &const IWorker = d;

    // Virtual generator via &const Base: 5+20=25, 5+30=35 -> 60
    const g1 = bRef.seq(5);
    const s1 = drive(ptrAddr(&g1), 1) + drive(ptrAddr(&g1), 1);
    // Interface virtual generator via &const IWorker: 2+20=22, 2+30=32 -> 54
    const g2 = iRef.seq(2);
    const s2 = drive(ptrAddr(&g2), 1) + drive(ptrAddr(&g2), 1);

    const t = runAll();
    const asyncTotal = drive(ptrAddr(&t), 0); // 105 + 107 + 103 + 92 + 30 = 437
    // Total = 60 + 54 + 437 = 551
    return s1 + s2 + asyncTotal;
}
)ink";
        runStage3CoroutineAtO0AndO2(Source, 551, {".poll(", ".resume(", "vcall.fn", "icall.fn"}, true);
    }

    // Stage 3 coroutine integration (async-cleanup + 3.3 + 3.4): verifies send(move(file), await getPort()) and non-movable parameter address stability, handoff counts, cross-segment indexing, anonymous guard, partial construction, temporary array, and exact dtor sequence under immediate ready, suspend+resume, and suspend+cancel across virtual, interface, and two-slot func calls at O0 and O2.
    TEST(Stage3CoroutinePolyClosureTest, SendMoveAndNonMovableAcrossVirtualInterfaceAndFuncUnderAllModesAtO0AndO2)
    {
        const char* Source = R"ink(
#[abi("C")] #[linkImport("ink_test_delay")] func delay(address: usize) -> void;
#[abi("C")] #[linkImport("ink_test_steps")] func steps(address: usize, mode: i32, trace: *const i32) -> i32;

struct MoveFile
{
    public var log: *i32;
    public var tag: i32;
    public func __deinit__(&self) -> void
    {
        *self.log = *self.log * 10 + self.tag;
    }
}

#[nonmovable]
public struct PinnedFile
{
    public var log: *i32;
    public var savedAddr: *usize;
    public var handoffs: *i32;

    public func __init__(&self) -> void
    {
        *self.savedAddr = ptrAddr(&self);
    }

    public func __deinit__(&self) -> void
    {
        if (ptrAddr(&self) != *self.savedAddr)
        {
            *self.log = 99;
        }
        *self.log = *self.log * 10 + 1;
    }
}

public interface ISender
{
    async func sendPinned(&const self, file: PinnedFile, port: i32) -> Task[i32];
}

public class BaseSender : ISender
{
    #[virtual]
    public async func sendPinned(&const self, file: PinnedFile, port: i32) -> Task[i32]
    {
        _ = file;
        return port;
    }
}

public class RealSender : BaseSender
{
    #[override]
    public async func sendPinned(&const self, file: PinnedFile, port: i32) -> Task[i32]
    {
        if (ptrAddr(&file) != *file.savedAddr) { return -99; }
        *file.handoffs += 1;
        *file.log = *file.log * 10 + 2;
        return port;
    }
}

func sendSync(file: MoveFile, port: i32) -> i32
{
    *file.log = *file.log * 10 + 2;
    return port;
}

func pickSlot(counter: *i32) -> usize
{
    *counter += 1;
    return 1;
}

async func getPort() -> Task[i32] { return 7; }

// Case A: send(move(file), await getPort()) via two-slot func + anonymous guard + cross-segment write.
async func runMoveViaFunc(log: *i32, idxVisits: *i32) -> Task[i32]
{
    const _ = MoveFile(log = log, tag = 9);
    const fnSend: func(MoveFile, i32) -> i32 = sendSync;
    var child = getPort();
    delay(ptrAddr(&child));
    var f = MoveFile(log = log, tag = 1);
    var slots: array[i32, 2] = [0, 0];
    slots[pickSlot(idxVisits)] = fnSend(move(f), await move(child));
    return slots[1];
}

// Case B: virtual & interface async sendPinned(PinnedFile(...), await getPort()) recording address stability & handoffs.
async func runPinnedViaInterface(log: *i32, saved: *usize, handoffs: *i32) -> Task[i32]
{
    const _ = MoveFile(log = log, tag = 8);
    const s = RealSender();
    const iw: &const ISender = s;
    var child = getPort();
    delay(ptrAddr(&child));
    return await iw.sendPinned(PinnedFile(log = log, savedAddr = saved, handoffs = handoffs), await move(child));
}

func testCaseA(mode: i32) -> i32
{
    var trace: i32 = 0;
    var visits: i32 = 0;
    const t = runMoveViaFunc(&trace, &visits);
    const res = steps(ptrAddr(&t), mode, &trace);
    if (visits != 1) { return -100 - mode; }
    // Immediate/Resume: res=7, trace=219 (send logs 2, file dtor logs 1, anon guard logs 9) -> 7219
    // Cancel: res=0, trace=19 (pending arg file dtor logs 1, anon guard logs 9) -> 19
    return res * 1000 + trace;
}

func testCaseB(mode: i32) -> i32
{
    var trace: i32 = 0;
    var saved: usize = 0;
    var handoffs: i32 = 0;
    const t = runPinnedViaInterface(&trace, &saved, &handoffs);
    const res = steps(ptrAddr(&t), mode, &trace);
    const expectedHandoffs: i32 = if (mode == 2) 0 else 1;
    if (handoffs != expectedHandoffs || saved == 0) { return -200 - mode; }
    // Immediate/Resume: res=7, trace=218 (callee logs 2, PinnedFile dtor logs 1, anon guard logs 8) -> 7218
    // Cancel: res=0, trace=18 (pending PinnedFile dtor logs 1 at same savedAddr, anon guard logs 8) -> 18
    return res * 1000 + trace;
}

struct PartialBox
{
    public var first: MoveFile;
    public var port: i32;
}

// Case C: partial construction and temporary array crossing await through virtual/func call.
async func runPartialAndTempArray(log: *i32) -> Task[i32]
{
    var child = getPort();
    delay(ptrAddr(&child));
    const arr: array[MoveFile, 2] = [MoveFile(log = log, tag = 3), MoveFile(log = log, tag = 4)];
    var box = PartialBox(first = MoveFile(log = log, tag = 5), port = await move(child));
    const fnSend: func(MoveFile, i32) -> i32 = sendSync;
    const sent = fnSend(move(box.first), box.port);
    _ = new[&box.first] MoveFile(log = log, tag = 6);
    return sent + arr[0].tag + arr[1].tag;
}

func testCaseC(mode: i32) -> i32
{
    var trace: i32 = 0;
    const t = runPartialAndTempArray(&trace);
    const res = steps(ptrAddr(&t), mode, &trace);
    // mode 0/1: res = 7+3+4 = 14; trace: sendSync(2), moved box.first dtor(5), rebuilt box.first dtor(6), arr[1](4), arr[0](3) -> 25643
    // mode 2 (cancel): res = 0; trace: partial box.first(5), arr[1](4), arr[0](3) -> 543
    return res * 100000 + trace;
}

#[abi("C")]
#[linkExport("ink_sub")]
public func entry(a: i32, b: i32) -> i32
{
    if (testCaseA(0) != 7219 || testCaseA(1) != 7219 || testCaseA(2) != 19) { return -1; }
    if (testCaseB(0) != 7218 || testCaseB(1) != 7218 || testCaseB(2) != 18) { return -2; }
    if (testCaseC(0) != 1425643 || testCaseC(1) != 1425643 || testCaseC(2) != 543) { return -3; }
    return 100;
}
)ink";
        runStage3CoroutineAtO0AndO2(Source, 100, {"transfer.ready", "icall.fn", "cancel.cleanup"});
    }

    // Stage 3 coroutine integration (3.4 closure-async-env): verifies async closure env ownership, direct non-copyable move(c)(), erased copyable inline & over-aligned heap f() vs move(f)() (take_invoker_fn with zero leak), unstarted discard, suspend+cancel before call, and partial capture cancellation at O0 and O2.
    TEST(Stage3CoroutinePolyClosureTest, AsyncClosureEnvironmentCopyMoveHeapTakeAndCancellationAtO0AndO2)
    {
        const char* Source = R"ink(
#[abi("C")] #[linkImport("ink_test_delay")] func delay(address: usize) -> void;
#[abi("C")] #[linkImport("ink_test_steps")] func steps(address: usize, mode: i32, trace: *const i32) -> i32;

struct CopyEnv
{
    public var log: *i32;
    public var id: i32;
    public func __copy__(&const self) -> CopyEnv
    {
        *self.log = *self.log * 10 + 9;
        return CopyEnv(log = self.log, id = self.id);
    }
    public func __deinit__(&self) -> void
    {
        *self.log = *self.log * 10 + self.id;
    }
}

#[align(16)]
struct BigCopyEnv
{
    public var padA: i64;
    public var padB: i64;
    public var env: CopyEnv;
}

#[noncopyable]
struct UniqueEnv
{
    public var log: *i32;
    public var id: i32;
    public func __deinit__(&self) -> void
    {
        *self.log = *self.log * 10 + self.id;
    }
}

async func getPort() -> Task[i32] { return 5; }

// 1. Direct non-copyable async closure via move(c)(): unstarted discard, ready, resume, cancel.
func runDirectUnique(mode: i32) -> i32
{
    var trace: i32 = 0;
    const c = async lambda[u = UniqueEnv(log = &trace, id = 3)](extra: i32) -> Task[i32]
    {
        var child = getPort();
        delay(ptrAddr(&child));
        const p = await move(child);
        return p + u.id + extra;
    };
    if (mode == 9)
    {
        // Unstarted discard: coroutine frame owns UniqueEnv and destroys it exactly once!
        { const unused = move(c)(1); }
        return trace; // 3
    }
    const t = move(c)(1);
    const res = steps(ptrAddr(&t), mode, &trace);
    // mode 0/1: res = 5+3+1 = 9, trace = 3 -> 93
    // mode 2 (cancel): res = 0, trace = 3 -> 3
    return res * 10 + trace;
}

// 2. Erased two-slot func with heap-stored BigCopyEnv: f() copies once (9), move(f)() uses take_invoker_fn (0 extra copies, frees heap shell!).
func runErasedHeapMoveAndCopy(useMove: bool, mode: i32) -> i32
{
    var trace: i32 = 0;
    const f: func(i32) -> Task[i32] = async lambda[big = BigCopyEnv(padA = 1, padB = 2, env = CopyEnv(log = &trace, id = 4))](x: i32) -> Task[i32]
    {
        var child = getPort();
        delay(ptrAddr(&child));
        const p = await move(child);
        return p + big.env.id + x;
    };
    if (useMove)
    {
        const t = move(f)(2);
        const res = steps(ptrAddr(&t), mode, &trace);
        // Zero extra copies! Only 1 dtor (4) when coroutine finishes/cancels!
        // mode 0/1: res = 5+4+2 = 11, trace = 4 -> 114; mode 2: res = 0, trace = 4 -> 4
        return res * 10 + trace;
    }
    var res: i32 = 0;
    {
        const t = f(2);
        var zeroTrace: i32 = 0;
        res = steps(ptrAddr(&t), mode, &zeroTrace);
    }
    // f() copied env (9), coroutine dropped its copy (4); leaving outer scope drops f's copy (4) -> trace = 944 (wait: returned before outer f drops, so inside block trace is 94!).
    return res * 100 + trace;
}

// 3. move(f)(await getPort()) cancelled while awaiting argument: reserved two-slot func in frame must be dropped without invoking f!
async func runCancelBeforeMoveFuncCall(log: *i32) -> Task[i32]
{
    const f: func(i32) -> i32 = lambda[u = UniqueEnv(log = log, id = 6)](x: i32) -> i32
    {
        return x + u.id;
    };
    var child = getPort();
    delay(ptrAddr(&child));
    return move(f)(await move(child));
}

// 4. Partial capture initialization cancellation: lambda[u = UniqueEnv(7), v = await getPort()] cancelled at await drops u cleanly!
async func runPartialCaptureCancel(log: *i32) -> Task[i32]
{
    var child = getPort();
    delay(ptrAddr(&child));
    const c = lambda[u = UniqueEnv(log = log, id = 7), v = await move(child)]() -> i32
    {
        return u.id + v;
    };
    return c();
}

#[abi("C")]
#[linkExport("ink_sub")]
public func entry(a: i32, b: i32) -> i32
{
    if (runDirectUnique(9) != 3) { return -1; }
    if (runDirectUnique(0) != 93 || runDirectUnique(1) != 93 || runDirectUnique(2) != 3) { return -2; }
    if (runErasedHeapMoveAndCopy(true, 0) != 114 || runErasedHeapMoveAndCopy(true, 1) != 114 || runErasedHeapMoveAndCopy(true, 2) != 4) { return -3; }
    if (runErasedHeapMoveAndCopy(false, 0) != 1194 || runErasedHeapMoveAndCopy(false, 2) != 94) { return -4; }

    var trace3: i32 = 0;
    {
        const t3 = runCancelBeforeMoveFuncCall(&trace3);
        const r3 = steps(ptrAddr(&t3), 2, &trace3);
        if (r3 != 0 || trace3 != 6) { return -5; }
    }
    var trace3Ok: i32 = 0;
    {
        const t3Ok = runCancelBeforeMoveFuncCall(&trace3Ok);
        const r3Ok = steps(ptrAddr(&t3Ok), 1, &trace3Ok);
        if (r3Ok != 11 || trace3Ok != 6) { return -6; }
    }

    var trace4: i32 = 0;
    {
        const t4 = runPartialCaptureCancel(&trace4);
        const r4 = steps(ptrAddr(&t4), 2, &trace4);
        if (r4 != 0 || trace4 != 7) { return -7; }
    }
    var trace4Ok: i32 = 0;
    {
        const t4Ok = runPartialCaptureCancel(&trace4Ok);
        const r4Ok = steps(ptrAddr(&t4Ok), 1, &trace4Ok);
        if (r4Ok != 12 || trace4Ok != 7) { return -8; }
    }

    return 200;
}
)ink";
        runStage3CoroutineAtO0AndO2(Source, 200, {".poll(", "fncall.take", "cancel.cleanup"});
    }
} // namespace ink::codegen::test
