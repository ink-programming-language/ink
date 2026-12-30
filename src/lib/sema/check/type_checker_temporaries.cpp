#include "ink/sema/check/type_checker.h"

#include "ink/core/support/macro_utils.h"
#include "ink/hir/hir_visitor.h"
#include "ink/sema/comptime/comptime_value.h"
#include "ink/sema/session/sema_session.h"

#include <algorithm>
#include <array>
#include <vector>

namespace ink::sema
{
    std::vector<hir::StmtTemporaryCleanup> TypeChecker::statementTemporaries(const hir::HirExpr* Value, const hir::HirExpr* Next) const
    {
        std::vector<hir::StmtTemporaryCleanup> Cleanup;
        INK_RETURN_IF(Active->ExpressionTemporaries.empty(), Cleanup);
        // Walk only the committed operand trees. A losing overload can have created
        // its own HIR and private slots, which must never be cleaned on this edge.
        const auto Collect = [&, &Active = Active](this auto&& Self, const hir::HirExpr* Expr) -> void
        {
            INK_RETURN_IF(!Expr);
            const auto VisitExpr = [&](const hir::HirExpr& Child)
            {
                Self(&Child);
            };
            const auto VisitStmt = [&](this auto&& Visit, const hir::HirStmt& Stmt) -> void
            {
                hir::forEachChild(Stmt, VisitExpr, Visit);
            };
            hir::forEachChild(*Expr, VisitExpr, VisitStmt);
            if (const auto It = Active->ExpressionTemporaries.find(Expr); It != Active->ExpressionTemporaries.end())
            {
                Cleanup.push_back(It->second);
            }
        };
        Collect(Value);
        Collect(Next);
        std::ranges::reverse(Cleanup);
        return Cleanup;
    }

    const hir::HirExpr* TypeChecker::initializeProjection(const hir::HirExpr* Projection, core::SourceRange Span)
    {
        const auto& Table = Session.typeTable();
        std::vector<const hir::HirExpr*> Path;
        const auto* Root = Projection;
        bool CanMove = !hir::hasTypeFlag(Table.get(Projection->type()).Flags, hir::TypeFlags::IsNonMovable);
        for (;;)
        {
            const auto* Parent = Root;
            if (const auto* Field = hir::dynCast<hir::HirFieldAccessExpr>(Root))
            {
                Root = Field->Base;
            }
            else if (const auto* Element = hir::dynCast<hir::HirTupleElementExpr>(Root))
            {
                Root = Element->Base;
            }
            else if (const auto* Index = hir::dynCast<hir::HirArrayOrSliceIndexExpr>(Root); Index && Table.get(Index->Base->type()).Kind == hir::SemTypeKind::Array)
            {
                Root = Index->Base;
            }
            else
            {
                break;
            }
            const auto* Info = Session.layoutTable().findNominalInfo(Root->type());
            CanMove &= !Info || !Info->LayerDeinit.valid();
            Path.push_back(Parent);
        }
        INK_RETURN_IF(Path.empty() || Root->category() != hir::PlaceCategory::Rvalue || hir::hasTypeFlag(Table.get(Root->type()).Flags, hir::TypeFlags::IsUnmanaged), Projection);

        auto& Builder = *Active->Builder;
        const auto Scope = Builder.pushCleanupScope(Active->CurrentCleanup);
        const auto Store = [&](const hir::HirExpr* Value, std::vector<const hir::HirStmt*>& Inits)
        {
            const bool Scrutinee = Active->ScrutineeCleanup.valid() && Active->ScrutineeCleanup == Active->CurrentCleanup;
            const auto Kind = Scrutinee ? hir::LocalSlotKind::ScopeTemporary : hir::LocalSlotKind::StmtTemporary;
            const auto Slot = Builder.allocateSlot(hir::HirSlotDesc{.Kind = Kind, .Type = Value->type(), .Mutability = hir::Qualifier::Const, .BindingKind = hir::SlotBindingKind::Value, .Span = Value->span(), .DeclarationScope = Active->CurrentCleanup});
            Inits.push_back(Builder.buildSlotInit(Slot, Value, {}, Value->span()));
            return Slot;
        };
        std::vector<const hir::HirStmt*> Inits;
        const auto Host = Store(Root, Inits);
        const auto* Place = Builder.buildSlotRef(Host, Root->type(), hir::PlaceCategory::ConstPlace, Root->span());
        std::vector<hir::PartialMoveStep> Steps;
        auto RemainingIndices = std::ranges::count_if(Path, [](const hir::HirExpr* Item)
                                                      {
                                                          return hir::isa<hir::HirArrayOrSliceIndexExpr>(Item);
                                                      });
        std::ranges::reverse(Path);
        for (const auto* Item : Path)
        {
            const auto Access = Item->isUnalignedPacked() ? hir::PackedAccess::UnalignedPacked : hir::PackedAccess::Aligned;
            if (const auto* Field = hir::dynCast<hir::HirFieldAccessExpr>(Item))
            {
                Steps.push_back({.FieldOrTupleOrdinal = Field->FieldIndex});
                Place = Builder.buildFieldAccess(Place, Field->FieldIndex, Item->type(), hir::PlaceCategory::ConstPlace, Access, Item->span());
            }
            else if (const auto* Element = hir::dynCast<hir::HirTupleElementExpr>(Item))
            {
                Steps.push_back({.FieldOrTupleOrdinal = Element->ElementIndex});
                Place = Builder.buildTupleElement(Place, Element->ElementIndex, Item->type(), hir::PlaceCategory::ConstPlace, Access, Item->span());
            }
            else
            {
                const auto* Index = hir::cast<hir::HirArrayOrSliceIndexExpr>(Item);
                const auto* Position = Index->IndexExpr;
                if (CanMove)
                {
                    // Reuse the same evaluated index for extraction and the exclusion at cleanup.
                    const auto IndexSlot = Store(Position, Inits);
                    Steps.push_back({.Kind = hir::PartialMoveStepKind::DynamicArrayIndex, .DynamicIndexSlot = IndexSlot});
                    // A later index can have side effects or suspend. Its evaluation
                    // must not start before this projection has succeeded. The last
                    // index is checked by MoveSlot itself.
                    if (--RemainingIndices)
                    {
                        const auto Size = Position->type();
                        const auto Width = hir::integerBitWidth(Table.get(Size), Session.target());
                        const auto Count = Table.get(Index->Base->type()).ArrayCount;
                        const auto Id = Session.constValPool().intern(ComptimeValue::makeUnsignedInt(Size, *core::IntegerBits::fromUnsigned(Width, Count)));
                        const auto* Limit = Builder.buildConstVal(Id, Size, hir::PlaceCategory::Rvalue, Item->span());
                        const auto* Saved = Builder.buildSlotRef(IndexSlot, Size, hir::PlaceCategory::ConstPlace, Position->span());
                        const auto* Outside = Builder.buildBinaryArith(hir::HirBinaryOpKind::Ge, Saved, Limit, Table.builtinBool(), Item->span());
                        const auto* Trap = Builder.buildExprStmt(Builder.buildTrap(hir::HirTrapKind::BoundsCheck, Table.builtinVoid(), Item->span()), {}, Item->span());
                        const auto* Failure = Builder.buildBlock(Builder.pushCleanupScope(Scope), std::array{Trap}, Item->span());
                        Inits.push_back(Builder.buildIf(Outside, {}, Failure, nullptr, Item->span()));
                    }
                }
                else
                {
                    Place = Builder.buildArrayOrSliceIndex(Place, Position, Item->type(), hir::PlaceCategory::ConstPlace, hir::BoundsCheckMode::Checked, Access, Item->span());
                }
            }
        }

        const hir::HirExpr* Value = nullptr;
        std::span<const hir::PartialMovePath> Exclusions;
        if (CanMove)
        {
            Value = Builder.buildMoveSlot(Host, Projection->type(), Span, Steps);
            const hir::PartialMovePath Moved{hir::cast<hir::HirMoveSlotExpr>(Value)->PartialMovePath};
            Exclusions = Session.hirArena().copySlice<hir::PartialMovePath>({&Moved, 1U});
        }
        else
        {
            CheckedExprResult Borrow;
            Borrow.Type = Projection->type();
            Borrow.Payload = Place;
            Borrow.Category = hir::PlaceCategory::ConstPlace;
            Value = initializeOwnedValue(Borrow, Span);
            INK_RETURN_IF(!Value, nullptr);
        }
        const auto* Result = Builder.buildStmtExpr(Builder.buildBlock(Scope, Inits, Span), Value, Span);
        if (!hir::hasTypeFlag(Table.get(Root->type()).Flags, hir::TypeFlags::HasTrivialDrop))
        {
            Active->ExpressionTemporaries.emplace(Result, hir::StmtTemporaryCleanup{Host, Builder.allocateDropFlagForSlot(Host), Exclusions});
        }
        return Result;
    }
} // namespace ink::sema
