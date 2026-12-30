#ifndef INK_SEMA_FLOW_PLACE_WALK_H
#define INK_SEMA_FLOW_PLACE_WALK_H

#include "ink/hir/hir_expr.h"
#include "ink/hir/hir_visitor.h"
#include "ink/sema/session/constant_reader.h"
#include "ink/sema/session/sema_session.h"

#include <cstdint>
#include <optional>

namespace ink::sema::detail
{
    struct PlaceProjectionStep
    {
            const hir::HirExpr* Base = nullptr;
            std::optional<std::uint64_t> Component;
            bool IsSliceIndex = false;
    };

    inline std::optional<PlaceProjectionStep> peelPlaceProjection(const SemaSession& Session, const hir::HirExpr* Place)
    {
        if (const auto* Field = hir::dynCast<hir::HirFieldAccessExpr>(Place))
        {
            return PlaceProjectionStep{.Base = Field->Base, .Component = Field->FieldIndex};
        }
        if (const auto* Element = hir::dynCast<hir::HirTupleElementExpr>(Place))
        {
            return PlaceProjectionStep{.Base = Element->Base, .Component = Element->ElementIndex};
        }
        if (const auto* Subscript = hir::dynCast<hir::HirArrayOrSliceIndexExpr>(Place))
        {
            if (Session.typeTable().get(Subscript->Base->type()).Kind != hir::SemTypeKind::Array)
            {
                return PlaceProjectionStep{.Base = Subscript->Base, .Component = std::nullopt, .IsSliceIndex = true};
            }
            const auto* Number = hir::dynCast<hir::HirConstValExpr>(Subscript->IndexExpr);
            return PlaceProjectionStep{.Base = Subscript->Base, .Component = Number ? readConstantIndex(Session, Number->Value) : std::nullopt};
        }
        return std::nullopt;
    }

    inline const hir::HirExpr* stripPlaceProjections(const hir::HirExpr* Place) noexcept
    {
        while (Place != nullptr)
        {
            if (const auto* Field = hir::dynCast<hir::HirFieldAccessExpr>(Place))
            {
                Place = Field->Base;
            }
            else if (const auto* Element = hir::dynCast<hir::HirTupleElementExpr>(Place))
            {
                Place = Element->Base;
            }
            else if (const auto* Index = hir::dynCast<hir::HirArrayOrSliceIndexExpr>(Place))
            {
                Place = Index->Base;
            }
            else
            {
                break;
            }
        }
        return Place;
    }

    inline const hir::HirExpr* addressPlaceOperand(const hir::HirExpr* Address) noexcept
    {
        if (const auto* Take = hir::dynCast<hir::HirAddressOfExpr>(Address))
        {
            return Take->PlaceExpr;
        }
        if (const auto* Bind = hir::dynCast<hir::HirBindRefExpr>(Address))
        {
            return Bind->TargetPlace;
        }
        return nullptr;
    }
} // namespace ink::sema::detail

#endif
