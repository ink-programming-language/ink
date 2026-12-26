#ifndef INK_SEMA_CHECK_SCALAR_CONSTANT_FOLDER_H
#define INK_SEMA_CHECK_SCALAR_CONSTANT_FOLDER_H

#include "ink/sema/check/checked_expr.h"

namespace ink::sema
{
    class SemaSession;

    hir::ConstValId canonicalizeFloatForRuntime(SemaSession& Session, hir::ConstValId ValId);
    std::optional<hir::ConstValId> tryFoldUnaryConst(SemaSession& Session, hir::HirUnaryOpKind Op, hir::TypeId Type, hir::ConstValId OperandVal);
    std::optional<hir::ConstValId> foldBinaryValues(SemaSession& Session, frontend::ast::BinaryOpKind Op, hir::ConstValId Lhs, hir::ConstValId Rhs, hir::TypeId ResultType, core::SourceId Source, core::SourceRange OpSpan, std::optional<ConstantTrap>& Trap);
    void foldBinaryConst(SemaSession& Session, frontend::ast::BinaryOpKind Op, const CheckedExprResult& Lhs, const CheckedExprResult& Rhs, core::SourceRange OpSpan, CheckedExprResult& Out);
    std::optional<hir::ConstValId> tryFoldScalarCast(SemaSession& Session, hir::HirCastKind Cast, hir::TypeId SrcType, hir::TypeId DstType, hir::ConstValId ValId);
} // namespace ink::sema

#endif
