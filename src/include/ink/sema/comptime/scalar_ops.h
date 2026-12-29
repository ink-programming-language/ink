#ifndef INK_SEMA_COMPTIME_SCALAR_OPS_H
#define INK_SEMA_COMPTIME_SCALAR_OPS_H

#include "ink/core/source/source_id.h"
#include "ink/core/source/source_range.h"
#include "ink/hir/hir_expr.h"
#include "ink/hir/types.h"
#include "ink/sema/comptime/comptime_value.h"

#include <compare>
#include <optional>

namespace ink::sema
{
    class SemaSession;

    // Distinct Ink declarations can denote the same external address; only compare
    // declaration identities when the linker cannot alias the pair.
    bool canCompareExternalSymbols(SemaSession& Session, hir::DefId Left, hir::DefId Right, core::SourceId Source, core::SourceRange Span);

    std::optional<bool> evalHirOrdering(hir::HirBinaryOpKind Op, std::partial_ordering Ordering) noexcept;

    enum class IntegerBinaryOpError : std::uint8_t
    {
        None,
        DivideByZero,
        NegativeShift,
        Invalid,
    };

    struct IntegerBinaryOpResult
    {
            std::optional<ComptimeValue> Value;
            IntegerBinaryOpError Error = IntegerBinaryOpError::None;
    };

    std::optional<ComptimeValue> applyUnaryScalarOp(const hir::TypeTable& Types, hir::HirUnaryOpKind Op, hir::TypeId ResultType, const ComptimeValue& Operand);
    IntegerBinaryOpResult applyIntegerBinaryOp(hir::HirBinaryOpKind Op, hir::TypeId ResultType, hir::TypeId BoolType, bool Signed, const ComptimeValue& Lhs, const ComptimeValue& Rhs, bool RhsSigned);
    std::optional<ComptimeValue> applyFloatBinaryOp(hir::HirBinaryOpKind Op, hir::TypeId ResultType, hir::TypeId BoolType, const ComptimeValue& Lhs, const ComptimeValue& Rhs);
    std::optional<ComptimeValue> applyScalarCast(const hir::TypeTable& Types, hir::HirCastKind Cast, hir::TypeId SrcType, hir::TypeId DstType, const ComptimeValue& Value);
} // namespace ink::sema

#endif
