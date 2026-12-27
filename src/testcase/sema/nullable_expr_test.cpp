#include "sema_test_helpers.h"

namespace ink::sema::test
{
    // op-optional-chain. Nested guards carry a typed empty pointer, with a single fallback call outside both guards.
    TEST(NullableExprTest, EvaluatesEachReceiverOnceAndPreservesTheFallbackSite)
    {
        BuiltinSemaTestHarness Harness;
        const auto Mod = Harness.addSourceModule("app", R"ink(
struct Node { var next: *Node; var n: i32; }
func get() -> *Node { return nullptr; }
func fallback() -> i32 { return 13; }
public func entry() -> i32 { return ((get()?.next?.n)) orelse fallback(); }
)ink");
        ASSERT_TRUE(Mod && Harness.ParsedUnits.back().Succeeded) << Harness.dumpDiagnostics();
        ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        const auto Def = Harness.findDecl(*Mod, "entry");
        ASSERT_TRUE(Def);
        const auto* Body = Harness.Session->findLoweredBody(BodyLookupKey{*Def});
        ASSERT_TRUE(Body);
        ASSERT_EQ(Body->RootBlock->Statements.size(), 1U);
        const auto* Return = hir::dynCast<hir::HirReturnStmt>(Body->RootBlock->Statements.front());
        ASSERT_TRUE(Return);
        const auto* Chain = hir::dynCast<hir::HirStmtExpr>(Return->Value);
        ASSERT_TRUE(Chain);
        EXPECT_EQ(Chain->category(), hir::PlaceCategory::Rvalue);
        const auto Stmts = Chain->Block->Statements;
        ASSERT_EQ(Stmts.size(), 2U);
        const auto* First = hir::dynCast<hir::HirSlotInitStmt>(Stmts[0]);
        const auto* Second = hir::dynCast<hir::HirSlotInitStmt>(Stmts[1]);
        ASSERT_TRUE(First && Second);
        EXPECT_NE(First->Slot, Second->Slot);
        EXPECT_EQ(Body->LocalSlots[First->Slot.Index].Kind, hir::LocalSlotKind::StmtTemporary);
        EXPECT_EQ(Body->LocalSlots[Second->Slot.Index].Kind, hir::LocalSlotKind::StmtTemporary);
        EXPECT_EQ(First->InitValue->kind(), hir::HirExprKind::Call);
        const auto* Guard = hir::dynCast<hir::HirConditionalExpr>(Second->InitValue);
        ASSERT_TRUE(Guard);
        EXPECT_EQ(Guard->ThenExpr->kind(), hir::HirExprKind::FieldAccess);
        EXPECT_EQ(Guard->ElseExpr->kind(), hir::HirExprKind::ConstVal);
        const auto* Choice = hir::dynCast<hir::HirConditionalExpr>(Chain->ResultExpr);
        ASSERT_TRUE(Choice);
        EXPECT_EQ(Choice->ThenExpr->kind(), hir::HirExprKind::FieldAccess);
        EXPECT_EQ(Choice->ElseExpr->kind(), hir::HirExprKind::Call);
    }

    // op-nullable-ops. A grouped isolated null has no success edge. The right side determines its pointer type.
    TEST(NullableExprTest, IsolatedNullLowersOnlyTheRightSide)
    {
        BuiltinSemaTestHarness Harness;
        const auto Mod = Harness.addSourceModule("app", R"ink(
func get() -> *i32 { return nullptr; }
public func entry() -> *i32 { const p = ((nullptr)) orelse get(); return p; }
)ink");
        ASSERT_TRUE(Mod && Harness.ParsedUnits.back().Succeeded) << Harness.dumpDiagnostics();
        ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        const auto Def = Harness.findDecl(*Mod, "entry");
        ASSERT_TRUE(Def);
        const auto* Body = Harness.Session->findLoweredBody(BodyLookupKey{*Def});
        ASSERT_TRUE(Body);
        ASSERT_EQ(Body->LocalSlots.size(), 2U);
        EXPECT_EQ(Body->LocalSlots[0].Kind, hir::LocalSlotKind::SretTarget);
        EXPECT_EQ(Body->LocalSlots[1].Kind, hir::LocalSlotKind::LocalVar);
        ASSERT_EQ(Body->RootBlock->Statements.size(), 2U);
        const auto* Slot = hir::dynCast<hir::HirSlotInitStmt>(Body->RootBlock->Statements.front());
        ASSERT_TRUE(Slot);
        EXPECT_EQ(Slot->Slot, Body->LocalSlots[1].Id);
        EXPECT_EQ(Slot->InitValue->kind(), hir::HirExprKind::Call);
        EXPECT_EQ(Slot->InitValue->type(), Body->Signature.ReturnType);
    }

    // op-optional-chain. Grouping cannot discard a non-pointer value or exempt a skipped path from type checking.
    TEST(NullableExprTest, RejectsMissingFallbackInvalidReceiverAndVoidSuccess)
    {
        using enum core::DiagnosticKind;
        expectSourceDiagnostic("struct S { var n: i32; } func f(p: *S) -> void { const x = (p?.n); }", SemaOptionalChainUnhandledValue);
        expectSourceDiagnostic("func f(p: *array[i32, 2]) -> void { _ = p?.[0]; }", SemaOptionalChainUnhandledValue);
        expectSourceDiagnostic("func f(p: i32) -> i32 { return p?.n orelse 1; }", SemaInvalidUnaryOrBinaryOp);
        expectSourceDiagnostic("func f(p: func_ptr() -> void) -> i32 { return p?.() orelse 1; }", SemaInvalidUnaryOrBinaryOp);
        expectSourceDiagnostic("func f() -> void { const p = nullptr orelse nullptr; }", SemaBareNullptrWithoutExpectedType);
    }
} // namespace ink::sema::test
