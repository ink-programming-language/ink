#include "sema_test_helpers.h"

#include <array>

namespace ink::sema::test
{
    // place-category. Bind locations before collecting the RHS, then initialize delayed slots and update through the saved reference.
    TEST(TupleAssignmentTest, SeparatesLocationsSnapshotsAndWrites)
    {
        BuiltinSemaTestHarness Harness;
        const auto Mod = Harness.addSourceModule("app", R"ink(
func run() -> i32 {
    var a: array[i32, 2] = [0, 1];
    var i: usize = 0;
    const n: i32;
    (i, (a[i], n)) = (1, (7, a[1]));
    return a[0] + n;
}
)ink");
        ASSERT_TRUE(Mod && Harness.ParsedUnits.back().Succeeded) << Harness.dumpDiagnostics();
        ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        const auto Def = Harness.findDecl(*Mod, "run");
        ASSERT_TRUE(Def);
        const auto* Body = Harness.Session->findLoweredBody(BodyLookupKey{*Def});
        ASSERT_TRUE(Body);
        const auto Statements = Body->RootBlock->Statements;
        ASSERT_GE(Statements.size(), 2U);
        const auto* Expression = hir::dynCast<hir::HirExprStmt>(Statements[Statements.size() - 2U]);
        ASSERT_TRUE(Expression);
        const auto* Sequence = hir::dynCast<hir::HirStmtExpr>(Expression->Expr);
        ASSERT_TRUE(Sequence && Sequence->Block);
        const auto Locations = Sequence->Block->Statements;
        ASSERT_EQ(Locations.size(), 2U);
        const auto* Location = hir::dynCast<hir::HirSlotInitStmt>(Locations.front());
        ASSERT_TRUE(Location && Body->LocalSlots[Location->Slot.Index].IsReferenceBinding);
        const auto* Bound = hir::dynCast<hir::HirBindRefExpr>(Location->InitValue);
        ASSERT_TRUE(Bound && hir::isa<hir::HirArrayOrSliceIndexExpr>(Bound->TargetPlace));
        const auto* Work = hir::dynCast<hir::HirBlockStmt>(Locations.back());
        ASSERT_TRUE(Work);
        ASSERT_EQ(Work->Statements.size(), 6U);
        for (unsigned I = 0; I < 3U; ++I)
        {
            const auto* Snapshot = hir::dynCast<hir::HirSlotInitStmt>(Work->Statements[I]);
            const auto* Write = hir::dynCast<hir::HirAssignStmt>(Work->Statements[I + 3U]);
            ASSERT_TRUE(Snapshot && Write);
            EXPECT_EQ(Write->Mode, I == 2U ? hir::AssignmentMode::FirstOrRebuildInit : hir::AssignmentMode::Update);
            if (I == 1U)
            {
                const auto* Place = hir::dynCast<hir::HirDerefExpr>(Write->Target);
                ASSERT_TRUE(Place);
                ASSERT_TRUE(hir::isa<hir::HirSlotRefExpr>(Place->PtrExpr));
                EXPECT_EQ(hir::cast<hir::HirSlotRefExpr>(Place->PtrExpr)->Slot, Location->Slot);
            }
            if (I == 2U)
            {
                EXPECT_EQ(Write->OriginalSourceCategory, hir::PlaceCategory::MutablePlace);
            }
        }
    }

    // place-category. A value snapshot needs independent copy construction even if the final update can use __assign__.
    TEST(TupleAssignmentTest, RejectsShapeMutabilityAndUnsnapshotableValues)
    {
        using enum core::DiagnosticKind;
        expectSourceDiagnostic("func run() -> void { var a: i32 = 0; (a,) = (1, 2); }", SemaTypeMismatch);
        expectSourceDiagnostic("func run() -> void { var a: i32 = 0; (a, (_, a)) = (1, 2); }", SemaTypeMismatch);
        expectSourceDiagnostic("func run() -> void { var a: i32 = 0; (a, 1) = (1, 2); }", SemaInvalidPlaceWriteOrMutBorrow);
        expectSourceDiagnostic("func run() -> void { var a: i32 = 0; (a, _) += (1, 2); }", SemaInvalidPlaceWriteOrMutBorrow);
        expectSourceDiagnostic(R"ink(
struct AssignOnly {
    func __assign__(&self, other: &const Self) -> void {}
    func __deinit__(&self) -> void {}
}
func run(src: tuple[AssignOnly, i32]) -> void {
    var a = AssignOnly();
    (a, _) = src;
}
)ink",
                               SemaNotCopyConstructible);
    }
} // namespace ink::sema::test
