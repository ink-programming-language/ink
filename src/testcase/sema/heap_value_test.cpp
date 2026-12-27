#include "sema_test_helpers.h"

namespace ink::sema::test
{
    // mem-new-delete. Scalar allocation copies a place while placement initialization directly consumes an rvalue.
    TEST(HeapValueTest, CarriesTheAddressAndValueInSeparateOperands)
    {
        BuiltinSemaTestHarness Harness;
        const auto Mod = Harness.addSourceModule("app", R"ink(
public func entry(x: i32) -> void {
    const p = new i32(x);
    const q = new[p] i32(2);
    delete q;
}
)ink");
        ASSERT_TRUE(Mod && Harness.ParsedUnits.back().Succeeded) << Harness.dumpDiagnostics();
        ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        const auto Def = Harness.findDecl(*Mod, "entry");
        ASSERT_TRUE(Def);
        const auto* Body = Harness.Session->findLoweredBody(BodyLookupKey{*Def});
        ASSERT_TRUE(Body);
        const auto Stmts = Body->RootBlock->Statements;
        ASSERT_EQ(Stmts.size(), 3U);
        const auto* First = hir::dynCast<hir::HirSlotInitStmt>(Stmts[0]);
        const auto* Second = hir::dynCast<hir::HirSlotInitStmt>(Stmts[1]);
        const auto* Third = hir::dynCast<hir::HirExprStmt>(Stmts[2]);
        ASSERT_TRUE(First && Second && Third);
        const auto* Heap = hir::dynCast<hir::HirHeapNewExpr>(First->InitValue);
        const auto* Placement = hir::dynCast<hir::HirPlacementNewExpr>(Second->InitValue);
        const auto* Delete = hir::dynCast<hir::HirHeapDeleteExpr>(Third->Expr);
        ASSERT_TRUE(Heap && Placement && Delete);
        ASSERT_EQ(Heap->OrderedEvalArgs.size(), 1U);
        EXPECT_EQ(Heap->Plan.InitKind, hir::ConstructInitKind::SynthesizedMemberwiseCopy);
        EXPECT_EQ(Heap->OrderedEvalArgs.front()->kind(), hir::HirExprKind::SlotRef);
        const auto& Pointer = Harness.Session->typeTable().get(Heap->type());
        EXPECT_EQ(Pointer.Kind, hir::SemTypeKind::Pointer);
        EXPECT_FALSE(Pointer.IsConstQual);
        EXPECT_EQ(Pointer.ElementType, Heap->Plan.ConstructedType);
        ASSERT_EQ(Placement->OrderedEvalArgs.size(), 1U);
        EXPECT_EQ(Placement->Plan.InitKind, hir::ConstructInitKind::DirectValueInit);
        EXPECT_EQ(Placement->Plan.ConstructedType, Pointer.ElementType);
        EXPECT_EQ(Placement->OrderedEvalArgs.front()->kind(), hir::HirExprKind::ConstVal);
        EXPECT_FALSE(Placement->IsDirectUnionFieldAddr);
        EXPECT_EQ(hir::cast<hir::HirSlotRefExpr>(Placement->PlacementAddress)->Slot, First->Slot);
        EXPECT_EQ(hir::cast<hir::HirSlotRefExpr>(Delete->PtrExpr)->Slot, Second->Slot);
        EXPECT_EQ(Delete->type(), Harness.Session->typeTable().builtinVoid());
    }

    // mem-new-delete. Only taking the member address in the placement operand can change the active union field.
    TEST(HeapValueTest, RetainsDirectUnionMemberIdentity)
    {
        BuiltinSemaTestHarness Harness;
        const auto Mod = Harness.addSourceModule("app", R"ink(
union U { var n: i32; var b: u8; }
public func entry() -> void {
    var u = U(n = 1);
    const p = new[&u.b] u8(7);
    const q = new[p] u8(8);
}
)ink");
        ASSERT_TRUE(Mod && Harness.ParsedUnits.back().Succeeded) << Harness.dumpDiagnostics();
        ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        const auto Def = Harness.findDecl(*Mod, "entry");
        ASSERT_TRUE(Def);
        const auto* Body = Harness.Session->findLoweredBody(BodyLookupKey{*Def});
        ASSERT_TRUE(Body);
        const auto Stmts = Body->RootBlock->Statements;
        ASSERT_EQ(Stmts.size(), 3U);
        const auto* Direct = hir::dynCast<hir::HirPlacementNewExpr>(hir::cast<hir::HirSlotInitStmt>(Stmts[1])->InitValue);
        const auto* Indirect = hir::dynCast<hir::HirPlacementNewExpr>(hir::cast<hir::HirSlotInitStmt>(Stmts[2])->InitValue);
        ASSERT_TRUE(Direct && Indirect);
        EXPECT_TRUE(Direct->IsDirectUnionFieldAddr);
        EXPECT_TRUE(hir::cast<hir::HirAddressOfExpr>(Direct->PlacementAddress)->IsDirectUnionFieldAddr);
        EXPECT_FALSE(Indirect->IsDirectUnionFieldAddr);
    }

    // init-syntax-scope. Neither same-type union copying nor in-place struct creation selects a field constructor.
    TEST(HeapValueTest, SameTypeInitializationBypassesConstructors)
    {
        BuiltinSemaTestHarness Harness;
        const auto Mod = Harness.addSourceModule("app", R"ink(
public union U { var n: i32; var b: u8; }
struct S { var n: i32; func __construct__(&self, x: i32) -> void { self.n = x; } }
public func entry(u: U) -> void {
    const p = new U(u);
    const q = new S(S(9));
    delete p;
    delete q;
}
)ink");
        ASSERT_TRUE(Mod && Harness.ParsedUnits.back().Succeeded) << Harness.dumpDiagnostics();
        ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        const auto Def = Harness.findDecl(*Mod, "entry");
        ASSERT_TRUE(Def);
        const auto* Body = Harness.Session->findLoweredBody(BodyLookupKey{*Def});
        ASSERT_TRUE(Body);
        const auto Stmts = Body->RootBlock->Statements;
        ASSERT_EQ(Stmts.size(), 4U);
        const auto* Union = hir::dynCast<hir::HirHeapNewExpr>(hir::cast<hir::HirSlotInitStmt>(Stmts[0])->InitValue);
        const auto* Struct = hir::dynCast<hir::HirHeapNewExpr>(hir::cast<hir::HirSlotInitStmt>(Stmts[1])->InitValue);
        ASSERT_TRUE(Union && Struct);
        EXPECT_EQ(Union->Plan.InitKind, hir::ConstructInitKind::SynthesizedMemberwiseCopy);
        EXPECT_EQ(Struct->Plan.InitKind, hir::ConstructInitKind::DirectValueInit);
        EXPECT_FALSE(Struct->Plan.SelectedCtorOrCopy.valid());
        ASSERT_EQ(Struct->OrderedEvalArgs.size(), 1U);
        const auto* Value = hir::dynCast<hir::HirConstructExpr>(Struct->OrderedEvalArgs.front());
        ASSERT_TRUE(Value);
        EXPECT_EQ(Value->Plan.InitKind, hir::ConstructInitKind::UserConstructorCall);
    }

    // mem-new-delete. Reject wrong pointee, qualifier and arity before a malformed allocation reaches HIR.
    TEST(HeapValueTest, RejectsInvalidObjectAndAddressTypes)
    {
        expectSourceDiagnostic("func bad() -> void { _ = new void(1); }", core::DiagnosticKind::SemaInvalidNewDeleteOperandType);
        expectSourceDiagnostic("func bad() -> void { _ = allocBuffer[void](1); }", core::DiagnosticKind::SemaInvalidNewDeleteOperandType);
        expectSourceDiagnostic("func bad(p: *u8) -> void { _ = new[p] i32(1); }", core::DiagnosticKind::SemaInvalidNewDeleteOperandType);
        expectSourceDiagnostic("func bad(p: *const i32) -> void { delete p; }", core::DiagnosticKind::SemaInvalidNewDeleteOperandType);
        expectSourceDiagnostic("func bad(p: i32) -> void { delete p; }", core::DiagnosticKind::SemaInvalidNewDeleteOperandType);
        expectSourceDiagnostic("func bad() -> void { _ = new i32(); }", core::DiagnosticKind::SemaInvalidSuperOrNewDeleteUse);
        expectSourceDiagnostic("func bad() -> void { _ = new i32(1, 2); }", core::DiagnosticKind::SemaInvalidSuperOrNewDeleteUse);
    }
} // namespace ink::sema::test
