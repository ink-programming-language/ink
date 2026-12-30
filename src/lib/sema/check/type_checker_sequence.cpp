#include "ink/sema/check/type_checker.h"

#include "ink/core/support/macro_utils.h"
#include "ink/sema/check/binary_op_map.h"
#include "ink/sema/comptime/comptime_value.h"
#include "ink/sema/session/sema_session.h"
#include "type_checker_diagnostics.h"

#include <array>
#include <vector>

namespace ink::sema
{
    CheckedExprResult TypeChecker::lowerSequenceOperation(const frontend::ast::BinaryExpr& Expr, CheckedExprResult Left, CheckedExprResult Right)
    {
        using enum hir::PlaceCategory;
        using enum hir::SemTypeKind;
        auto& Builder = *Active->Builder;
        auto& Table = Session.typeTable();
        const auto ErrorResult = CheckedExprResult::error(Table.builtinError());
        const auto Span = Expr.getSourceRange();
        const auto Boolean = Table.builtinBool();
        const auto Size = Table.builtinSizeInt(hir::Signedness::Unsigned);
        const auto Kind = Table.get(Left.Type).Kind;
        if (Kind != String)
        {
            const auto Comparable = queryProtocol(ProtocolOpKind::HasEq, Left.Type, Active->OwnerModule, {}, Active->Source, Expr.OpSpan);
            INK_RETURN_IF(!Comparable, ErrorResult);
            INK_RETURN_IF(!*Comparable, errorExpr<core::DiagnosticKind::SemaInvalidUnaryOrBinaryOp>(Expr.OpSpan, "comparison", "an element cannot be compared as two read-only places"));
        }

        // Locate the left place before evaluating the right operand, but load
        // its contents afterwards. The saved reference also crosses an await.
        const auto Scope = Builder.pushCleanupScope(Active->CurrentCleanup);
        const ScopedValue ScopeGuard(Active->CurrentCleanup, Scope);
        std::vector<const hir::HirStmt*> Prefix;
        if (Left.Category != Rvalue)
        {
            Left.Category = ConstPlace;
        }
        if (Right.Category != Rvalue)
        {
            Right.Category = ConstPlace;
        }
        INK_RETURN_IF(!saveOperand(Left, Scope, Prefix, true, false, true).valid() || !saveOperand(Right, Scope, Prefix, true).valid(), ErrorResult);
        const auto Number = [&](std::uint64_t Value)
        {
            const auto Width = hir::integerBitWidth(Table.get(Size), Session.target());
            const auto Id = Session.constValPool().intern(ComptimeValue::makeUnsignedInt(Size, *core::IntegerBits::fromUnsigned(Width, Value)));
            return Builder.buildConstVal(Id, Size, Rvalue, Span);
        };
        const auto True = Session.constValPool().intern(ComptimeValue::makeBool(Boolean, true));
        const auto* Equal = Builder.buildConstVal(True, Boolean, Rvalue, Span);
        const auto Length = [&](const hir::HirExpr* View)
        {
            const std::array Args{View};
            const std::array Order{0U};
            hir::HirCallDesc Desc;
            Desc.Target = hir::HirIntrinsicCallTarget{.Kind = hir::HirIntrinsicKind::SliceLength, .TargetType = View->type()};
            Desc.OrderedEvalArgs = Args;
            Desc.ParamToEvalOrderMap = Order;
            Desc.ResultType = Size;
            Desc.Span = Span;
            return Builder.buildCall(Desc);
        };
        const frontend::ast::BinaryExpr Equality(frontend::ast::BinaryOpKind::Equal, Expr.OpSpan, Expr.Left, Expr.Right, Span);
        const auto Compare = [&, &Checker = *this](this auto&& Self, const hir::HirExpr* A, const hir::HirExpr* B, hir::CleanupScopeId Parent) -> const hir::HirExpr*
        {
            const auto Type = A->type();
            const auto& Value = Table.get(Type);
            if (Value.Kind == Reference)
            {
                return Self(Builder.buildDeref(A, Value.ElementType, ConstPlace, Span), Builder.buildDeref(B, Value.ElementType, ConstPlace, Span), Parent);
            }
            if (Value.Kind == Tuple)
            {
                const hir::HirExpr* Result = Equal;
                for (std::uint32_t I = 0; I < Value.TupleElements.size(); ++I)
                {
                    const auto Element = Value.TupleElements[I];
                    const auto* X = Builder.buildTupleElement(A, I, Element, ConstPlace, hir::PackedAccess::Aligned, Span);
                    const auto* Y = Builder.buildTupleElement(B, I, Element, ConstPlace, hir::PackedAccess::Aligned, Span);
                    const auto* Item = Self(X, Y, Parent);
                    INK_RETURN_IF(!Item, nullptr);
                    Result = Builder.buildShortCircuitLogical(hir::HirLogicalOpKind::And, Result, Item, Span);
                }
                return Result;
            }
            if (Value.Kind == Array || Value.Kind == Slice)
            {
                // Keep the loop compact for repeated arrays. Slice descriptors
                // are snapped once, even if an element comparison mutates one.
                INK_RETURN_IF(Value.Kind == Array && !Value.ArrayCount, Equal);
                const auto Sequence = Builder.pushCleanupScope(Parent);
                std::vector<const hir::HirStmt*> Steps;
                const auto Save = [&](const hir::HirExpr* Input, bool Mutable)
                {
                    const auto Slot = Builder.allocateSlot({.Kind = hir::LocalSlotKind::StmtTemporary, .Type = Input->type(), .Mutability = Mutable ? hir::Qualifier::Mut : hir::Qualifier::Const, .Span = Span, .DeclarationScope = Sequence});
                    Steps.push_back(Builder.buildSlotInit(Slot, Input, {}, Span));
                    return Builder.buildSlotRef(Slot, Input->type(), Mutable ? MutablePlace : ConstPlace, Span);
                };
                const hir::HirExpr* Count = nullptr;
                const hir::HirExpr* Initial = Equal;
                if (Value.Kind == Slice)
                {
                    A = Save(A, false);
                    B = Save(B, false);
                    Count = Length(A);
                    Initial = Builder.buildBinaryArith(hir::HirBinaryOpKind::Eq, Count, Length(B), Boolean, Span);
                }
                else
                {
                    Count = Number(Value.ArrayCount);
                }
                const auto* Match = Save(Initial, true);
                const auto* Index = Save(Number(0U), true);
                const auto* InBounds = Builder.buildBinaryArith(hir::HirBinaryOpKind::Lt, Index, Count, Boolean, Span);
                const auto* Condition = Builder.buildShortCircuitLogical(hir::HirLogicalOpKind::And, Match, InBounds, Span);
                const auto Element = [&](const hir::HirExpr* Base)
                {
                    return Builder.buildArrayOrSliceIndex(Base, Index, Value.ElementType, ConstPlace, hir::BoundsCheckMode::Unchecked, hir::PackedAccess::Aligned, Span);
                };
                const auto Body = Builder.pushCleanupScope(Sequence, hir::CleanupScopeFlags::LoopBody);
                const auto* Item = Self(Element(A), Element(B), Body);
                INK_RETURN_IF(!Item, nullptr);
                const auto* Test = Builder.buildAssign(hir::AssignmentMode::Undetermined, Match, Item, Boolean, {}, {}, Span);
                const auto* Next = Builder.buildBinaryArith(hir::HirBinaryOpKind::Add, Index, Number(1U), Size, Span);
                const auto* Advance = Builder.buildAssign(hir::AssignmentMode::Undetermined, Index, Next, Size, {}, {}, Span);
                const auto* Loop = Builder.buildBlock(Body, std::array{Test, Advance}, Span);
                Steps.push_back(Builder.buildWhile(Sequence, Condition, {}, false, Loop, Checker.Active->NextTargetId++, Span));
                const auto* ValueResult = Builder.buildBinaryArith(hir::HirBinaryOpKind::Eq, Match, Equal, Boolean, Span);
                return Builder.buildStmtExpr(Builder.buildBlock(Sequence, Steps, Span), ValueResult, Span);
            }
            if (const auto* Info = Checker.Session.layoutTable().findNominalInfo(Type); Info && !Info->EnumTagType.valid())
            {
                const ScopedValue ParentGuard(Checker.Active->CurrentCleanup, Parent);
                return Checker.checkBinaryProtocol(Equality, {.Type = Type, .Category = ConstPlace, .Payload = A}, {.Type = Type, .Category = ConstPlace, .Payload = B}).expression();
            }
            return Builder.buildBinaryArith(hir::HirBinaryOpKind::Eq, A, B, Boolean, Span);
        };

        CheckedExprResult Result;
        Result.Type = Expr.Op == frontend::ast::BinaryOpKind::Add ? Left.Type : Boolean;
        const hir::HirExpr* Operation = nullptr;
        if (Kind == String)
        {
            Operation = Builder.buildBinaryArith(mapBinaryOp(Expr.Op), Left.expression(), Right.expression(), Result.Type, Span);
        }
        else
        {
            Operation = Compare(Left.expression(), Right.expression(), Scope);
            INK_RETURN_IF(!Operation, ErrorResult);
            if (Expr.Op == frontend::ast::BinaryOpKind::NotEqual)
            {
                Operation = Builder.buildUnaryArith(hir::HirUnaryOpKind::LogicalNot, Operation, Boolean, Span);
            }
        }
        Result.Payload = Builder.buildStmtExpr(Builder.buildBlock(Scope, Prefix, Span), Operation, Span);
        return Result;
    }
} // namespace ink::sema
