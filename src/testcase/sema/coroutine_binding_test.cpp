#include "coroutine_iteration_helpers.h"
#include "sema_test_helpers.h"

#include <algorithm>
#include <array>
#include <string>

namespace ink::sema::test
{
    namespace
    {
        const hir::HirFuncBody* coroutineBody(const SemaTestHarness& Harness, ModuleId Module, std::string_view Name)
        {
            const auto Def = Harness.findDecl(Module, Name);
            return Def ? Harness.Session->findLoweredBody(BodyLookupKey{*Def}) : nullptr;
        }

        const hir::HirLocalSlot* namedSlot(const hir::HirFuncBody& Body, std::string_view Name)
        {
            const auto Id = core::NamePool::instance().intern(Name);
            const auto It = std::ranges::find(Body.LocalSlots, Id, &hir::HirLocalSlot::Name);
            return It == Body.LocalSlots.end() ? nullptr : &*It;
        }

        void expectCoroutineDiagnostic(std::string Text, core::DiagnosticKind Kind, std::string_view Location = {})
        {
            SCOPED_TRACE(Text);
            BuiltinSemaTestHarness Harness;
            const auto Mod = Harness.addSourceModule("app", Text);
            ASSERT_TRUE(Mod && Harness.ParsedUnits.back().Succeeded) << Harness.dumpDiagnostics();
            ASSERT_TRUE(bindCoroutineTemplates(*Harness.Session, *Mod));
            const auto Result = Harness.compile();
            ASSERT_FALSE(Result.Succeeded) << Harness.dumpDiagnostics();
            EXPECT_TRUE(Result.HirModules.empty());
            INK_ASSERT_OK_AND_ASSIGN(const auto* Diagnostic, Harness.findUniqueDiagnostic(Kind));
            if (!Location.empty())
            {
                EXPECT_EQ(core::sourceTextInRange(Text, Diagnostic->Span), Location);
            }
        }
    } // namespace

    // async-declaration. Preserve the call signature and alias identity even in the absence of suspension.
    TEST(CoroutineBindingTest, SeparatesCallAndBodyResultTypes)
    {
        BuiltinSemaTestHarness Harness;
        const auto Mod = Harness.addSourceModule("app", R"ink(
using Answer = Task[i32];
async func answer() -> Answer { return 42; }
func relay() -> Task[i32] { return answer(); }
async func consume() -> Task[void] {
    const f: func_ptr() -> Answer = answer;
    var t = f();
    const n = await move(t);
    _ = n;
}
)ink");
        ASSERT_TRUE(Mod);
        ASSERT_TRUE(bindCoroutineTemplates(*Harness.Session, *Mod));
        ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        const auto* Answer = coroutineBody(Harness, *Mod, "answer");
        const auto* Relay = coroutineBody(Harness, *Mod, "relay");
        const auto* Consume = coroutineBody(Harness, *Mod, "consume");
        ASSERT_TRUE(Answer && Answer->CoroutinePlan && Relay && Consume && Consume->CoroutinePlan);
        const auto& Table = Harness.Session->typeTable();
        const auto I32 = Table.builtinInt(32U, hir::Signedness::Signed);
        EXPECT_FALSE(Relay->CoroutinePlan);
        EXPECT_EQ(Answer->Signature.ReturnType, Relay->Signature.ReturnType);
        EXPECT_TRUE(Table.isTaskInstance(Answer->Signature.ReturnType));
        const auto& Plan = *Answer->CoroutinePlan;
        EXPECT_EQ(Plan.Kind, hir::CoroutineKind::Async);
        EXPECT_EQ(Plan.BodyResultType, I32);
        EXPECT_FALSE(Plan.ElementType.valid());
        EXPECT_EQ(Plan.HandleCtor.MethodDef, Harness.Session->wellKnownItems().require(WellKnownItemKind::TaskCtor));
        EXPECT_EQ(Plan.HandleCtor.InstanceKey, Table.get(Answer->Signature.ReturnType).InstanceKey);
        EXPECT_TRUE(Plan.SuspendPoints.empty());
        ASSERT_EQ(Consume->CoroutinePlan->SuspendPoints.size(), 1U);
        EXPECT_EQ(Consume->CoroutinePlan->BodyResultType, Table.builtinVoid());
        const auto* Init = hir::dynCast<hir::HirSlotInitStmt>(Consume->RootBlock->Statements[2]);
        ASSERT_TRUE(Init);
        const auto* Await = hir::dynCast<hir::HirAwaitExpr>(Init->InitValue);
        ASSERT_TRUE(Await);
        EXPECT_EQ(Await->type(), I32);
        EXPECT_EQ(Await->category(), hir::PlaceCategory::Rvalue);
        EXPECT_EQ(Await->Operand->kind(), hir::HirExprKind::MoveSlot);
        const auto& Slot = Consume->LocalSlots[Await->TaskSlot.Index];
        EXPECT_EQ(Slot.Kind, hir::LocalSlotKind::AwaitTask);
        EXPECT_EQ(Slot.Type, Answer->Signature.ReturnType);
        EXPECT_TRUE(Slot.DropFlag.valid());
        const auto& Point = Consume->CoroutinePlan->SuspendPoints[Await->SuspendId];
        EXPECT_TRUE(Point.IsReachable);
        EXPECT_TRUE(std::ranges::contains(Point.LiveSlots, Await->TaskSlot));
        EXPECT_TRUE(std::ranges::contains(Point.LiveFlags, Slot.DropFlag));
        EXPECT_FALSE(Point.Cleanup.empty());
    }

    // async-result-storage. Await returns the referenced place with exactly the permissions of the result channel.
    TEST(CoroutineBindingTest, PreservesMutableAndReadonlyReferenceResults)
    {
        BuiltinSemaTestHarness Harness;
        const auto Mod = Harness.addSourceModule("app", R"ink(
async func read(x: &const i32) -> Task[&const i32] { return x; }
async func write(x: &i32) -> Task[&i32] { return x; }
async func exercise(x: &i32) -> Task[i32] { (await write(x)) = 7; return await read(x); }
)ink");
        ASSERT_TRUE(Mod);
        ASSERT_TRUE(bindCoroutineTemplates(*Harness.Session, *Mod));
        ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        const auto* Body = coroutineBody(Harness, *Mod, "exercise");
        ASSERT_TRUE(Body && Body->CoroutinePlan);
        ASSERT_EQ(Body->CoroutinePlan->SuspendPoints.size(), 2U);
        const auto* Assign = hir::dynCast<hir::HirAssignStmt>(Body->RootBlock->Statements.front());
        const auto* Return = hir::dynCast<hir::HirReturnStmt>(Body->RootBlock->Statements.back());
        ASSERT_TRUE(Assign && Return);
        ASSERT_TRUE(hir::dynCast<hir::HirAwaitExpr>(Assign->Target));
        ASSERT_TRUE(hir::dynCast<hir::HirAwaitExpr>(Return->Value));
        EXPECT_EQ(Assign->Target->category(), hir::PlaceCategory::MutablePlace);
        EXPECT_EQ(Return->Value->category(), hir::PlaceCategory::ConstPlace);
        EXPECT_EQ(Return->Value->type(), Assign->Target->type());
        expectCoroutineDiagnostic("async func bad() -> Task[&i32] { var x: i32 = 1; return x; }", core::DiagnosticKind::SemaDanglingDirectBorrow, "x");
    }

    // async-generators. A nested wait and yield have distinct suspension IDs even when they belong to the same statement.
    TEST(CoroutineBindingTest, RecordsEmptyAndAsyncGenerators)
    {
        BuiltinSemaTestHarness Harness;
        const auto Mod = Harness.addSourceModule("app", R"ink(
generator func empty() -> Generator[i32] {}
async func item() -> Task[i32] { return 9; }
async generator func stream() -> AsyncGenerator[i32] { yield await item(); yield 10; return; }
)ink");
        ASSERT_TRUE(Mod);
        ASSERT_TRUE(bindCoroutineTemplates(*Harness.Session, *Mod));
        ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        const auto* Empty = coroutineBody(Harness, *Mod, "empty");
        const auto* Stream = coroutineBody(Harness, *Mod, "stream");
        ASSERT_TRUE(Empty && Empty->CoroutinePlan && Stream && Stream->CoroutinePlan);
        const auto& Table = Harness.Session->typeTable();
        EXPECT_TRUE(Empty->CoroutinePlan->SuspendPoints.empty());
        EXPECT_EQ(Empty->CoroutinePlan->Kind, hir::CoroutineKind::Generator);
        const auto& Plan = *Stream->CoroutinePlan;
        EXPECT_EQ(Plan.Kind, hir::CoroutineKind::AsyncGenerator);
        EXPECT_EQ(Plan.BodyResultType, Table.builtinVoid());
        EXPECT_EQ(Plan.ElementType, Table.builtinInt(32U, hir::Signedness::Signed));
        EXPECT_EQ(Plan.HandleCtor.MethodDef, Harness.Session->wellKnownItems().require(WellKnownItemKind::AsyncGeneratorCtor));
        ASSERT_EQ(Plan.SuspendPoints.size(), 3U);
        const auto* First = hir::dynCast<hir::HirYieldStmt>(Stream->RootBlock->Statements.front());
        ASSERT_TRUE(First);
        const auto* Await = hir::dynCast<hir::HirAwaitExpr>(First->Value);
        ASSERT_TRUE(Await);
        EXPECT_EQ(Await->SuspendId, 0U);
        EXPECT_EQ(First->SuspendId, 1U);
        EXPECT_TRUE(std::ranges::contains(Plan.SuspendPoints[0].LiveSlots, Await->TaskSlot));
        EXPECT_FALSE(std::ranges::contains(Plan.SuspendPoints[1].LiveSlots, Await->TaskSlot));
        EXPECT_TRUE(Plan.SuspendPoints[2].IsReachable);
    }

    // A malformed prebound optional must fail before an adapter with an
    // incompatible calling convention can be handed off to code generation.
    TEST(CoroutineBindingTest, RejectsInvalidOptionalOperationsBeforeIteration)
    {
        for (const std::string_view Name : {"__construct__", "take", "hasValue"})
        {
            SCOPED_TRACE(Name);
            BuiltinSemaTestHarness Harness;
            const auto Mod = Harness.addSourceModule("app", R"ink(
async generator func values() -> AsyncGenerator[i32] { yield 1; }
async func consume() -> Task[void] { for await (n in values()) { _ = n; } }
)ink");
            ASSERT_TRUE(Mod);
            auto& Session = *Harness.Session;
            const auto Item = Session.typeTable().builtinInt(32U, hir::Signedness::Signed);
            ASSERT_TRUE(bindCoroutineIteration(Session, *Mod, Item));
            const auto Optional = Session.wellKnownItems().require(WellKnownItemKind::OptionalType);
            const auto Arg = hir::GenericArg::makeType(Item);
            const auto* Key = Session.internMonomorphKey({.TemplateDef = Optional, .CanonicalArgs = {&Arg, 1U}});
            hir::DefId Method;
            for (const auto& Header : Session.declHeadersInModule(*Mod))
            {
                if (Header.OwnerDef == Optional && core::NamePool::instance().text(Header.Name) == Name)
                {
                    Method = Header.Def;
                    break;
                }
            }
            ASSERT_TRUE(Method.valid());
            if (Name == "take")
            {
                Session.getMutableDeclHeader(Method)->IsAsync = true;
            }
            else if (Name == "hasValue")
            {
                const auto* Original = Session.findFunctionDetail(Method, Key);
                ASSERT_TRUE(Original);
                auto Detail = *Original;
                Detail.Signature.CanonicalSig.IsCVariadic = true;
                Session.storeFunctionDetail(Method, std::move(Detail), Key);
            }
            else
            {
                const auto Header = *Session.findLoadedDeclHeader(Method);
                const auto Other = Session.allocateDefId(*Mod, Header);
                const auto* Original = Session.findFunctionDetail(Method, Key);
                ASSERT_TRUE(Original);
                Session.storeFunctionDetail(Other, *Original, Key);
            }
            const auto Result = Harness.compile();
            EXPECT_FALSE(Result.Succeeded);
            EXPECT_TRUE(Result.HirModules.empty());
            INK_ASSERT_OK_AND_ASSIGN(const auto* Error, Harness.findUniqueDiagnostic(core::DiagnosticKind::SemaBootstrapLayoutMismatch));
            EXPECT_TRUE(core::formatDiagnosticMessage(*Error).Message.contains("optional")) << Harness.dumpDiagnostics();
        }
    }

    // async-for-await. The loop and a source-level next() share the same adapter and canonical constructor keys.
    TEST(CoroutineBindingTest, SharesNextAdapterAndKeepsGeneratorAcrossIterations)
    {
        BuiltinSemaTestHarness Harness;
        const auto Mod = Harness.addSourceModule("app", R"ink(
async generator func paced() -> AsyncGenerator[i32] { yield 1; yield 2; }
async func consume() -> Task[void] {
    for await (n in paced()) { if (n == 1) { continue; } break; }
}
async func direct() -> Task[i32] {
    var g = paced();
    var o = await g.next();
    if (o.hasValue()) { return o.take(); }
    return 0;
}
)ink");
        ASSERT_TRUE(Mod);
        auto& Session = *Harness.Session;
        const auto& Table = Session.typeTable();
        ASSERT_TRUE(bindCoroutineIteration(Session, *Mod, Table.builtinInt(32U, hir::Signedness::Signed)));
        ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        const auto* Consumer = coroutineBody(Harness, *Mod, "consume");
        const auto* Direct = coroutineBody(Harness, *Mod, "direct");
        ASSERT_TRUE(Consumer && Consumer->CoroutinePlan && Direct && Direct->CoroutinePlan);
        ASSERT_EQ(Consumer->CoroutinePlan->SuspendPoints.size(), 1U);
        const auto* Outer = hir::dynCast<hir::HirBlockStmt>(Consumer->RootBlock->Statements.front());
        ASSERT_TRUE(Outer && Outer->Statements.size() >= 2U);
        const auto* Source = hir::dynCast<hir::HirSlotInitStmt>(Outer->Statements.front());
        const auto* Loop = hir::dynCast<hir::HirWhileStmt>(Outer->Statements.back());
        ASSERT_TRUE(Source && Loop && Loop->BodyBlock && Loop->CondIsLiteralTrue);
        const auto& Point = Consumer->CoroutinePlan->SuspendPoints.front();
        EXPECT_TRUE(std::ranges::contains(Point.LiveSlots, Source->Slot));
        EXPECT_TRUE(std::ranges::contains(Point.LiveFlags, Consumer->LocalSlots[Source->Slot.Index].DropFlag));
        const auto* Fetch = hir::dynCast<hir::HirBlockStmt>(Loop->BodyBlock->Statements.front());
        ASSERT_TRUE(Fetch && Fetch->Statements.size() >= 3U);
        // Flow can prepend flag resets to a re-entered block.
        const auto FindAwait = [](const hir::HirBlockStmt& Block) -> const hir::HirAwaitExpr*
        {
            for (const auto* Statement : Block.Statements)
            {
                const auto* Init = hir::dynCast<hir::HirSlotInitStmt>(Statement);
                if (Init && Init->InitValue && Init->InitValue->kind() == hir::HirExprKind::Await)
                {
                    return hir::cast<hir::HirAwaitExpr>(Init->InitValue);
                }
            }
            return nullptr;
        };
        const auto* Await = FindAwait(*Fetch);
        ASSERT_TRUE(Await);
        EXPECT_TRUE(std::ranges::contains(Point.LiveSlots, Await->TaskSlot));
        const auto* Call = hir::dynCast<hir::HirCallExpr>(Await->Operand);
        ASSERT_TRUE(Call && Call->directTarget());
        const auto& Target = *Call->directTarget();
        EXPECT_EQ(Target.Callee, Session.wellKnownItems().require(WellKnownItemKind::AsyncGeneratorNext));
        EXPECT_EQ(Target.Instance, Table.get(Source->InitValue->type()).InstanceKey);
        const auto* Adapter = Session.findLoweredBody(BodyLookupKey{Target.Callee, Target.Instance});
        ASSERT_TRUE(Adapter && !Adapter->CoroutinePlan && Adapter->RootBlock->Statements.size() == 1U);
        const auto* Ret = hir::dynCast<hir::HirReturnStmt>(Adapter->RootBlock->Statements.front());
        ASSERT_TRUE(Ret);
        const auto* Next = hir::dynCast<hir::HirGeneratorNextExpr>(Ret->Value);
        ASSERT_TRUE(Next);
        EXPECT_EQ(Next->TaskCtor.InstanceKey, Table.get(Call->type()).InstanceKey);
        EXPECT_EQ(Next->EmptyCtor.InstanceKey, Table.get(Await->type()).InstanceKey);
        EXPECT_EQ(Next->ValueCtor.InstanceKey, Next->EmptyCtor.InstanceKey);
        EXPECT_NE(Next->EmptyCtor.MethodDef, Next->ValueCtor.MethodDef);
        const auto* DirectAwait = FindAwait(*Direct->RootBlock);
        ASSERT_TRUE(DirectAwait);
        const auto* Explicit = hir::dynCast<hir::HirCallExpr>(DirectAwait->Operand);
        ASSERT_TRUE(Explicit && Explicit->directTarget());
        EXPECT_EQ(Explicit->directTarget()->Callee, Target.Callee);
        EXPECT_EQ(Explicit->directTarget()->Instance, Target.Instance);
    }

    // async-for-await. An explicit await in the source precedes each next call. The pair is destructured once per iteration.
    TEST(CoroutineBindingTest, AwaitsSourceThenDestructuresEachPair)
    {
        BuiltinSemaTestHarness Harness;
        const auto Mod = Harness.addSourceModule("app", R"ink(
using Pair = tuple[i32, i32];
async generator func pairs() -> AsyncGenerator[Pair] { yield (1, 2); }
async func produce() -> Task[AsyncGenerator[Pair]] { return pairs(); }
async func sum() -> Task[i32] {
    var total: i32 = 0;
    for await ((x, y) in await produce()) { total += x + y; }
    return total;
}
)ink");
        ASSERT_TRUE(Mod && Harness.ParsedUnits.back().Succeeded) << Harness.dumpDiagnostics();
        auto& Session = *Harness.Session;
        auto& Table = Session.typeTable();
        const auto I32 = Table.builtinInt(32U, hir::Signedness::Signed);
        ASSERT_TRUE(bindCoroutineIteration(Session, *Mod, Table.internTuple(std::array{I32, I32})));
        ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        const auto* Sum = coroutineBody(Harness, *Mod, "sum");
        ASSERT_TRUE(Sum && Sum->CoroutinePlan);
        const auto Points = Sum->CoroutinePlan->SuspendPoints;
        ASSERT_EQ(Points.size(), 2U);
        EXPECT_TRUE(Points.front().IsReachable && Points.back().IsReachable);
        const auto IsGenerator = [&](const hir::HirLocalSlot& Slot)
        {
            return Slot.Kind == hir::LocalSlotKind::ScopeTemporary && Table.isGeneratorInstance(Slot.Type, hir::GeneratorKind::Async);
        };
        const auto Generator = std::ranges::find_if(Sum->LocalSlots, IsGenerator);
        ASSERT_NE(Generator, Sum->LocalSlots.end());
        EXPECT_TRUE(std::ranges::contains(Points.back().LiveSlots, Generator->Id));
        const auto FindSlot = [&](std::string_view Name)
        {
            return std::ranges::find(Sum->LocalSlots, core::NamePool::instance().intern(Name), &hir::HirLocalSlot::Name);
        };
        const auto X = FindSlot("x");
        const auto Y = FindSlot("y");
        ASSERT_TRUE(X != Sum->LocalSlots.end() && Y != Sum->LocalSlots.end());
        EXPECT_EQ(X->Type, I32);
        EXPECT_EQ(Y->Type, I32);
        EXPECT_FALSE(X->IsMutable || Y->IsMutable);
        EXPECT_EQ(X->DeclarationScope, Y->DeclarationScope);
        EXPECT_NE(X->DeclarationScope, Generator->DeclarationScope);
    }

    // async-for-await. Context, binding mode and owned source errors point to different parts of the header.
    TEST(CoroutineBindingTest, RejectsImplicitTaskUnwrapGeneratorBorrowAndReferenceBinding)
    {
        expectCoroutineDiagnostic("func f() -> void { for await (n in 0) {} }", core::DiagnosticKind::SemaInvalidAwaitContext, "await");
        expectCoroutineDiagnostic("async func f() -> Task[void] { for await (&n in 0) {} }", core::DiagnosticKind::SemaInvalidForAwaitBinding);
        expectCoroutineDiagnostic("async func f() -> Task[void] { for await (n: &const i32 in 0) {} }", core::DiagnosticKind::SemaInvalidForAwaitBinding, "&const i32");
        expectCoroutineDiagnostic("async func f(g: AsyncGenerator[i32]) -> Task[void] { for await (n in g) {} }", core::DiagnosticKind::SemaInvalidForAwaitSource, "g");
        expectCoroutineDiagnostic("async func f(g: Task[AsyncGenerator[i32]]) -> Task[void] { for await (n in move(g)) {} }", core::DiagnosticKind::SemaInvalidForAwaitSource, "move(g)");
        expectCoroutineDiagnostic("async func f(g: Generator[i32]) -> Task[void] { for await (n in move(g)) {} }", core::DiagnosticKind::SemaInvalidForAwaitSource, "move(g)");
    }

    // async-task. Only directly discarded task rvalues trigger unused_task.
    TEST(CoroutineBindingTest, WarnsOnlyOnImplicitTaskDiscard)
    {
        BuiltinSemaTestHarness Harness;
        const auto Mod = Harness.addSourceModule("app", R"ink(
async func idleTask() -> Task[void] {}
func run() -> void {
    idleTask();
    _ = idleTask();
    var t = idleTask();
    t;
    const f: func_ptr() -> Task[void] = idleTask;
    f();
}
)ink");
        ASSERT_TRUE(Mod);
        ASSERT_TRUE(bindCoroutineTemplates(*Harness.Session, *Mod));
        ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        EXPECT_EQ(Harness.countDiagnostic(core::DiagnosticKind::SemaWarnUnusedTask), 2U) << Harness.dumpDiagnostics();
    }

    // arch-sema-task-items. A known handle type alone does not authorize synthesizing its factory entry.
    TEST(CoroutineBindingTest, DoesNotInventAMissingConstructor)
    {
        BuiltinSemaTestHarness Harness;
        const auto Mod = Harness.addSourceModule("app", "async func start() -> Task[void] {}");
        ASSERT_TRUE(Mod);
        ASSERT_TRUE(bindCoroutineTemplates(*Harness.Session, *Mod, false));
        const auto Result = Harness.compile();
        EXPECT_FALSE(Result.Succeeded);
        EXPECT_TRUE(Result.HirModules.empty());
        INK_ASSERT_OK_AND_ASSIGN(const auto* Failure, Harness.findUniqueDiagnostic(core::DiagnosticKind::SemaBootstrapItemMissing));
        EXPECT_TRUE(core::formatDiagnosticMessage(*Failure).Message.contains("std.task"));
        EXPECT_FALSE(coroutineBody(Harness, *Mod, "start"));
    }

    // arch-sema-task-items. A template with the correct identity and an incompatible physical prefix is rejected.
    TEST(CoroutineBindingTest, RejectsInvalidPrivateHandleStorage)
    {
        BuiltinSemaTestHarness Harness;
        const auto Mod = Harness.addSourceModule("app", "async func start() -> Task[void] {}");
        ASSERT_TRUE(Mod);
        ASSERT_TRUE(bindCoroutineTemplates(*Harness.Session, *Mod));
        const auto Def = Harness.Session->wellKnownItems().require(WellKnownItemKind::TaskType);
        const auto Template = Harness.Session->typeTable().findNominal(Def);
        ASSERT_TRUE(Template);
        auto Invalid = *Harness.Session->layoutTable().findNominalInfo(*Template);
        Invalid.Fields = Invalid.Fields.first(1U);
        Harness.Session->storeNominalInfo(*Template, Invalid);
        const auto Result = Harness.compile();
        EXPECT_FALSE(Result.Succeeded);
        EXPECT_TRUE(Result.HirModules.empty());
        INK_ASSERT_OK_AND_ASSIGN(const auto* Failure, Harness.findUniqueDiagnostic(core::DiagnosticKind::SemaBootstrapLayoutMismatch));
        EXPECT_TRUE(core::formatDiagnosticMessage(*Failure).Message.contains("dispatch"));
    }

    // arch-hir-async. Preserve evaluation order, including the incomplete outer argument, across nested calls.
    TEST(CoroutineBindingTest, ReservesStorageBeforeNestedEvaluationAndHandsOffOnCall)
    {
        BuiltinSemaTestHarness Harness;
        const auto Mod = Harness.addSourceModule("app", R"ink(
struct File { func __deinit__(&self) -> void {} }
func send(port: i32, file: File) -> i32 { return port; }
async func port() -> Task[i32] { return 4; }
async func run() -> Task[i32] {
    const x = send(file = File(), port = send(file = File(), port = await port()));
    return x + await port();
}
)ink");
        ASSERT_TRUE(Mod && Harness.ParsedUnits.back().Succeeded) << Harness.dumpDiagnostics();
        ASSERT_TRUE(bindCoroutineTemplates(*Harness.Session, *Mod));
        ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        const auto* Body = coroutineBody(Harness, *Mod, "run");
        ASSERT_TRUE(Body && Body->CoroutinePlan);
        const auto& Plan = *Body->CoroutinePlan;
        ASSERT_EQ(Plan.SuspendPoints.size(), 2U);
        ASSERT_EQ(Plan.Reservations.size(), 4U);
        const auto* Init = hir::dynCast<hir::HirSlotInitStmt>(Body->RootBlock->Statements.front());
        ASSERT_TRUE(Init);
        const auto* Outer = hir::dynCast<hir::HirCallExpr>(Init->InitValue);
        ASSERT_TRUE(Outer && Outer->OrderedEvalArgs.size() == 2U);
        const auto* Inner = hir::dynCast<hir::HirCallExpr>(Outer->OrderedEvalArgs[1]);
        ASSERT_TRUE(Inner && Inner->OrderedEvalArgs.size() == 2U);
        const auto& First = Plan.SuspendPoints[0];
        ASSERT_EQ(First.PendingArgs.size(), 4U);
        for (std::uint32_t I = 0; I < Plan.Reservations.size(); ++I)
        {
            const auto& Reservation = Plan.Reservations[I];
            const auto* Call = I < 2U ? Outer : Inner;
            EXPECT_EQ(Reservation.Owner, Call);
            EXPECT_EQ(Reservation.Kind, hir::ReservationKind::Argument);
            EXPECT_EQ(Reservation.EvalIndex, I % 2U);
            EXPECT_EQ(Reservation.Slot, First.PendingArgs[I]);
            EXPECT_EQ(Body->LocalSlots[Reservation.Slot.Index].Type, Call->OrderedEvalArgs[I % 2U]->type());
            EXPECT_TRUE(std::ranges::contains(First.LiveSlots, Reservation.Slot));
        }
        using enum hir::SuspendCleanupKind;
        const std::array Expected{ArgumentStorage, PendingArg, ArgumentStorage, ArgumentStorage, PendingArg, ArgumentStorage};
        const std::array Indices{3U, 2U, 2U, 1U, 0U, 0U};
        ASSERT_GT(First.Cleanup.size(), Expected.size());
        for (std::size_t I = 0; I < Expected.size(); ++I)
        {
            EXPECT_EQ(First.Cleanup[I].Kind, Expected[I]);
            EXPECT_EQ(First.Cleanup[I].Value.Slot, First.PendingArgs[Indices[I]]);
        }
        EXPECT_EQ(First.Cleanup[Expected.size()].Kind, Scope);
        EXPECT_TRUE(Plan.SuspendPoints[1].PendingArgs.empty());
        EXPECT_EQ(Plan.SuspendPoints[1].Cleanup.front().Kind, Scope);
    }

    // async-cleanup. Placement new keeps the borrowed destination address alive without an allocation reservation.
    TEST(CoroutineBindingTest, PartialPlacementRecordsTheLocatedExternalAddress)
    {
        BuiltinSemaTestHarness Harness;
        const auto Mod = Harness.addSourceModule("app", R"ink(
struct File { func __deinit__(&self) -> void {} }
struct Packet { var file: File; var count: i32; }
async func run(raw: *Packet, child: Task[i32]) -> Task[void] {
    _ = new[raw] Packet(File(), await move(child));
}
)ink");
        ASSERT_TRUE(Mod);
        ASSERT_TRUE(bindCoroutineTemplates(*Harness.Session, *Mod));
        ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        const auto* Body = coroutineBody(Harness, *Mod, "run");
        ASSERT_TRUE(Body && Body->CoroutinePlan);
        const auto& Plan = *Body->CoroutinePlan;
        ASSERT_EQ(Plan.SuspendPoints.size(), 1U);
        EXPECT_TRUE(Plan.Reservations.empty());
        const auto& Point = Plan.SuspendPoints.front();
        ASSERT_EQ(Point.SavedPlaces.size(), 1U);
        const auto* Saved = hir::dynCast<hir::HirSlotRefExpr>(Point.SavedPlaces.front());
        ASSERT_TRUE(Saved);
        EXPECT_TRUE(std::ranges::contains(Point.LiveSlots, Saved->Slot));
        EXPECT_EQ(Body->LocalSlots[Saved->Slot.Index].Kind, hir::LocalSlotKind::StmtTemporary);
        ASSERT_FALSE(Point.Cleanup.empty());
        const auto& Part = Point.Cleanup.front();
        ASSERT_EQ(Part.Kind, hir::SuspendCleanupKind::InitializedPart);
        EXPECT_EQ(Part.Value.Slot, Saved->Slot);
        ASSERT_EQ(Part.Part.Steps.size(), 1U);
        EXPECT_EQ(Part.Part.Steps.front().FieldOrTupleOrdinal, 0U);
        EXPECT_FALSE(std::ranges::contains(Point.Cleanup, hir::SuspendCleanupKind::Allocation, &hir::HirSuspendCleanup::Kind));
    }

    // async-cleanup. Field ordinals come from the parameter map, not expression order. Only new owns the allocation.
    TEST(CoroutineBindingTest, TracksInitializedPartsSavedAddressesAndHeapOwnership)
    {
        BuiltinSemaTestHarness Harness;
        const auto Mod = Harness.addSourceModule("app", R"ink(
struct File { func __deinit__(&self) -> void {} }
struct Packet { var count: i32; var file: File; }
async func nextCount() -> Task[i32] { return 4; }
async func run() -> Task[void] {
    var packet = Packet(file = File(), count = await nextCount());
    packet.count = await nextCount();
    const other = new Packet(file = File(), count = await nextCount());
    delete other;
}
)ink");
        ASSERT_TRUE(Mod && Harness.ParsedUnits.back().Succeeded) << Harness.dumpDiagnostics();
        ASSERT_TRUE(bindCoroutineTemplates(*Harness.Session, *Mod));
        ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        const auto* Body = coroutineBody(Harness, *Mod, "run");
        ASSERT_TRUE(Body && Body->CoroutinePlan);
        const auto& Plan = *Body->CoroutinePlan;
        const auto Stmts = Body->RootBlock->Statements;
        ASSERT_EQ(Stmts.size(), 4U);
        ASSERT_EQ(Plan.SuspendPoints.size(), 3U);
        ASSERT_EQ(Plan.Reservations.size(), 1U);
        const auto* Local = hir::dynCast<hir::HirSlotInitStmt>(Stmts[0]);
        const auto* Assign = hir::dynCast<hir::HirAssignStmt>(Stmts[1]);
        const auto* Heap = hir::dynCast<hir::HirSlotInitStmt>(Stmts[2]);
        ASSERT_TRUE(Local && Assign && Heap);
        const auto& Allocation = Plan.Reservations.front();
        EXPECT_EQ(Allocation.Kind, hir::ReservationKind::Allocation);
        EXPECT_FALSE(Allocation.EvalIndex);
        EXPECT_EQ(Allocation.Owner, Heap->InitValue);
        ASSERT_EQ(Plan.SuspendPoints[1].SavedPlaces.size(), 1U);
        EXPECT_EQ(Plan.SuspendPoints[1].SavedPlaces[0], Assign->Target);
        for (const auto Id : {0U, 2U})
        {
            const auto& Point = Plan.SuspendPoints[Id];
            EXPECT_TRUE(Point.PendingArgs.empty());
            ASSERT_GE(Point.Cleanup.size(), 2U);
            const auto& First = Point.Cleanup[0];
            EXPECT_EQ(First.Kind, hir::SuspendCleanupKind::InitializedPart);
            EXPECT_EQ(First.Value.Slot, Id == 0U ? Local->Slot : Allocation.Slot);
            EXPECT_TRUE(std::ranges::contains(Point.LiveSlots, First.Value.Slot));
            ASSERT_EQ(First.Part.Steps.size(), 1U);
            EXPECT_EQ(First.Part.Steps[0].Kind, hir::PartialMoveStepKind::FieldOrTuple);
            EXPECT_EQ(First.Part.Steps[0].FieldOrTupleOrdinal, 1U);
            EXPECT_EQ(Point.Cleanup[1].Kind, Id == 0U ? hir::SuspendCleanupKind::Scope : hir::SuspendCleanupKind::Allocation);
        }
    }

    // async-cleanup. Cancel the temporary array during construction or while the child borrows its view.
    TEST(CoroutineBindingTest, DistinguishesPartialAndBorrowedTemporaryArrays)
    {
        BuiltinSemaTestHarness Harness;
        const auto Mod = Harness.addSourceModule("app", R"ink(
struct Mark { func __deinit__(&self) -> void {} }
async func getMark() -> Task[Mark] { return Mark(); }
async func useMarks(marks: slice[Mark]) -> Task[i32] { return 5; }
async generator func stream() -> AsyncGenerator[i32] {
    yield await useMarks([Mark(), await getMark()]);
    yield 6;
}
)ink");
        ASSERT_TRUE(Mod && Harness.ParsedUnits.back().Succeeded) << Harness.dumpDiagnostics();
        ASSERT_TRUE(bindCoroutineTemplates(*Harness.Session, *Mod));
        ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        const auto* Body = coroutineBody(Harness, *Mod, "stream");
        ASSERT_TRUE(Body && Body->CoroutinePlan);
        const auto Points = Body->CoroutinePlan->SuspendPoints;
        ASSERT_EQ(Points.size(), 4U);
        const auto* Yield = hir::dynCast<hir::HirYieldStmt>(Body->RootBlock->Statements.front());
        ASSERT_TRUE(Yield);
        ASSERT_EQ(Yield->StmtTemporaries.size(), 1U);
        const auto& Array = Yield->StmtTemporaries.front();
        ASSERT_TRUE(Array.ConditionFlag.valid());
        const auto& During = Points[0];
        const auto& After = Points[1];
        ASSERT_GE(During.Cleanup.size(), 3U);
        EXPECT_EQ(During.Cleanup[0].Kind, hir::SuspendCleanupKind::InitializedPart);
        EXPECT_EQ(During.Cleanup[0].Value.Slot, Array.Slot);
        ASSERT_EQ(During.Cleanup[0].Part.Steps.size(), 1U);
        EXPECT_EQ(During.Cleanup[0].Part.Steps[0].Kind, hir::PartialMoveStepKind::ConstArrayIndex);
        EXPECT_EQ(During.Cleanup[0].Part.Steps[0].ConstArrayIndex, 0U);
        EXPECT_EQ(During.Cleanup[1].Kind, hir::SuspendCleanupKind::ArgumentStorage);
        EXPECT_TRUE(std::ranges::contains(During.LiveSlots, Array.Slot));
        EXPECT_TRUE(After.PendingArgs.empty());
        ASSERT_FALSE(After.Cleanup.empty());
        EXPECT_EQ(After.Cleanup[0].Kind, hir::SuspendCleanupKind::Temporary);
        EXPECT_EQ(After.Cleanup[0].Value.Slot, Array.Slot);
        EXPECT_EQ(After.Cleanup[0].Value.ConditionFlag, Array.ConditionFlag);
        EXPECT_TRUE(std::ranges::contains(After.LiveFlags, Array.ConditionFlag));
        for (const auto& Point : Points.last(2U))
        {
            EXPECT_FALSE(std::ranges::contains(Point.LiveSlots, Array.Slot));
            EXPECT_FALSE(std::ranges::contains(Point.LiveFlags, Array.ConditionFlag));
            EXPECT_FALSE(std::ranges::contains(Point.Cleanup, hir::SuspendCleanupKind::Temporary, &hir::HirSuspendCleanup::Kind));
        }
    }

    // async-frame. A static loop point is reused. Register the defer and acquire the address before the second wait.
    TEST(CoroutineBindingTest, KeepsLoopAddressesAndDeferPrefixesSeparate)
    {
        BuiltinSemaTestHarness Harness;
        const auto Mod = Harness.addSourceModule("app", R"ink(
async func again() -> Task[bool] { return false; }
async func item() -> Task[i32] { return 1; }
async func run(c: bool, i: usize) -> Task[i32] {
    var a: array[i32, 2] = [0, 1];
    while (c && await again()) {
        defer { _ = a; }
        a[i] = await item();
    }
    return a[i];
    _ = await item();
}
)ink");
        ASSERT_TRUE(Mod && Harness.ParsedUnits.back().Succeeded) << Harness.dumpDiagnostics();
        ASSERT_TRUE(bindCoroutineTemplates(*Harness.Session, *Mod));
        ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        const auto* Body = coroutineBody(Harness, *Mod, "run");
        ASSERT_TRUE(Body && Body->CoroutinePlan);
        const auto Points = Body->CoroutinePlan->SuspendPoints;
        ASSERT_EQ(Points.size(), 3U);
        ASSERT_TRUE(Points[0].IsReachable && Points[1].IsReachable);
        ASSERT_FALSE(Points[0].Cleanup.empty());
        EXPECT_EQ(Points[0].Cleanup.front().DeferEnd, 0U);
        EXPECT_TRUE(Points[0].SavedPlaces.empty());
        ASSERT_FALSE(Points[1].Cleanup.empty());
        EXPECT_EQ(Points[1].Cleanup.front().DeferEnd, 1U);
        ASSERT_EQ(Points[1].SavedPlaces.size(), 1U);
        const auto* Element = hir::dynCast<hir::HirArrayOrSliceIndexExpr>(Points[1].SavedPlaces.front());
        ASSERT_TRUE(Element);
        const auto* Root = hir::dynCast<hir::HirSlotRefExpr>(Element->Base);
        ASSERT_TRUE(Root);
        EXPECT_TRUE(std::ranges::contains(Points[1].LiveSlots, Root->Slot));
        EXPECT_FALSE(Points[2].IsReachable);
        EXPECT_TRUE(Points[2].LiveSlots.empty() && Points[2].LiveFlags.empty() && Points[2].Cleanup.empty());
    }

    // async-frame. A scalar replaced on both arms is dead. A scalar read on one arm remains live.
    TEST(CoroutineBindingTest, PrunesDeadAndOverwrittenSlotsPerContinuation)
    {
        BuiltinSemaTestHarness Harness;
        const auto Mod = Harness.addSourceModule("app", R"ink(
async func pause() -> Task[void] {}
async func run(c: bool) -> Task[i32] {
    var retired: i32 = 8;
    var replaced: i32 = retired;
    var replacedArray: array[i32, 2] = [1, 2];
    var kept: i32 = 3;
    await pause();
    if (c) { replaced = 1; } else { replaced = 2; kept = 9; }
    replacedArray = [4, 5];
    const answer = kept + replaced + replacedArray[0];
    await pause();
    return answer;
}
)ink");
        ASSERT_TRUE(Mod && Harness.ParsedUnits.back().Succeeded) << Harness.dumpDiagnostics();
        ASSERT_TRUE(bindCoroutineTemplates(*Harness.Session, *Mod));
        ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        const auto* Body = coroutineBody(Harness, *Mod, "run");
        ASSERT_TRUE(Body && Body->CoroutinePlan);
        const auto Points = Body->CoroutinePlan->SuspendPoints;
        ASSERT_EQ(Points.size(), 2U);
        for (const std::string_view Name : {"retired", "replaced", "replacedArray", "kept", "c", "answer"})
        {
            SCOPED_TRACE(Name);
            const auto* Slot = namedSlot(*Body, Name);
            ASSERT_TRUE(Slot);
            EXPECT_EQ(std::ranges::contains(Points[0].LiveSlots, Slot->Id), Name == "kept" || Name == "c");
            EXPECT_EQ(std::ranges::contains(Points[1].LiveSlots, Slot->Id), Name == "answer");
        }
    }

    // escape-lifetime. A whole-slot rebuild restores direct borrows after a move, but only until the declaration's scope ends.
    TEST(CoroutineBindingTest, PreservesMovedStorageThroughRebuildAndEndsItAtScopeExit)
    {
        BuiltinSemaTestHarness Harness;
        const auto Mod = Harness.addSourceModule("app", R"ink(
async func pause() -> Task[void] {}
async func run(active: bool) -> Task[i32] {
    var result: i32 = 0;
    if (active) {
        var x: i32 = 1;
        const p = &x;
        _ = move(x);
        await pause();
        x = 2;
        result = *p;
    }
    await pause();
    return result;
}
)ink");
        ASSERT_TRUE(Mod && Harness.ParsedUnits.back().Succeeded) << Harness.dumpDiagnostics();
        ASSERT_TRUE(bindCoroutineTemplates(*Harness.Session, *Mod));
        ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        const auto* Body = coroutineBody(Harness, *Mod, "run");
        ASSERT_TRUE(Body && Body->CoroutinePlan);
        const auto Points = Body->CoroutinePlan->SuspendPoints;
        ASSERT_EQ(Points.size(), 2U);
        for (const auto* Name : {"x", "p"})
        {
            SCOPED_TRACE(Name);
            const auto* Slot = namedSlot(*Body, Name);
            ASSERT_TRUE(Slot);
            EXPECT_TRUE(std::ranges::contains(Points[0].LiveSlots, Slot->Id));
            EXPECT_FALSE(std::ranges::contains(Points[1].LiveSlots, Slot->Id));
        }
    }

    // async-frame. A borrowed scalar argument is live until its child completes and expires before another await.
    TEST(CoroutineBindingTest, EndsBorrowedTemporaryAtFullExpression)
    {
        BuiltinSemaTestHarness Harness;
        const auto Mod = Harness.addSourceModule("app", R"ink(
async func inspect(x: &const i32) -> Task[i32] { return x; }
async func pause() -> Task[void] {}
async func run() -> Task[i32] {
    const result = await inspect(17);
    await pause();
    return result;
}
)ink");
        ASSERT_TRUE(Mod && Harness.ParsedUnits.back().Succeeded) << Harness.dumpDiagnostics();
        ASSERT_TRUE(bindCoroutineTemplates(*Harness.Session, *Mod));
        ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        const auto* Body = coroutineBody(Harness, *Mod, "run");
        ASSERT_TRUE(Body && Body->CoroutinePlan);
        const auto Points = Body->CoroutinePlan->SuspendPoints;
        ASSERT_EQ(Points.size(), 2U);
        const auto IsTemporary = [&](hir::LocalSlotId Slot)
        {
            return Body->LocalSlots[Slot.Index].Kind == hir::LocalSlotKind::StmtTemporary;
        };
        EXPECT_TRUE(std::ranges::any_of(Points[0].LiveSlots, IsTemporary));
        EXPECT_FALSE(std::ranges::any_of(Points[1].LiveSlots, IsTemporary));
    }

    // async-frame. Only the continue edge reaches another read of seed. The break and the final yield bypass it.
    TEST(CoroutineBindingTest, SolvesContinueAndBreakEdgesForEachYield)
    {
        BuiltinSemaTestHarness Harness;
        const auto Mod = Harness.addSourceModule("app", R"ink(
generator func run(c: bool) -> Generator[i32] {
    var seed: i32 = 10;
    while (true) {
        _ = seed;
        if (c) { yield 1; continue; }
        yield 2;
        break;
    }
    yield 3;
}
)ink");
        ASSERT_TRUE(Mod && Harness.ParsedUnits.back().Succeeded) << Harness.dumpDiagnostics();
        ASSERT_TRUE(bindCoroutineTemplates(*Harness.Session, *Mod));
        ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        const auto* Body = coroutineBody(Harness, *Mod, "run");
        ASSERT_TRUE(Body && Body->CoroutinePlan);
        const auto Points = Body->CoroutinePlan->SuspendPoints;
        const auto* Seed = namedSlot(*Body, "seed");
        ASSERT_TRUE(Seed);
        ASSERT_EQ(Points.size(), 3U);
        EXPECT_TRUE(std::ranges::contains(Points[0].LiveSlots, Seed->Id));
        EXPECT_TRUE(Points[1].LiveSlots.empty());
        EXPECT_TRUE(Points[2].LiveSlots.empty());
    }

    // async-frame. A child, defer and destructor each keep storage alive. A moved slot contributes its false flag alone.
    TEST(CoroutineBindingTest, PreservesChildBorrowAndExitOnlyStorage)
    {
        BuiltinSemaTestHarness Harness;
        const auto Mod = Harness.addSourceModule("app", R"ink(
struct File { func __deinit__(&self) -> void {} }
func consume(value: File) -> void {}
async func inspect(x: &const i32) -> Task[i32] { return x; }
async func run() -> Task[i32] {
    var borrowed: i32 = 4;
    var captured: i32 = 5;
    var owned = File();
    var sent = File();
    consume(move(sent));
    defer { _ = captured; }
    return await inspect(borrowed);
}
)ink");
        ASSERT_TRUE(Mod && Harness.ParsedUnits.back().Succeeded) << Harness.dumpDiagnostics();
        ASSERT_TRUE(bindCoroutineTemplates(*Harness.Session, *Mod));
        ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        const auto* Body = coroutineBody(Harness, *Mod, "run");
        ASSERT_TRUE(Body && Body->CoroutinePlan);
        const auto Points = Body->CoroutinePlan->SuspendPoints;
        ASSERT_EQ(Points.size(), 1U);
        for (const std::string_view Name : {"borrowed", "captured", "owned", "sent"})
        {
            SCOPED_TRACE(Name);
            const auto* Slot = namedSlot(*Body, Name);
            ASSERT_TRUE(Slot);
            EXPECT_EQ(std::ranges::contains(Points[0].LiveSlots, Slot->Id), Name != "sent");
            if (Slot->DropFlag.valid())
            {
                EXPECT_TRUE(std::ranges::contains(Points[0].LiveFlags, Slot->DropFlag));
            }
        }
    }

    // async-frame. Even without child cleanup a partially initialized array retains its completed trivial element.
    TEST(CoroutineBindingTest, KeepsTrivialPartialArrayBeforeInitializationCompletes)
    {
        BuiltinSemaTestHarness Harness;
        const auto Mod = Harness.addSourceModule("app", R"ink(
async func item() -> Task[i32] { return 5; }
async func run() -> Task[i32] {
    var data: array[i32, 2] = [3, await item()];
    return data[0] + data[1];
}
)ink");
        ASSERT_TRUE(Mod && Harness.ParsedUnits.back().Succeeded) << Harness.dumpDiagnostics();
        ASSERT_TRUE(bindCoroutineTemplates(*Harness.Session, *Mod));
        ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        const auto* Body = coroutineBody(Harness, *Mod, "run");
        ASSERT_TRUE(Body && Body->CoroutinePlan);
        const auto Points = Body->CoroutinePlan->SuspendPoints;
        ASSERT_EQ(Points.size(), 1U);
        const auto* Data = namedSlot(*Body, "data");
        ASSERT_TRUE(Data);
        EXPECT_TRUE(std::ranges::contains(Points[0].LiveSlots, Data->Id));
        EXPECT_FALSE(std::ranges::contains(Points[0].Cleanup, hir::SuspendCleanupKind::InitializedPart, &hir::HirSuspendCleanup::Kind));
    }

    // async-frame. Match the bound nominal guard, including an anonymous owner, but ignore a borrow or a moved-from owner.
    TEST(CoroutineBindingTest, WarnsForLiveAnonymousGuardByDeclarationIdentity)
    {
        BuiltinSemaTestHarness Harness;
        const std::string Text = R"ink(
struct MutexGuard {}
async func idle() -> Task[void] {}
func release(x: BoundGuard) -> void {}
async func run(g: BoundGuard, h: &const BoundGuard) -> Task[void] {
    release(move(g));
    const _ = MutexGuard();
    await idle();
    const _ = BoundGuard();
    await idle();
}
)ink";
        const auto Mod = Harness.addSourceModule("app", Text);
        ASSERT_TRUE(Mod && Harness.ParsedUnits.back().Succeeded) << Harness.dumpDiagnostics();
        ASSERT_TRUE(bindCoroutineTemplates(*Harness.Session, *Mod));
        auto& Session = *Harness.Session;
        const auto* Source = Session.getSourceModule(*Mod);
        const auto Root = Source->rootScope();
        const auto Name = core::NamePool::instance().intern("BoundGuard");
        const auto Guard = Session.allocateDefId(*Mod, {.OwnerDef = Source->moduleDef(), .LexicalScope = Root, .Kind = SemDeclKind::Struct, .Name = Name, .Visibility = frontend::ast::VisibilityKind::Public, .IsSynthesized = true, .Origin = {.Source = Source->sourceId()}});
        ASSERT_TRUE(Session.nameResolver().declareSymbol(Root, Name, {.Def = Guard, .IsImported = true}, Source->sourceId(), {}));
        ASSERT_TRUE(Session.wellKnownItems().bind(WellKnownItemKind::MutexGuardType, Guard));
        const auto Type = Session.typeTable().internNominal(Guard, hir::TypeFlags::HasTrivialDrop);
        Session.storeNominalInfo(Type, {.Type = Type});
        ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        INK_ASSERT_OK_AND_ASSIGN(const auto* Diagnostic, Harness.findUniqueDiagnostic(core::DiagnosticKind::SemaWarnSuspendWithLock));
        EXPECT_EQ(Diagnostic->Span.getBegin().getByteOffset(), Text.rfind("await"));
        ASSERT_EQ(Diagnostic->Related.size(), 1U);
        EXPECT_TRUE(core::sourceTextInRange(Text, Diagnostic->Related[0].Span).contains("BoundGuard()"));
    }

    // async-task. Reject invalid declarations and item types as soon as their signatures are formed.
    TEST(CoroutineBindingTest, RejectsWrongIdentityPhaseAndValueEligibility)
    {
        using enum core::DiagnosticKind;
        expectSourceDiagnostic("struct Task {} async func fake() -> Task { return; }", SemaInvalidAsyncReturnType);
        expectCoroutineDiagnostic("comptime async func bad() -> Task[void] {}", SemaInvalidAsyncDeclaration, "async");
        expectCoroutineDiagnostic("generator func bad() -> Generator[i32];", SemaInvalidGeneratorDeclaration, "generator");
        expectCoroutineDiagnostic("async generator func bad() -> Generator[i32] {}", SemaInvalidGeneratorType, "Generator[i32]");
        expectCoroutineDiagnostic("generator func bad() -> Generator[&i32] {}", SemaInvalidGeneratorType, "&i32");
        expectCoroutineDiagnostic("generator func bad() -> Generator[void] {}", SemaInvalidGeneratorType, "void");
        expectCoroutineDiagnostic("#[nonmovable] struct Fixed {} using Bad = Task[Fixed];", SemaUnsupportedTaskResult, "Fixed");
        expectCoroutineDiagnostic("using Bad = Task[type];", SemaUnsupportedTaskResult, "type");
    }

    // arch-sema-suspend. Cancellation and generator destruction run defer before any rebuild on the continuation.
    TEST(CoroutineBindingTest, ChecksDeferredBorrowAtSuspensionBeforeRebuild)
    {
        for (const bool Generator : {false, true})
        {
            for (const bool RebuildFirst : {false, true})
            {
                BuiltinSemaTestHarness Harness;
                std::string Text = "func consume(value: i32) -> void {} async func pause() -> Task[void] {} ";
                Text += Generator ? "generator func run() -> Generator[i32] { " : "async func run() -> Task[void] { ";
                Text += "var x: i32 = 1; const p = &x; defer { _ = *p; } consume(move(x)); ";
                const std::string Suspend = Generator ? "yield 1; " : "await pause(); ";
                Text += RebuildFirst ? "x = 2; " + Suspend : Suspend + "x = 2; ";
                Text += "}";
                SCOPED_TRACE(Text);
                const auto Mod = Harness.addSourceModule("app", Text);
                ASSERT_TRUE(Mod && Harness.ParsedUnits.back().Succeeded) << Harness.dumpDiagnostics();
                ASSERT_TRUE(bindCoroutineTemplates(*Harness.Session, *Mod));
                const auto Result = Harness.compile();
                ASSERT_EQ(Result.Succeeded, RebuildFirst) << Harness.dumpDiagnostics();
                if (!RebuildFirst)
                {
                    EXPECT_TRUE(Result.HirModules.empty());
                    INK_ASSERT_OK_AND_ASSIGN(const auto* Error, Harness.findUniqueDiagnostic(core::DiagnosticKind::SemaInvalidatedAliasAccess));
                    EXPECT_EQ(core::sourceTextInRange(Text, Error->Span), "*p");
                    ASSERT_EQ(Error->Related.size(), 2U);
                    EXPECT_EQ(Error->Related[0].Kind, core::DiagnosticRelatedKind::BorrowedHere);
                    EXPECT_EQ(Error->Related[1].Kind, core::DiagnosticRelatedKind::FirstMovedHere);
                }
            }
        }
    }

    // A placement new after a suspension cannot run on the cancellation or generator destruction edge.
    TEST(CoroutineBindingTest, CancellationChecksManualMoveBeforeLaterReconstruction)
    {
        using enum core::DiagnosticKind;
        expectCoroutineDiagnostic("async func f(t: Task[i32]) -> Task[i32] { var x: i32 = 1; const p = &x; _ = move(*p); const n = await move(t); _ = new[p] i32(4); return n; }", SemaUnrestoredManualMove, "await");
        expectCoroutineDiagnostic("generator func f() -> Generator[i32] { var x: i32 = 1; const p = &x; _ = move(*p); yield 8; _ = new[p] i32(4); }", SemaUnrestoredManualMove);
    }

    // async-await and async-yield. Context errors point at the keyword and do not produce a partial coroutine body.
    TEST(CoroutineBindingTest, RejectsIllegalSuspensionAndGeneratorTermination)
    {
        using enum core::DiagnosticKind;
        expectCoroutineDiagnostic("func bad() -> void { await 1; }", SemaInvalidAwaitContext, "await");
        expectCoroutineDiagnostic("async func bad() -> Task[void] { defer { await bad(); } }", SemaInvalidAwaitContext, "await");
        expectCoroutineDiagnostic("async func bad() -> Task[void] { await 1; }", SemaInvalidAwaitOperand, "1");
        expectCoroutineDiagnostic("async func bad(t: Task[void]) -> Task[void] { await t; }", SemaInvalidAwaitOperand, "t");
        expectCoroutineDiagnostic("generator func bad() -> Generator[i32] { yield; }", SemaInvalidGeneratorStatement, "yield");
        expectCoroutineDiagnostic("generator func bad() -> Generator[i32] { defer { yield 1; } }", SemaInvalidGeneratorStatement, "yield");
        expectCoroutineDiagnostic("func done() -> void {} generator func bad() -> Generator[i32] { return done(); }", SemaInvalidGeneratorStatement);
    }

    // Stage 4 coroutine specifics: generic async/generator declarations, generic alias, user same-name Task, Task[void], ref and interface view results, nested Task[Task[T]], SFINAE vs body error, typeof vs comptime call, interface impl, and lexical #[allow].
    TEST(CoroutineBindingTest, Stage4GenericCoroutineBindingSfinaeComptimeAndInterfaceImpl)
    {
        // 1. Generic async/generator functions, generic alias MyTask[T], Task[void], &T / &const T, interface view, nested Task[Task[T]], interface implementation, and lexical #[allow] suppression.
        {
            BuiltinSemaTestHarness Harness;
            const auto Mod = Harness.addSourceModule("app", R"ink(
template[T: type]
using MyTask = Task[T];

interface Reader
{
    func read(&const self) -> i32;
}

struct Box : Reader
{
    var v: i32;
    public func read(&const self) -> i32 { return self.v; }
}

interface AsyncProducer
{
    func produce(&const self) -> Task[i32];
}

template[T: type]
struct Producer : AsyncProducer
{
    var val: T;
    public async func produce(&const self) -> Task[i32] { return 1; }
}

template[T: type]
async func wrapValue(x: T) -> MyTask[T] { return x; }

template[T: type]
async func unitTask(x: T) -> Task[void] { _ = x; }

template[T: type]
async func mutRefTask(x: &T) -> Task[&T] { return x; }

template[T: type]
async func constRefTask(x: &const T) -> Task[&const T] { return x; }

async func viewTask(r: &const Reader) -> Task[&const Reader] { return r; }

template[T: type]
async func nestedTask(x: T) -> Task[Task[T]] { return wrapValue(x); }

template[T: type]
generator func singleGen(x: T) -> Generator[T] { yield x; }

#[deprecated("old-async")]
async func deprecatedAsync() -> Task[i32] { return 7; }

#[allow(deprecated)]
async func driver(x: &i32, b: &const Box) -> Task[i32]
{
    var t0: (typeof(wrapValue(cast[i32](1)))) = wrapValue(cast[i32](2));
    _ = await move(t0);
    await unitTask(cast[i32](1));
    (await mutRefTask(x)) = 9;
    const c = await constRefTask(x);
    const v: &const Reader = await viewTask(b);
    var inner = await nestedTask(cast[i32](3));
    const n = await move(inner);
    var g = singleGen(cast[i32](4));
    _ = g;
    const p = Producer[i32](5);
    const pr = await p.produce();
    const dep = await deprecatedAsync();
    return c + v.read() + n + pr + dep;
}
)ink");
            ASSERT_TRUE(Mod && Harness.ParsedUnits.back().Succeeded) << Harness.dumpDiagnostics();
            ASSERT_TRUE(bindCoroutineTemplates(*Harness.Session, *Mod));
            ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
            EXPECT_EQ(Harness.countDiagnostic(core::DiagnosticKind::SemaWarnDeprecatedUse), 0U) << Harness.dumpDiagnostics();
        }

        // 2. SFINAE eliminates failing generic coroutine overload while body error on selected coroutine is a hard error.
        {
            BuiltinSemaTestHarness Harness;
            const auto Mod = Harness.addSourceModule("app", R"ink(
template[T: type]
async func pickCoro(x: T) -> Task[T.Missing] { _ = x; return 0; }
async func pickCoro(x: i32) -> Task[i32] { return x + 1; }
async func run() -> Task[i32] { return await pickCoro(5); }
)ink");
            ASSERT_TRUE(Mod);
            ASSERT_TRUE(bindCoroutineTemplates(*Harness.Session, *Mod));
            ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        }

        expectCoroutineDiagnostic(R"ink(
template[T: type]
async func badBody(x: T) -> Task[i32] { return x.missingMember; }
async func run() -> Task[i32] { return await badBody(1); }
)ink",
                                  core::DiagnosticKind::SemaMemberNotFound);

        // 3. Calling an async function during compile-time evaluation is forbidden (INK-S0901), whereas typeof(coro()) is allowed.
        expectCoroutineDiagnostic(R"ink(
async func ctForbidden() -> Task[i32] { return 1; }
comptime const Bad: Task[i32] = ctForbidden();
)ink",
                                  core::DiagnosticKind::SemaComptimeForbiddenOperation);

        // 4. Generic generator with illegal element type (e.g. void) is rejected.
        expectCoroutineDiagnostic(R"ink(
template[T: type]
generator func genOf() -> Generator[T] {}
func use() -> Generator[void] { return genOf[void](); }
)ink",
                                  core::DiagnosticKind::SemaInvalidGeneratorType);

        // 5. User same-name Task[T] does NOT get mistaken for well-known std.task.Task[T].
        expectSourceDiagnostic(R"ink(
template[T: type]
struct Task { var v: T; }
async func fake() -> Task[i32] { return 1; }
)ink",
                               core::DiagnosticKind::SemaInvalidAsyncReturnType);
    }

    // Verify SemaWarnSuspendWithLock fires for RwLockReadGuard and RwLockWriteGuard across await, while AsyncMutexGuard is allowed across await.
    TEST(CoroutineBindingTest, WarnsForRwLockAndAsyncMutexGuardsAcrossSuspend)
    {
        for (const auto& [Kind, ExpectedWarnings] : std::array<std::pair<WellKnownItemKind, std::size_t>, 3U>{{
                 {WellKnownItemKind::RwLockReadGuardType, 1U},
                 {WellKnownItemKind::RwLockWriteGuardType, 1U},
                 {WellKnownItemKind::AsyncMutexGuardType, 0U},
             }})
        {
            BuiltinSemaTestHarness Harness;
            const std::string Text = R"ink(
async func idle() -> Task[void] {}
async func run() -> Task[void] {
    const _ = BoundGuard();
    await idle();
}
)ink";
            const auto Mod = Harness.addSourceModule("app", Text);
            ASSERT_TRUE(Mod && Harness.ParsedUnits.back().Succeeded) << Harness.dumpDiagnostics();
            ASSERT_TRUE(bindCoroutineTemplates(*Harness.Session, *Mod));
            auto& Session = *Harness.Session;
            const auto* Source = Session.getSourceModule(*Mod);
            const auto Root = Source->rootScope();
            const auto Name = core::NamePool::instance().intern("BoundGuard");
            const auto Guard = Session.allocateDefId(*Mod, {.OwnerDef = Source->moduleDef(), .LexicalScope = Root, .Kind = SemDeclKind::Struct, .Name = Name, .Visibility = frontend::ast::VisibilityKind::Public, .IsSynthesized = true, .Origin = {.Source = Source->sourceId()}});
            ASSERT_TRUE(Session.nameResolver().declareSymbol(Root, Name, {.Def = Guard, .IsImported = true}, Source->sourceId(), {}));
            ASSERT_TRUE(Session.wellKnownItems().bind(Kind, Guard));
            const auto Type = Session.typeTable().internNominal(Guard, hir::TypeFlags::HasTrivialDrop);
            Session.storeNominalInfo(Type, {.Type = Type});
            ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
            EXPECT_EQ(Harness.countDiagnostic(core::DiagnosticKind::SemaWarnSuspendWithLock), ExpectedWarnings) << Harness.dumpDiagnostics();
        }
    }

    // Verify SemaGuardOutlivesMutex (INK-S0851) and SemaWarnDiscardedLock (INK-S9022) cover RwLock guards and AsyncMutex.tryLock via the real stdlib binders.
    TEST(CoroutineBindingTest, ChecksRwLockGuardLifetimeAndDiscardedAsyncTryLock)
    {
        const std::string ConcurrencyStubs = R"ink(
template[T: type] public struct optional {
    public var v: T;
    public func __construct__(&self, v: T) -> void { self.v = move(v); }
}
public struct RawMutexGuard {}
public struct RawMutex {
    public func lock(&const self) -> RawMutexGuard { return RawMutexGuard(); }
    public func tryLock(&const self) -> optional[RawMutexGuard] { return optional[RawMutexGuard](RawMutexGuard()); }
}
template[T: type] public struct MutexGuard {}
template[T: type] public struct Mutex {
    public func lock(&const self) -> MutexGuard[T] { return MutexGuard[T](); }
    public func tryLock(&const self) -> optional[MutexGuard[T]] { return optional[MutexGuard[T]](MutexGuard[T]()); }
}
template[T: type] public struct RwLockReadGuard {
    public func __deinit__(&self) -> void {}
}
template[T: type] public struct RwLockWriteGuard {
    public func __deinit__(&self) -> void {}
}
template[T: type] public struct RwLock {
    public func read(&const self) -> RwLockReadGuard[T] { return RwLockReadGuard[T](); }
    public func tryRead(&const self) -> optional[RwLockReadGuard[T]] { return optional[RwLockReadGuard[T]](RwLockReadGuard[T]()); }
    public func write(&const self) -> RwLockWriteGuard[T] { return RwLockWriteGuard[T](); }
    public func tryWrite(&const self) -> optional[RwLockWriteGuard[T]] { return optional[RwLockWriteGuard[T]](RwLockWriteGuard[T]()); }
    public func __deinit__(&self) -> void {}
}
)ink";

        // 1. RwLockReadGuard declared before RwLock triggers INK-S0851 (SemaGuardOutlivesMutex).
        {
            SemaSessionOptions Opts;
            Opts.AuthorizedStdPackage = "std.concurrency";
            BuiltinSemaTestHarness Harness(Opts);
            const auto Mod = Harness.addSourceModule("std.concurrency", ConcurrencyStubs + R"ink(
func badOrder() -> void {
    var g: RwLockReadGuard[i32];
    var rw = RwLock[i32]();
    g = rw.read();
    _ = &g;
}
)ink",
                                                     "std.concurrency");
            ASSERT_TRUE(Mod && Harness.ParsedUnits.back().Succeeded) << Harness.dumpDiagnostics();
            const auto Res = Harness.compile();
            ASSERT_FALSE(Res.Succeeded) << Harness.dumpDiagnostics();
            EXPECT_EQ(Harness.countDiagnostic(core::DiagnosticKind::SemaGuardOutlivesMutex), 1U) << Harness.dumpDiagnostics();
        }

        // 2. Discarding RwLock.read/write/tryRead/tryWrite triggers INK-S9022 (SemaWarnDiscardedLock).
        {
            SemaSessionOptions Opts;
            Opts.AuthorizedStdPackage = "std.concurrency";
            BuiltinSemaTestHarness Harness(Opts);
            const auto Mod = Harness.addSourceModule("std.concurrency", ConcurrencyStubs + R"ink(
func discardedRwLocks() -> void {
    var rw = RwLock[i32]();
    _ = rw.read();
    _ = rw.write();
    _ = rw.tryRead();
    _ = rw.tryWrite();
}
)ink",
                                                     "std.concurrency");
            ASSERT_TRUE(Mod && Harness.ParsedUnits.back().Succeeded) << Harness.dumpDiagnostics();
            ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
            EXPECT_EQ(Harness.countDiagnostic(core::DiagnosticKind::SemaWarnDiscardedLock), 4U) << Harness.dumpDiagnostics();
        }

        // 3. Discarding AsyncMutex.tryLock triggers INK-S9022 (SemaWarnDiscardedLock) via bindTaskSyncModuleDeclarations.
        {
            SemaSessionOptions Opts;
            Opts.AuthorizedStdPackage = "std.task";
            BuiltinSemaTestHarness Harness(Opts);
            const auto Mod = Harness.addSourceModule("std.task.sync", R"ink(
template[T: type] public struct optional {
    public var v: T;
    public func __construct__(&self, v: T) -> void { self.v = move(v); }
}
template[T: type] public struct AsyncMutexGuard {}
template[T: type] public struct AsyncMutex {
    public func lock(&const self) -> AsyncMutexGuard[T] { return AsyncMutexGuard[T](); }
    public func tryLock(&const self) -> optional[AsyncMutexGuard[T]] { return optional[AsyncMutexGuard[T]](AsyncMutexGuard[T]()); }
}
func discardedAsyncTryLock() -> void {
    var am = AsyncMutex[i32]();
    _ = am.tryLock();
}
)ink",
                                                     "std.task");
            ASSERT_TRUE(Mod && Harness.ParsedUnits.back().Succeeded) << Harness.dumpDiagnostics();
            ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
            EXPECT_EQ(Harness.countDiagnostic(core::DiagnosticKind::SemaWarnDiscardedLock), 1U) << Harness.dumpDiagnostics();
        }
    }

    // Verify std.debug.isDebugBuild() folds at the call site to the caller session's CurrentBuildMode (Debug -> true, Release -> false).
    TEST(CoroutineBindingTest, FoldsIsDebugBuildPerCallerBuildMode)
    {
        for (const core::BuildMode Mode : {core::BuildMode::Debug, core::BuildMode::Release})
        {
            SemaSessionOptions Opts;
            Opts.CurrentBuildMode = Mode;
            Opts.AuthorizedStdPackage = "std.debug";
            BuiltinSemaTestHarness Harness(Opts);
            const auto Mod = Harness.addSourceModule("std.debug", R"ink(
public func isDebugBuild() -> bool { return true; }
public func queryMode() -> bool { return isDebugBuild(); }
)ink",
                                                     "std.debug");
            ASSERT_TRUE(Mod && Harness.ParsedUnits.back().Succeeded) << Harness.dumpDiagnostics();
            ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();

            const auto QueryDef = Harness.findDecl(*Mod, "queryMode");
            ASSERT_TRUE(QueryDef.has_value());
            const auto* Body = Harness.Session->findLoweredBody(BodyLookupKey{*QueryDef});
            ASSERT_NE(Body, nullptr);
            ASSERT_NE(Body->RootBlock, nullptr);
            ASSERT_FALSE(Body->RootBlock->Statements.empty());
            const auto* Ret = hir::dynCast<hir::HirReturnStmt>(Body->RootBlock->Statements.front());
            ASSERT_NE(Ret, nullptr);
            const auto* ConstExpr = hir::dynCast<hir::HirConstValExpr>(Ret->Value);
            ASSERT_NE(ConstExpr, nullptr);
            const auto& Val = Harness.Session->constValPool().get(ConstExpr->Value);
            ASSERT_EQ(Val.Kind, ComptimeValueKind::Bool);
            const auto* BoolPtr = std::get_if<bool>(&Val.Payload);
            ASSERT_NE(BoolPtr, nullptr);
            EXPECT_EQ(*BoolPtr, Mode == core::BuildMode::Debug);
        }
    }
} // namespace ink::sema::test
