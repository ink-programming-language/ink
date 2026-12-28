#include "sema_test_helpers.h"

#include "ink/sema/comptime/comptime_value.h"
#include "ink/sema/query/query_engine.h"

#include <algorithm>
#include <string>

namespace ink::sema::test
{
    namespace
    {
        const hir::HirFuncBody* initializer(const SemaSession& Session, hir::DefId Def)
        {
            return Session.findLoweredBody(BodyLookupKey{Def, nullptr, 0U, hir::SynthLifecycleTag::DynamicGlobalInit});
        }

        QueryKey initKey(hir::DefId Def)
        {
            return QueryKey::makeDecl(QueryKind::GlobalInitValue, Def);
        }
    } // namespace

    // type-enum-discriminant. Equality folds logical values in array lengths and static initializers, never across nominal identities.
    TEST(ValueInitializationTest, EnumEqualityUsesLogicalDiscriminants)
    {
        BuiltinSemaTestHarness Harness;
        const auto Module = Harness.addSourceModule("app", R"ink(
enum Signed { case Low = -7, High = 255; }
#[tag(u8)] enum Small { case Zero, High = 255; }
struct Row { var entries: array[u8, if (Signed.Low != Signed.High) 2 else 3]; }
const Same: bool = Small.High == Small.High;
const Different: bool = Signed.Low != Signed.High;
const Equal: bool = Small.High == Small.Zero;
)ink");
        ASSERT_TRUE(Module);
        ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        auto& Session = *Harness.Session;
        const auto Row = Harness.findDecl(*Module, "Row");
        ASSERT_TRUE(Row);
        const auto Type = Session.typeTable().findNominal(*Row);
        ASSERT_TRUE(Type);
        const auto* Layout = Session.findComputedLayout(*Type);
        ASSERT_TRUE(Layout);
        EXPECT_EQ(Layout->ByteSize, 2U);
        for (const std::string_view Name : {"Same", "Different", "Equal"})
        {
            const auto Def = Harness.findDecl(*Module, Name);
            ASSERT_TRUE(Def);
            const auto Value = Session.findMaterializedGlobalInit(*Def, nullptr);
            ASSERT_TRUE(Value) << Name;
            EXPECT_EQ(Session.constValPool().get(*Value).boolValue(), Name != "Equal");
            EXPECT_EQ(initializer(Session, *Def), nullptr);
        }
        expectSourceDiagnostic("enum A { case X; } enum B { case X; } const Same: bool = A.X == B.X;", core::DiagnosticKind::SemaTypeMismatch);
    }

    // basic-global-init. Borrowed call temporaries are released at the initializer boundary, in reverse evaluation order.
    TEST(ValueInitializationTest, DynamicInitializerDropsBorrowedTemporariesBeforeExit)
    {
        BuiltinSemaTestHarness Harness;
        const auto Module = Harness.addSourceModule("app", R"ink(
struct Guard { var value: i32; func __deinit__(&self) -> void {} }
func consume(a: &const Guard, b: &const Guard) -> i32 { return a.value + b.value; }
const Pair: i32 = consume(Guard(1), Guard(2));
)ink");
        ASSERT_TRUE(Module && Harness.ParsedUnits.back().Succeeded) << Harness.dumpDiagnostics();
        ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        const auto Pair = Harness.findDecl(*Module, "Pair");
        ASSERT_TRUE(Pair);
        const auto* Body = initializer(*Harness.Session, *Pair);
        ASSERT_TRUE(Body && Body->RootBlock && !Body->RootBlock->Statements.empty());
        const auto* Assign = hir::dynCast<hir::HirAssignStmt>(Body->RootBlock->Statements.back());
        ASSERT_TRUE(Assign);
        const auto* Call = hir::dynCast<hir::HirCallExpr>(Assign->Value);
        ASSERT_TRUE(Call && Call->OrderedEvalArgs.size() == 2U);
        ASSERT_EQ(Assign->StmtTemporaries.size(), 2U);
        for (std::size_t Index = 0U; Index < 2U; ++Index)
        {
            const auto* Borrow = hir::dynCast<hir::HirBindRefExpr>(Call->OrderedEvalArgs[Index]);
            ASSERT_TRUE(Borrow);
            const auto* Temp = hir::dynCast<hir::HirStmtExpr>(Borrow->TargetPlace);
            ASSERT_TRUE(Temp && Temp->Block && !Temp->Block->Statements.empty());
            const auto* Init = hir::dynCast<hir::HirSlotInitStmt>(Temp->Block->Statements.back());
            ASSERT_TRUE(Init);
            const auto& Drop = Assign->StmtTemporaries[1U - Index];
            EXPECT_EQ(Drop.Slot, Init->Slot);
            EXPECT_TRUE(Drop.ConditionFlag.valid());
            EXPECT_EQ(Drop.ConditionFlag, Body->LocalSlots[Drop.Slot.Index].DropFlag);
        }
    }

    // basic-global-init. Strings retain their source on a dynamic copy, while a noncopyable global cannot initialize another owner.
    TEST(ValueInitializationTest, GlobalInitializersRequireAnOwnedValue)
    {
        expectSourceDiagnostic("#[noncopyable] struct Token {} var source: Token = Token(); var duplicate: Token = source;", core::DiagnosticKind::SemaNotCopyConstructible);
        expectSourceDiagnostic("#[noncopyable] struct Token {} var source: Token = Token(); struct Store { static var duplicate: Token = source; }", core::DiagnosticKind::SemaNotCopyConstructible);
        BuiltinSemaTestHarness Harness;
        const auto Module = Harness.addSourceModule("app", R"ink(
var text: string = "a";
var duplicate: string = text;
)ink");
        ASSERT_TRUE(Module && Harness.ParsedUnits.back().Succeeded) << Harness.dumpDiagnostics();
        ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        const auto Target = Harness.findDecl(*Module, "duplicate");
        ASSERT_TRUE(Target);
        const auto* Body = initializer(*Harness.Session, *Target);
        ASSERT_TRUE(Body && Body->RootBlock && !Body->RootBlock->Statements.empty());
        const auto* Assign = hir::dynCast<hir::HirAssignStmt>(Body->RootBlock->Statements.back());
        ASSERT_TRUE(Assign);
        const auto* Copy = hir::dynCast<hir::HirConstructExpr>(Assign->Value);
        ASSERT_TRUE(Copy && Copy->OrderedEvalArgs.size() == 1U);
        EXPECT_EQ(Copy->Plan.InitKind, hir::ConstructInitKind::SynthesizedMemberwiseCopy);
        EXPECT_EQ(Copy->OrderedEvalArgs.front()->kind(), hir::HirExprKind::GlobalRef);
    }

    // ct-typeof. Invalidating a value leaves its annotated type intact. A type
    // edit, in turn, invalidates both dependent declarations and initializers.
    TEST(ValueInitializationTest, TypeofReadsDeclarationsAndRebuildsAfterInvalidation)
    {
        BuiltinSemaTestHarness Harness;
        const auto Module = Harness.addSourceModule("app", R"ink(
const A: (typeof(B)) = 5;
const B: i32 = 6;
const C: (typeof(A / cast[i32](0))) = 7;
func local(a: i32) -> i32 { const b: (typeof(a)) = 8; return a + b; }
)ink");
        ASSERT_TRUE(Module);
        ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        auto& Session = *Harness.Session;
        auto& Queries = Session.queryEngine();
        const auto A = Harness.findDecl(*Module, "A");
        const auto B = Harness.findDecl(*Module, "B");
        const auto C = Harness.findDecl(*Module, "C");
        ASSERT_TRUE(A && B && C);
        const auto TypeA = QueryKey::makeDecl(QueryKind::GlobalDeclType, *A);
        const auto TypeB = QueryKey::makeDecl(QueryKind::GlobalDeclType, *B);
        EXPECT_TRUE(std::ranges::contains(Queries.dependenciesOf(TypeA), TypeB, &QueryEdge::Callee));
        EXPECT_FALSE(std::ranges::contains(Queries.dependenciesOf(TypeA), initKey(*B), &QueryEdge::Callee));
        Queries.invalidateSubgraph(initKey(*B));
        EXPECT_EQ(Queries.statusOf(TypeA), QueryStatus::Completed);
        EXPECT_TRUE(Session.findMaterializedGlobalInit(*C, nullptr));
        Queries.invalidateSubgraph(TypeB);
        EXPECT_EQ(Queries.statusOf(TypeA), QueryStatus::NotStarted);
        EXPECT_FALSE(Session.findVarDetail(*A)->Type.valid());
        EXPECT_FALSE(Session.findMaterializedGlobalInit(*C, nullptr));
        auto Services = Harness.Driver->passes();
        hir::HirGlobalVar Global;
        const hir::HirFuncBody* Body = nullptr;
        ASSERT_TRUE(Services.Checker.checkGlobalVarInit(*C, Global, Body)) << Harness.dumpDiagnostics();
        EXPECT_FALSE(Body);
        EXPECT_EQ(Session.findVarDetail(*C)->Type, Session.typeTable().builtinInt(32U, hir::Signedness::Signed));
        ASSERT_TRUE(Session.findMaterializedGlobalInit(*C, nullptr));
        EXPECT_EQ(Session.constValPool().get(*Session.findMaterializedGlobalInit(*C, nullptr)).intValue().tryGetUInt64(), 7U);
    }

    // basic-global-init. A cycle between unevaluated type operands is not an
    // initializer cycle. Neither initializer may run or publish its value.
    TEST(ValueInitializationTest, TypeofCycleDiagnosesTheDeclarationDependency)
    {
        BuiltinSemaTestHarness Harness;
        const auto Module = Harness.addSourceModule("app", R"ink(
const BadTypeCycleA: (typeof(BadTypeCycleB)) = 1;
const BadTypeCycleB: (typeof(BadTypeCycleA)) = 2;
)ink");
        ASSERT_TRUE(Module);
        ASSERT_FALSE(Harness.compile().Succeeded);
        EXPECT_TRUE(Harness.hasDiagnostic(core::DiagnosticKind::SemaDependencyCycle)) << Harness.dumpDiagnostics();
        EXPECT_FALSE(Harness.hasDiagnostic(core::DiagnosticKind::SemaGlobalInitCycle));
        EXPECT_FALSE(Harness.hasDiagnostic(core::DiagnosticKind::SemaUnsupportedSyntax));
        const auto A = Harness.findDecl(*Module, "BadTypeCycleA");
        const auto B = Harness.findDecl(*Module, "BadTypeCycleB");
        ASSERT_TRUE(A && B);
        EXPECT_FALSE(Harness.Session->findMaterializedGlobalInit(*A, nullptr));
        EXPECT_FALSE(Harness.Session->findMaterializedGlobalInit(*B, nullptr));
    }

    // basic-global-init. Mutual addresses and subobject addresses retain the
    // referenced symbol and use its target layout, without reading its value.
    TEST(ValueInitializationTest, StaticAddressCyclesAndSubobjectOffsets)
    {
        BuiltinSemaTestHarness Harness;
        const auto Module = Harness.addSourceModule("app", R"ink(
struct State {
    const id: i32;
    const next: *const State;
}
const StateA: State = State(id = 1, next = &StateB);
const StateB: State = State(id = 2, next = &StateA);
struct Data {
    const tag: u8;
    const items: array[i32, 3];
}
const Third: *const i32 = comptime(&Values.items[2]);
const Second: *const i32 = addrOf(Values.items[1]);
const Values: Data = Data(tag = 1, items = [41, 42, 43]);
)ink");
        ASSERT_TRUE(Module);
        ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        auto& Session = *Harness.Session;
        auto& Queries = Session.queryEngine();
        const auto A = Harness.findDecl(*Module, "StateA");
        const auto B = Harness.findDecl(*Module, "StateB");
        const auto Values = Harness.findDecl(*Module, "Values");
        const auto Second = Harness.findDecl(*Module, "Second");
        const auto Third = Harness.findDecl(*Module, "Third");
        ASSERT_TRUE(A && B && Values && Second && Third);
        const auto Check = [&](hir::DefId Reader, hir::DefId Target, bool Wrapped, std::uint64_t Offset)
        {
            const auto Id = Session.findMaterializedGlobalInit(Reader, nullptr);
            ASSERT_TRUE(Id);
            const auto& Root = Session.constValPool().get(*Id);
            if (Wrapped)
            {
                ASSERT_EQ(Root.Kind, ComptimeValueKind::Aggregate);
                ASSERT_EQ(Root.Elements.size(), 2U);
            }
            const auto& Address = Wrapped ? Root.Elements[1] : Root;
            ASSERT_EQ(Address.Kind, ComptimeValueKind::StaticGlobalAddr);
            EXPECT_EQ(Address.globalAddrValue().GlobalDef, Target);
            EXPECT_EQ(Address.globalAddrValue().ByteOffset, Offset);
            const auto Edges = Queries.dependenciesOf(initKey(Reader));
            EXPECT_TRUE(std::ranges::contains(Edges, QueryKey::makeDecl(QueryKind::GlobalDeclType, Target), &QueryEdge::Callee));
            EXPECT_FALSE(std::ranges::contains(Edges, initKey(Target), &QueryEdge::Callee));
        };
        Check(*A, *B, true, 0U);
        Check(*B, *A, true, 0U);
        Check(*Second, *Values, false, 8U);
        Check(*Third, *Values, false, 12U);
    }

    // ct-materialize. Taking two equal constants' addresses creates two
    // immutable copies. A value-only reference needs no backing symbol.
    TEST(ValueInitializationTest, ReadonlyCopyHasDistinctIdentityAndItsOwnQuery)
    {
        BuiltinSemaTestHarness Harness;
        const auto Module = Harness.addSourceModule("app", R"ink(
comptime const First: i32 = 21;
comptime const Second: i32 = 21;
comptime const Immediate: i32 = 21;
const Left: *const i32 = &First;
const Right: *const i32 = addrOf(Second);
public func f() -> i32 { return *Left + *Right + Immediate; }
)ink");
        ASSERT_TRUE(Module);
        const auto Output = Harness.compile();
        ASSERT_TRUE(Output.Succeeded) << Harness.dumpDiagnostics();
        ASSERT_EQ(Output.HirModules.size(), 1U);
        const auto Globals = Output.HirModules.front()->globals();
        ASSERT_EQ(Globals.size(), 4U);
        const auto First = Harness.findDecl(*Module, "First");
        const auto Second = Harness.findDecl(*Module, "Second");
        const auto Immediate = Harness.findDecl(*Module, "Immediate");
        const auto Left = Harness.findDecl(*Module, "Left");
        const auto Right = Harness.findDecl(*Module, "Right");
        ASSERT_TRUE(First && Second && Immediate && Left && Right);
        auto& Session = *Harness.Session;
        for (const auto Def : {*First, *Second})
        {
            const auto Copy = std::ranges::find(Globals, Def, &hir::HirGlobalVar::GlobalDef);
            ASSERT_NE(Copy, Globals.end());
            EXPECT_TRUE(Copy->IsConst);
            EXPECT_FALSE(Copy->NeedsExitDestructor);
            EXPECT_EQ(Copy->InitKind, hir::GlobalInitKind::StaticMaterialized);
            EXPECT_EQ(Copy->MaterializedInit, Session.findComptimeConstVal(Def, nullptr));
        }
        EXPECT_FALSE(Session.findMaterializedGlobalInit(*Immediate, nullptr));
        const auto ValueLeft = Session.findMaterializedGlobalInit(*Left, nullptr);
        const auto ValueRight = Session.findMaterializedGlobalInit(*Right, nullptr);
        ASSERT_TRUE(ValueLeft && ValueRight);
        EXPECT_NE(ValueLeft, ValueRight);
        EXPECT_EQ(Session.constValPool().get(*ValueLeft).globalAddrValue().GlobalDef, *First);
        EXPECT_EQ(Session.constValPool().get(*ValueRight).globalAddrValue().GlobalDef, *Second);
        auto& Queries = Session.queryEngine();
        Queries.invalidateSubgraph(QueryKey::makeDecl(QueryKind::ComptimeConstEval, *First));
        EXPECT_FALSE(Session.findMaterializedGlobalInit(*First, nullptr));
        EXPECT_FALSE(Session.findMaterializedGlobalInit(*Left, nullptr));
        EXPECT_TRUE(Session.findMaterializedGlobalInit(*Second, nullptr));
        EXPECT_EQ(ValueRight, Session.findMaterializedGlobalInit(*Right, nullptr));
    }

    // ct-limits-io. Testing a readonly copy for null is well defined, while
    // equality against any non-null pointer has no compile-time answer.
    TEST(ValueInitializationTest, ReadonlyCopyComparisonRequiresRuntimeIdentity)
    {
        using enum core::DiagnosticKind;
        expectSourceDiagnostic("comptime const X: i32 = 1; comptime const Eq: bool = &X == &X;", SemaComptimeInvalidPtrCompare);
        expectSourceDiagnostic("comptime const X: i32 = 1; const Y: i32 = 1; comptime const Eq: bool = &X != &Y;", SemaComptimeInvalidPtrCompare);
        BuiltinSemaTestHarness Harness;
        const auto Module = Harness.addSourceModule("app", "comptime const X: i32 = 1; comptime const Present: bool = &X != nullptr;");
        ASSERT_TRUE(Module);
        ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        const auto Present = Harness.findDecl(*Module, "Present");
        ASSERT_TRUE(Present);
        const auto Value = Harness.Session->findComptimeConstVal(*Present, nullptr);
        ASSERT_TRUE(Value);
        EXPECT_TRUE(Harness.Session->constValPool().get(*Value).boolValue());
    }

    // basic-global-init. A proof cycle between two immutable arrays needs no
    // recursive value reads. Invalidating either source evicts both answers.
    TEST(ValueInitializationTest, SliceQualificationCycleIsNotAnEvaluationCycle)
    {
        BuiltinSemaTestHarness Harness;
        const auto Module = Harness.addSourceModule("app", R"ink(
struct Node { const refs: slice[Node]; }
const A: array[Node, 1] = [Node(refs = B)];
const B: array[Node, 1] = [Node(refs = comptime(A))];
)ink");
        ASSERT_TRUE(Module);
        ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        auto& Session = *Harness.Session;
        auto& Queries = Session.queryEngine();
        const auto A = Harness.findDecl(*Module, "A");
        const auto B = Harness.findDecl(*Module, "B");
        ASSERT_TRUE(A && B);
        const auto CheckEdge = [&](hir::DefId From, hir::DefId To)
        {
            EXPECT_TRUE(std::ranges::contains(Queries.dependenciesOf(initKey(From)), initKey(To), &QueryEdge::Callee));
            const auto Id = Session.findMaterializedGlobalInit(From, nullptr);
            ASSERT_TRUE(Id);
            const auto& Array = Session.constValPool().get(*Id);
            ASSERT_EQ(Array.Elements.size(), 1U);
            ASSERT_EQ(Array.Elements.front().Elements.size(), 1U);
            const auto& Slice = Array.Elements.front().Elements.front();
            ASSERT_EQ(Slice.Kind, ComptimeValueKind::StaticGlobalSlice);
            EXPECT_EQ(Slice.globalSliceValue().GlobalDef, To);
            EXPECT_EQ(Slice.globalSliceValue().Length, 1U);
        };
        CheckEdge(*A, *B);
        CheckEdge(*B, *A);
        EXPECT_FALSE(Harness.hasDiagnostic(core::DiagnosticKind::SemaGlobalInitCycle));
        Queries.invalidateSubgraph(initKey(*A));
        EXPECT_FALSE(Session.findMaterializedGlobalInit(*A, nullptr));
        EXPECT_FALSE(Session.findMaterializedGlobalInit(*B, nullptr));
        auto Services = Harness.Driver->passes();
        hir::HirGlobalVar Global;
        const hir::HirFuncBody* Body = nullptr;
        ASSERT_TRUE(Services.Checker.checkGlobalVarInit(*B, Global, Body)) << Harness.dumpDiagnostics();
        CheckEdge(*A, *B);
        CheckEdge(*B, *A);
        // A consumer which actually re-enters an initializer is different.
        // Start the real key and request its value again before completion.
        Queries.invalidateSubgraph(initKey(*A));
        const auto& Origin = Session.findLoadedDeclHeader(*A)->Origin;
        QueryGuard Guard(Queries, initKey(*A), Origin.Source, Origin.Span);
        ASSERT_EQ(Guard.enterResult(), QueryEnterResult::Entered);
        EXPECT_FALSE(Services.Checker.checkGlobalVarInit(*A, Global, Body));
        EXPECT_EQ(Harness.countDiagnostic(core::DiagnosticKind::SemaGlobalInitCycle), 1U);
        EXPECT_FALSE(Global.MaterializedInit.valid());
        EXPECT_FALSE(Body);
    }

    // ct-materialize. The readonly binding can feed a borrow or a copyable
    // projection. Whole-value initialization must still ask for a copy.
    TEST(ValueInitializationTest, NoncopyableReadonlyStorageSupportsProjections)
    {
        const std::string Definitions = "#[noncopyable] struct Token { const n: i32; } comptime const Seed: Token = Token(8); ";
        expectSourceDiagnostic(Definitions + "func bad() -> Token { return Seed; }", core::DiagnosticKind::SemaNotCopyConstructible);
        expectSourceDiagnostic(Definitions + "func bad() -> void { const a = Seed; }", core::DiagnosticKind::SemaNotCopyConstructible);
        expectSourceDiagnostic(Definitions + "func bad() -> Token { comptime const local: Token = Token(4); return local; }", core::DiagnosticKind::SemaNotCopyConstructible);
        BuiltinSemaTestHarness Harness;
        const auto Module = Harness.addSourceModule("app", Definitions + R"ink(
comptime const Number: i32 = Seed.n + 1;
func read(t: &const Token) -> i32 { return t.n; }
public func use() -> i32 { return read(Seed) + Seed.n + Number; }
)ink");
        ASSERT_TRUE(Module);
        ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        const auto Number = Harness.findDecl(*Module, "Number");
        const auto Seed = Harness.findDecl(*Module, "Seed");
        ASSERT_TRUE(Number && Seed);
        const auto Value = Harness.Session->findComptimeConstVal(*Number, nullptr);
        ASSERT_TRUE(Value);
        EXPECT_EQ(Harness.Session->constValPool().get(*Value).intValue().tryGetUInt64(), 9U);
        EXPECT_TRUE(Harness.Session->findMaterializedGlobalInit(*Seed, nullptr));
    }

    // ct-materialize. A local immutable snapshot can be addressed without
    // creating a runtime local or shortening a returned view's lifetime.
    TEST(ValueInitializationTest, LocalReadonlySnapshotsRemainStaticPlaces)
    {
        BuiltinSemaTestHarness Harness;
        const auto Module = Harness.addSourceModule("app", R"ink(
public func snapshot() -> slice[i32] {
    comptime const a: array[i32, 2] = [7, 8];
    const view: slice[i32] = a;
    return a;
}
)ink");
        ASSERT_TRUE(Module);
        ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        const auto Def = Harness.findDecl(*Module, "snapshot");
        ASSERT_TRUE(Def);
        const auto* Body = Harness.Session->findLoweredBody(BodyLookupKey{*Def});
        ASSERT_TRUE(Body);
        const auto Statements = Body->RootBlock->Statements;
        ASSERT_EQ(Statements.size(), 2U);
        const auto* Init = hir::dynCast<hir::HirSlotInitStmt>(Statements.front());
        ASSERT_TRUE(Init);
        const auto* Cast = hir::dynCast<hir::HirCastExpr>(Init->InitValue);
        ASSERT_TRUE(Cast);
        EXPECT_EQ(Cast->CastKind, hir::HirCastKind::ArrayToSliceView);
        const auto* Place = hir::dynCast<hir::HirConstValExpr>(Cast->Operand);
        ASSERT_TRUE(Place);
        EXPECT_EQ(Place->category(), hir::PlaceCategory::ConstPlace);
        const auto& Snapshot = Harness.Session->constValPool().get(Place->Value);
        ASSERT_EQ(Snapshot.Elements.size(), 2U);
        EXPECT_EQ(Snapshot.Elements[1].intValue().tryGetUInt64(), 8U);
    }

    // ct-materialize. A union snapshot contains just one payload, which can
    // only be projected with the active field's declaration index.
    TEST(ValueInitializationTest, ConstantUnionProjectionsObserveTheActiveField)
    {
        const std::string Definitions = "union Choice { var a: i32; var b: i32; } comptime const Item: Choice = Choice(b = 11); ";
        expectSourceDiagnostic(Definitions + "comptime const Bad: i32 = Item.a;", core::DiagnosticKind::SemaComptimeInactiveUnionField);
        BuiltinSemaTestHarness Harness;
        const auto Module = Harness.addSourceModule("app", Definitions + "const Good: i32 = comptime(Item.b); const Skip: bool = comptime(false && (comptime(Item.a) == 1));");
        ASSERT_TRUE(Module);
        ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        const auto Good = Harness.findDecl(*Module, "Good");
        ASSERT_TRUE(Good);
        const auto Value = Harness.Session->findMaterializedGlobalInit(*Good, nullptr);
        ASSERT_TRUE(Value);
        EXPECT_EQ(Harness.Session->constValPool().get(*Value).intValue().tryGetUInt64(), 11U);
        const auto Skip = Harness.findDecl(*Module, "Skip");
        ASSERT_TRUE(Skip);
        const auto Skipped = Harness.Session->findMaterializedGlobalInit(*Skip, nullptr);
        ASSERT_TRUE(Skipped);
        EXPECT_FALSE(Harness.Session->constValPool().get(*Skipped).boolValue());
    }

    // basic-global-init. Static fields retain declaration ordinals, participate
    // in global classification and do not contribute to the instance layout.
    TEST(ValueInitializationTest, StaticFieldsHaveIndependentStorageAndDependencyKeys)
    {
        BuiltinSemaTestHarness Harness;
        const auto Module = Harness.addSourceModule("app", R"ink(
func read() -> i32 { return 4; }
struct Settings {
    var tag: u8;
    static const View: slice[i32] = Settings.Data;
    static const Data: array[i32, 2] = [7, 8];
    static var Count: i32 = read();
    static comptime const Step: i32 = 3;
    static comptime const Array: array[i32, 2] = [11, 13];
}
const StepAddress: *const i32 = &Settings.Step;
const ArrayView: slice[i32] = Settings.Array;
)ink");
        ASSERT_TRUE(Module);
        const auto Output = Harness.compile();
        ASSERT_TRUE(Output.Succeeded) << Harness.dumpDiagnostics();
        ASSERT_EQ(Output.HirModules.size(), 1U);
        auto& Session = *Harness.Session;
        const auto Def = Harness.findDecl(*Module, "Settings");
        ASSERT_TRUE(Def);
        const auto Type = Session.typeTable().findNominal(*Def);
        ASSERT_TRUE(Type);
        const auto* Layout = Session.findComputedLayout(*Type);
        ASSERT_TRUE(Layout);
        EXPECT_EQ(Layout->ByteSize, 1U);
        ASSERT_EQ(Layout->Fields.size(), 1U);
        const auto Globals = Output.HirModules.front()->globals();
        ASSERT_EQ(Globals.size(), 7U);
        const auto Find = [&](std::uint32_t Ordinal)
        {
            return std::ranges::find(Globals, Ordinal, &hir::HirGlobalVar::DirectFieldOrdinal);
        };
        const auto View = Find(1U);
        const auto Data = Find(2U);
        const auto Count = Find(3U);
        const auto Step = Find(4U);
        ASSERT_TRUE(View != Globals.end() && Data != Globals.end() && Count != Globals.end() && Step != Globals.end());
        ASSERT_TRUE(View->MaterializedInit.valid());
        EXPECT_EQ(Session.constValPool().get(View->MaterializedInit).globalSliceValue().GlobalDef, Data->GlobalDef);
        EXPECT_EQ(Count->InitKind, hir::GlobalInitKind::DynamicRuntime);
        EXPECT_EQ(Count->DynamicInitBody, initializer(Session, Count->GlobalDef));
        EXPECT_EQ(Step->MaterializedInit, Session.findComptimeConstVal(Step->GlobalDef, nullptr));
        const auto Array = Find(5U);
        ASSERT_NE(Array, Globals.end());
        const auto ArrayView = Harness.findDecl(*Module, "ArrayView");
        ASSERT_TRUE(ArrayView);
        const auto Slice = Session.findMaterializedGlobalInit(*ArrayView, nullptr);
        ASSERT_TRUE(Slice);
        EXPECT_EQ(Session.constValPool().get(*Slice).globalSliceValue().GlobalDef, Array->GlobalDef);
        Session.queryEngine().invalidateSubgraph(QueryKey::makeDecl(QueryKind::ComptimeConstEval, Array->GlobalDef));
        EXPECT_FALSE(Session.findMaterializedGlobalInit(*ArrayView, nullptr));
        Session.queryEngine().invalidateSubgraph(initKey(Data->GlobalDef));
        EXPECT_FALSE(Session.findMaterializedGlobalInit(View->GlobalDef, nullptr));
        EXPECT_EQ(Session.queryEngine().statusOf(initKey(Count->GlobalDef)), QueryStatus::Completed);
    }

    // basic-global-init. Forward slice dependencies follow the backing classification, but addresses read only declarations.
    TEST(ValueInitializationTest, ReclassifiesForwardSliceAfterBackingChange)
    {
        BuiltinSemaTestHarness Harness;
        const auto Module = Harness.addSourceModule("app", R"ink(
const View: slice[i32] = Data;
const Ptr: *const array[i32, 1] = &Data;
const Data: array[i32, 1] = [17];
func load() -> array[i32, 1] { return [19]; }
const Dynamic: array[i32, 1] = load();
)ink");
        ASSERT_TRUE(Module);
        ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        auto& Session = *Harness.Session;
        auto& Queries = Session.queryEngine();
        const auto View = Harness.findDecl(*Module, "View");
        const auto Ptr = Harness.findDecl(*Module, "Ptr");
        const auto Data = Harness.findDecl(*Module, "Data");
        const auto Dynamic = Harness.findDecl(*Module, "Dynamic");
        ASSERT_TRUE(View && Ptr && Data && Dynamic);
        ASSERT_TRUE(Session.findMaterializedGlobalInit(*View, nullptr));
        const auto& Slice = Session.constValPool().get(*Session.findMaterializedGlobalInit(*View, nullptr));
        ASSERT_EQ(Slice.Kind, ComptimeValueKind::StaticGlobalSlice);
        EXPECT_EQ(Slice.globalSliceValue().GlobalDef, *Data);
        EXPECT_EQ(Slice.globalSliceValue().Length, 1U);
        EXPECT_EQ(Slice.globalSliceValue().Offset, 0U);
        EXPECT_TRUE(std::ranges::contains(Queries.dependenciesOf(initKey(*View)), initKey(*Data), &QueryEdge::Callee));
        EXPECT_FALSE(std::ranges::contains(Queries.dependenciesOf(initKey(*Ptr)), initKey(*Data), &QueryEdge::Callee));
        Queries.invalidateSubgraph(initKey(*Data));
        EXPECT_EQ(Queries.statusOf(initKey(*View)), QueryStatus::NotStarted);
        EXPECT_EQ(Queries.statusOf(initKey(*Ptr)), QueryStatus::Completed);
        EXPECT_FALSE(Session.findMaterializedGlobalInit(*View, nullptr));
        auto Updated = *Session.findVarDetail(*Data);
        Updated.DefaultExprAst = Session.findVarDetail(*Dynamic)->DefaultExprAst;
        Session.storeVarDetail(*Data, Updated);

        auto Services = Harness.Driver->passes();
        hir::HirGlobalVar Global;
        const hir::HirFuncBody* Body = nullptr;
        ASSERT_TRUE(Services.Checker.checkGlobalVarInit(*View, Global, Body)) << Harness.dumpDiagnostics();
        EXPECT_EQ(Global.InitKind, hir::GlobalInitKind::DynamicRuntime);
        EXPECT_EQ(Global.DynamicInitBody, Body);
        ASSERT_TRUE(Body && initializer(Session, *Data));
        ASSERT_EQ(Body->RootBlock->Statements.size(), 1U);
        const auto* Assign = hir::dynCast<hir::HirAssignStmt>(Body->RootBlock->Statements.front());
        ASSERT_TRUE(Assign);
        const auto* Conversion = hir::dynCast<hir::HirCastExpr>(Assign->Value);
        ASSERT_TRUE(Conversion);
        EXPECT_EQ(Conversion->CastKind, hir::HirCastKind::ArrayToSliceView);
        EXPECT_EQ(hir::cast<hir::HirGlobalRefExpr>(Conversion->Operand)->GlobalDef, *Data);
        const auto* Previous = Body;
        ASSERT_TRUE(Services.Checker.checkGlobalVarInit(*View, Global, Body));
        EXPECT_EQ(Body, Previous);
    }

    // arch-sema-qualification. A parent reading two forward arrays cannot create a spurious edge between siblings.
    TEST(ValueInitializationTest, RecordsIndependentStaticSources)
    {
        BuiltinSemaTestHarness Harness;
        const auto Mod = Harness.addSourceModule("app", R"ink(
const Views: array[slice[i32], 2] = [Left, Right];
const Left: array[i32, 1] = [3];
const Right: array[i32, 1] = [4];
)ink");
        ASSERT_TRUE(Mod);
        ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        auto& Session = *Harness.Session;
        auto& Queries = Session.queryEngine();
        const auto Views = Harness.findDecl(*Mod, "Views");
        const auto Left = Harness.findDecl(*Mod, "Left");
        const auto Right = Harness.findDecl(*Mod, "Right");
        ASSERT_TRUE(Views && Left && Right);
        ASSERT_TRUE(Session.findMaterializedGlobalInit(*Views, nullptr));
        const auto& Value = Session.constValPool().get(*Session.findMaterializedGlobalInit(*Views, nullptr));
        ASSERT_EQ(Value.Elements.size(), 2U);
        EXPECT_EQ(Value.Elements[0].globalSliceValue().GlobalDef, *Left);
        EXPECT_EQ(Value.Elements[1].globalSliceValue().GlobalDef, *Right);
        Queries.invalidateSubgraph(initKey(*Right));
        EXPECT_EQ(Queries.statusOf(initKey(*Views)), QueryStatus::NotStarted);
        EXPECT_EQ(Queries.statusOf(initKey(*Left)), QueryStatus::Completed);
    }

    // basic-global-init. Runtime value cycles are not compile-time evaluation cycles.
    TEST(ValueInitializationTest, RuntimeReadsAreDynamicEvenAcrossValueCycles)
    {
        BuiltinSemaTestHarness Harness;
        const auto Mod = Harness.addSourceModule("app", "var a: i32 = b; var b: i32 = a; const p: *const i32 = &a;");
        ASSERT_TRUE(Mod);
        ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        auto& Session = *Harness.Session;
        const auto A = Harness.findDecl(*Mod, "a");
        const auto B = Harness.findDecl(*Mod, "b");
        const auto P = Harness.findDecl(*Mod, "p");
        ASSERT_TRUE(A && B && P);
        EXPECT_TRUE(initializer(Session, *A));
        EXPECT_TRUE(initializer(Session, *B));
        EXPECT_FALSE(std::ranges::contains(Session.queryEngine().dependenciesOf(initKey(*A)), initKey(*B), &QueryEdge::Callee));
        ASSERT_TRUE(Session.findMaterializedGlobalInit(*P, nullptr));
        EXPECT_EQ(Session.constValPool().get(*Session.findMaterializedGlobalInit(*P, nullptr)).globalAddrValue().GlobalDef, *A);
        EXPECT_FALSE(Harness.hasDiagnostic(core::DiagnosticKind::SemaGlobalInitCycle));
    }

    // ct-materialize. Explicit compile-time failures cannot silently fall back to a dynamic body.
    TEST(ValueInitializationTest, ExplicitEvaluationRejectsRuntimeStorage)
    {
        expectSourceDiagnostic("var a: i32 = 1; const b: i32 = comptime(a);", core::DiagnosticKind::SemaComptimeDisallowedGlobalOrRuntimeVarRead);
        expectSourceDiagnostic(R"ink(#[abi("C")] #[linkImport("x")] var x: i32; const b: i32 = comptime(x);)ink", core::DiagnosticKind::SemaComptimeLinkImportAccess);
        expectSourceDiagnostic("const view: slice[i32] = comptime(data); var data: array[i32, 1] = [1];", core::DiagnosticKind::SemaMaterializeNonStaticBorrow);
        expectSourceDiagnostic("const view: slice[i32] = comptime(data); const data: array[i32, 1] = read(); func read() -> array[i32, 1] { return [1]; }", core::DiagnosticKind::SemaMaterializeNonStaticBorrow);
        expectSourceDiagnostic("struct Record { const refs: slice[i32]; const side: i32; } const R: Record = Record(refs = comptime(data), side = read()); const data: array[i32, 1] = [read()]; func read() -> i32 { return 1; }", core::DiagnosticKind::SemaMaterializeNonStaticBorrow);
    }

    // ct-materialize. An empty view is canonical even if its source is mutable or dynamically initialized.
    TEST(ValueInitializationTest, ZeroExtentNeedsNoBackingProof)
    {
        BuiltinSemaTestHarness Harness;
        const auto Mod = Harness.addSourceModule("app", R"ink(
const zero: slice[i32] = data;
const empty: mut_slice[i32] = [];
var data: array[i32, 0] = read();
func read() -> array[i32, 0] { return []; }
)ink");
        ASSERT_TRUE(Mod);
        ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        auto& Session = *Harness.Session;
        const auto Data = Harness.findDecl(*Mod, "data");
        ASSERT_TRUE(Data && initializer(Session, *Data));
        for (const auto Name : {"zero", "empty"})
        {
            const auto Def = Harness.findDecl(*Mod, Name);
            ASSERT_TRUE(Def);
            const auto Id = Session.findMaterializedGlobalInit(*Def, nullptr);
            ASSERT_TRUE(Id);
            const auto& Value = Session.constValPool().get(*Id);
            ASSERT_EQ(Value.Kind, ComptimeValueKind::StaticGlobalSlice);
            EXPECT_EQ(Value.globalSliceValue().Length, 0U);
            EXPECT_FALSE(Value.globalSliceValue().GlobalDef.valid());
            EXPECT_FALSE(std::ranges::contains(Session.queryEngine().dependenciesOf(initKey(*Def)), initKey(*Data), &QueryEdge::Callee));
        }
    }

    // op-collection-literal. Repeat stores exactly one source operand, including count zero. [] stores none.
    TEST(ValueInitializationTest, RetainsOneRepeatOperandAndItsPlaceCategory)
    {
        BuiltinSemaTestHarness Harness;
        const auto Mod = Harness.addSourceModule("app", R"ink(
func side() -> i32 { return 33; }
public func repeat(x: i32) -> void {
    const a: array[i32, 0] = [side(); 0];
    const b: array[i32, 1] = [x; 1];
    const c: array[i32, 2] = [side(); 1 + 1];
    const d: array[i32, 0] = [];
}
)ink");
        ASSERT_TRUE(Mod);
        ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        const auto Def = Harness.findDecl(*Mod, "repeat");
        ASSERT_TRUE(Def);
        const auto* Body = Harness.Session->findLoweredBody(BodyLookupKey{*Def});
        ASSERT_TRUE(Body);
        const auto Stmts = Body->RootBlock->Statements;
        ASSERT_EQ(Stmts.size(), 4U);
        for (std::size_t I = 0U; I < Stmts.size(); ++I)
        {
            const auto* Init = hir::dynCast<hir::HirSlotInitStmt>(Stmts[I]);
            ASSERT_TRUE(Init);
            const auto* Ctor = hir::dynCast<hir::HirConstructExpr>(Init->InitValue);
            ASSERT_TRUE(Ctor);
            EXPECT_EQ(Ctor->Plan.InitKind, hir::ConstructInitKind::ArrayElementsOrRepeat);
            EXPECT_EQ(Ctor->ArrayMode, I == 3U ? hir::ConstructArrayMode::Elements : hir::ConstructArrayMode::Repeat);
            EXPECT_TRUE(Ctor->ParamToEvalOrderMap.empty());
            EXPECT_EQ(Harness.Session->typeTable().get(Ctor->type()).ArrayCount, I == 3U ? 0U : I);
            ASSERT_EQ(Ctor->OrderedEvalArgs.size(), I == 3U ? 0U : 1U);
            if (I < 3U)
            {
                const auto* Operand = Ctor->OrderedEvalArgs.front();
                EXPECT_EQ(Operand->kind(), I == 1U ? hir::HirExprKind::SlotRef : hir::HirExprKind::Call);
                EXPECT_EQ(Operand->category() == hir::PlaceCategory::Rvalue, I != 1U);
            }
        }
    }

    // op-indexing-slicing. Compile-time projections preserve logical values across nested tuples and compact repeated arrays.
    TEST(ValueInitializationTest, FoldsNestedTupleAndRepeatedArrayIndexes)
    {
        BuiltinSemaTestHarness Harness;
        const auto Mod = Harness.addSourceModule("app", "comptime const T: tuple[array[i64, 5], bool] = ([42; 5], true); const N: i64 = T[0][4];");
        ASSERT_TRUE(Mod);
        ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        const auto N = Harness.findDecl(*Mod, "N");
        ASSERT_TRUE(N);
        const auto Result = Harness.Session->findMaterializedGlobalInit(*N, nullptr);
        ASSERT_TRUE(Result);
        EXPECT_EQ(Harness.Session->constValPool().get(*Result).intValue().tryGetInt64(), 42);
    }

    // op-collection-literal. A spread projects logical elements even when only one constant is stored.
    TEST(ValueInitializationTest, SpreadsCompactConstantsWithoutLosingStaticInitialization)
    {
        BuiltinSemaTestHarness Harness({.ComptimeMaxSteps = 2000002U});
        const auto Mod = Harness.addSourceModule("app", R"ink(
comptime const R: array[i32, 2] = [3; 2];
comptime const E: array[i32, 0] = [4; 0];
comptime const One: array[i32, 1] = [1; 1];
comptime const B: array[i32, 2] = [R...];
comptime const Huge: array[i32, 2000000] = [7; 2000000];
comptime const Same: array[i32, 2000000] = [Huge...];
const N: i32 = Same[1999999];
const X: array[i32, 6] = [E..., One..., B..., 5, R...];
)ink");
        ASSERT_TRUE(Mod);
        ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        const auto N = Harness.Session->findMaterializedGlobalInit(*Harness.findDecl(*Mod, "N"), nullptr);
        ASSERT_TRUE(N);
        EXPECT_EQ(Harness.Session->constValPool().get(*N).intValue().tryGetInt64(), 7);
        const auto X = Harness.Session->findMaterializedGlobalInit(*Harness.findDecl(*Mod, "X"), nullptr);
        ASSERT_TRUE(X);
        const auto& Items = Harness.Session->constValPool().get(*X).Elements;
        constexpr int Expected[] = {1, 3, 3, 5, 3, 3};
        ASSERT_EQ(Items.size(), std::size(Expected));
        for (std::size_t I = 0; I < Items.size(); ++I)
        {
            EXPECT_EQ(Items[I].intValue().tryGetInt64(), Expected[I]);
        }
    }

    // ct-limits-io. Host copies consume no language heap and must not change global initialization order.
    TEST(ValueInitializationTest, MixedSpreadsKeepStaticStorageWithoutComptimeHeap)
    {
        for (const auto HeapBytes : {0U, 12U, 256U, 1024U})
        {
            BuiltinSemaTestHarness Harness({.ComptimeMaxHeapBytes = HeapBytes});
            const auto Mod = Harness.addSourceModule("app", R"ink(
comptime const R: array[i32, 2] = [3; 2];
comptime const X: array[i32, 3] = [R..., 5];
const Expanded: array[i32, 3] = [R..., 5];
const Direct: array[i32, 3] = [3, 3, 5];
)ink");
            ASSERT_TRUE(Mod && Harness.compile().Succeeded) << Harness.dumpDiagnostics();
            auto& Session = *Harness.Session;
            const auto X = Session.findComptimeConstVal(*Harness.findDecl(*Mod, "X"), nullptr);
            ASSERT_TRUE(X);
            for (const auto* Name : {"Expanded", "Direct"})
            {
                const auto Def = *Harness.findDecl(*Mod, Name);
                EXPECT_EQ(Session.findMaterializedGlobalInit(Def, nullptr), X);
                EXPECT_FALSE(initializer(Session, Def));
            }
        }
    }

    // ct-limits-io. Sibling spreads share one step count. Check storage limits before copying repeated subtrees.
    TEST(ValueInitializationTest, RejectsOverBudgetSpreadsBeforeCopying)
    {
        // Condition, selected arm and outer expression only. In the tuple
        // below each array costs five steps, plus one for the tuple itself.
        BuiltinSemaTestHarness Selected({.ComptimeMaxSteps = 7U});
        ASSERT_TRUE(Selected.addSourceModule("app", R"ink(
comptime const R: array[i32,2]=[3;2];
comptime const X: array[i32,3] = if (true) [R...,0] else [R...,1];
const Y: bool = false && ([R...,R...][0] == 0);
const T: (typeof((1,true)[[cast[usize](0)][0]])) = 2;
)ink"));
        EXPECT_TRUE(Selected.compile().Succeeded) << Selected.dumpDiagnostics();
        for (const auto Limit : {10U, 11U})
        {
            BuiltinSemaTestHarness Harness({.ComptimeMaxSteps = Limit});
            ASSERT_TRUE(Harness.addSourceModule("app", "comptime const R: array[i32,2]=[3;2]; comptime const T: tuple[array[i32,3],array[i32,3]] = ([R..., 0], [R..., 1]);"));
            const auto Out = Harness.compile();
            EXPECT_EQ(Out.Succeeded, Limit == 11U) << Harness.dumpDiagnostics();
            if (Limit == 10U)
            {
                EXPECT_TRUE(Harness.hasDiagnostic(core::DiagnosticKind::SemaComptimeStepLimitExceeded)) << Harness.dumpDiagnostics();
                EXPECT_TRUE(Out.HirModules.empty());
            }
        }
        expectSourceDiagnostic("comptime const R:array[i32,500000]=[1;500000]; const X:array[i32,1000000]=[R...,R...];", core::DiagnosticKind::SemaComptimeStepLimitExceeded);
        expectSourceDiagnostic("comptime const R:array[tuple[i32,i32],900000]=[(1,2);900000]; const X:array[tuple[i32,i32],900001]=[R...,(0,0)];", core::DiagnosticKind::SemaUnsupportedSyntax);
    }

    // op-collection-literal. Projected qualification casts preserve compact repeats and typed nulls, even after invalidation.
    TEST(ValueInitializationTest, FoldsQualifiedArrayProjections)
    {
        BuiltinSemaTestHarness Harness;
        const auto Mod = Harness.addSourceModule("app", R"ink(
comptime const E: array[*i32, 0] = [nullptr; 0];
comptime const O: array[*i32, 1] = [nullptr; 1];
comptime const R: array[*i32, 2] = [nullptr; 2];
comptime const Converted: array[*const i32, 2] = [R...];
comptime const Mixed: array[*const i32, 3] = [R..., nullptr];
const Expanded: array[*const i32, 3] = [E..., R..., O...];
const Direct: array[*const i32, 3] = [R[0], R[1], nullptr];
const Empty: array[*const i32, 0] = [E...];
)ink");
        ASSERT_TRUE(Mod && Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        auto& Session = *Harness.Session;
        const auto Id = Session.findComptimeConstVal(*Harness.findDecl(*Mod, "Converted"), nullptr);
        ASSERT_TRUE(Id);
        const auto& Converted = Session.constValPool().get(*Id);
        EXPECT_TRUE(Converted.IsArrayRepeat);
        ASSERT_EQ(Converted.Elements.size(), 1U);
        EXPECT_EQ(Converted.Elements.front().Kind, ComptimeValueKind::NullPtr);
        EXPECT_TRUE(Session.typeTable().get(Converted.Elements.front().Type).IsConstQual);
        const auto Expanded = *Harness.findDecl(*Mod, "Expanded");
        const auto Direct = Session.findMaterializedGlobalInit(*Harness.findDecl(*Mod, "Direct"), nullptr);
        ASSERT_TRUE(Direct);
        EXPECT_EQ(Session.findMaterializedGlobalInit(Expanded, nullptr), Direct);
        EXPECT_EQ(Session.findComptimeConstVal(*Harness.findDecl(*Mod, "Mixed"), nullptr), Direct);
        EXPECT_TRUE(Session.findMaterializedGlobalInit(*Harness.findDecl(*Mod, "Empty"), nullptr));
        Session.queryEngine().invalidateSubgraph(initKey(Expanded));
        auto Services = Harness.Driver->passes();
        hir::HirGlobalVar Global;
        const hir::HirFuncBody* Body = nullptr;
        ASSERT_TRUE(Services.Checker.checkGlobalVarInit(Expanded, Global, Body));
        EXPECT_EQ(Global.InitKind, hir::GlobalInitKind::StaticMaterialized);
        EXPECT_FALSE(Body);
        EXPECT_EQ(Session.findMaterializedGlobalInit(Expanded, nullptr), Direct);
        expectSourceDiagnostic("comptime const A:array[*const i32,1]=[nullptr]; const X:array[*i32,1]=[A...];", core::DiagnosticKind::SemaTypeMismatch);
        expectSourceDiagnostic("comptime const A:array[*const i32,0]=[nullptr;0]; const X:array[*i32,0]=[A...];", core::DiagnosticKind::SemaTypeMismatch);
    }

    // op-indexing-slicing. Require usize, preserve runtime traps, reject out-of-bounds constant evaluation.
    TEST(ValueInitializationTest, DistinguishesBoundsDiagnosticsAndInvalidConversions)
    {
        expectSourceDiagnostic("func bad(a: array[i32, 2], i: i32) -> i32 { return a[i]; }", core::DiagnosticKind::SemaTypeMismatch);
        expectSourceDiagnostic("func bad() -> i64 { return [1, 2][2]; }", core::DiagnosticKind::SemaWarnConstantOobIndex);
        expectSourceDiagnostic("comptime const bad: i64 = [1, 2][2];", core::DiagnosticKind::SemaComptimeIndexOutOfBounds);
        expectSourceDiagnostic("func bad() -> i64 { return (true, 1)[2]; }", core::DiagnosticKind::SemaComptimeIndexOutOfBounds);
        expectSourceDiagnostic("func bad() -> void { const a: mut_slice[i32] = [7; 0]; }", core::DiagnosticKind::SemaTypeMismatch);
        expectSourceDiagnostic("func bad() -> void { const a: array[i32, 2] = [7]; }", core::DiagnosticKind::SemaTypeMismatch);
        expectSourceDiagnostic("func bad() -> void { const a = [1: 2]; }", core::DiagnosticKind::SemaMapLiteralNeedsExpectedType);
        expectSourceDiagnostic("func bad(s: slice[i32]) -> void { const a = [s...]; }", core::DiagnosticKind::SemaCollectionSpreadNoExpectedType);
    }

    // escape-lifetime. Nonempty conversions cannot escape the temporary or a returning local array.
    TEST(ValueInitializationTest, RejectsDirectDanglingViews)
    {
        expectSourceDiagnostic("func bad() -> void { const x: slice[i32] = [1]; }", core::DiagnosticKind::SemaDanglingDirectBorrow);
        expectSourceDiagnostic("func bad() -> slice[i32] { const x: array[i32, 2] = [1, 2]; return x; }", core::DiagnosticKind::SemaDanglingDirectBorrow);
        expectSourceDiagnostic("func bad() -> void { var x: slice[i32] = []; x = [1]; }", core::DiagnosticKind::SemaDanglingDirectBorrow);
    }
    // flow-switch. Exhaustiveness follows the declared variants, including an empty enum and sparse signed bits.
    TEST(ValueInitializationTest, ChecksSwitchAgainstNominalVariants)
    {
        BuiltinSemaTestHarness Harness;
        const auto Module = Harness.addSourceModule("app", R"ink(
#[tag(i8)] enum Mode { case First = -3, Second = 11; }
enum Empty {}
func inspect(mode: Mode) -> i32 {
    switch (mode) {
        case Mode.Second: { return 11; }
        default: { break; }
        case Mode.First: { return 3; }
    }
}
func unreachable(e: Empty) -> i32 { switch (e) {} }
)ink");
        ASSERT_TRUE(Module && Harness.ParsedUnits.back().Succeeded) << Harness.dumpDiagnostics();
        ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        EXPECT_TRUE(Harness.hasDiagnostic(core::DiagnosticKind::SemaWarnUnreachableDefault));
        for (const auto Name : {"inspect", "unreachable"})
        {
            const auto Def = Harness.findDecl(*Module, Name);
            ASSERT_TRUE(Def);
            const auto* Body = Harness.Session->findLoweredBody(BodyLookupKey{*Def});
            ASSERT_TRUE(Body);
            const auto* Switch = hir::dynCast<hir::HirSwitchStmt>(Body->RootBlock->Statements.front());
            ASSERT_TRUE(Switch);
            EXPECT_TRUE(Switch->CasesCoverFullDomain);
            EXPECT_FALSE(Switch->IsStringSwitch);
        }
        using enum core::DiagnosticKind;
        const std::string Prefix = "enum E { case A, B; } func classify(e: E) -> void { switch (e) { ";
        expectSourceDiagnostic(Prefix + "case E.A: {} } }", SemaSwitchEnumNotExhaustive);
        expectSourceDiagnostic(Prefix + "case E.A, E.A: {} default: {} } }", SemaSwitchDuplicateOrOverlapPattern);
        expectSourceDiagnostic(Prefix + "case E.A..=E.B: {} default: {} } }", SemaSwitchConditionTypeInvalid);
    }

    // branch-result-type and layout-packed. Choosing an unaligned place taints the join but not independent storage.
    TEST(ValueInitializationTest, PropagatesPackedConditionalPlaceAccess)
    {
        const std::string Prefix = R"ink(
struct Inner { var value: i32; var byte: u8; }
#[packed] struct Packet { var body: Inner; var data: slice[i32]; }
func check(p: &Packet, choose: bool) -> void {
    var other: i32 = 0;
)ink";
        BuiltinSemaTestHarness Harness;
        const auto Module = Harness.addSourceModule("app", Prefix + R"ink(
    (if (choose) other else p.body.value) = 12;
    const b: &u8 = p.body.byte;
    const x: &const i32 = p.data[0];
    _ = b;
    _ = x;
}
)ink");
        ASSERT_TRUE(Module && Harness.ParsedUnits.back().Succeeded) << Harness.dumpDiagnostics();
        ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        const auto Def = Harness.findDecl(*Module, "check");
        ASSERT_TRUE(Def);
        const auto* Body = Harness.Session->findLoweredBody(BodyLookupKey{*Def});
        ASSERT_TRUE(Body && Body->RootBlock->Statements.size() >= 2U);
        const auto* Assign = hir::dynCast<hir::HirAssignStmt>(Body->RootBlock->Statements[1]);
        ASSERT_TRUE(Assign);
        EXPECT_EQ(Assign->Target->kind(), hir::HirExprKind::Conditional);
        EXPECT_TRUE(Assign->Target->isUnalignedPacked());
        EXPECT_EQ(Assign->Mode, hir::AssignmentMode::Update);
        EXPECT_EQ(Assign->Plan.Update.Kind, hir::AssignmentUpdateKind::UnalignedPackedScalarOp);
        expectSourceDiagnostic(Prefix + "const bad: &const i32 = if (choose) other else p.body.value; }", core::DiagnosticKind::SemaPackedUnalignedAccessForbidden);
        expectSourceDiagnostic(Prefix + "_ = &p.body.value; }", core::DiagnosticKind::SemaPackedUnalignedAccessForbidden);
    }
} // namespace ink::sema::test
