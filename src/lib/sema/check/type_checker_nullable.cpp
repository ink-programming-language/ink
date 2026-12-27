#include "ink/sema/check/type_checker.h"

#include "ink/core/support/macro_utils.h"
#include "ink/sema/comptime/comptime_value.h"
#include "ink/sema/session/sema_session.h"
#include "ink/sema/session/type_display.h"
#include "type_checker_diagnostics.h"

#include <algorithm>
#include <array>
#include <vector>

namespace ink::sema
{
    namespace
    {
        namespace ast = frontend::ast;

        struct Suffix
        {
                const ast::Expr* Node;
                const ast::Expr* Base;
                bool Optional;
        };

        std::optional<Suffix> postfix(const ast::Expr* Node)
        {
            if (const auto* Member = ast::dynCast<ast::MemberAccessExpr>(Node))
            {
                return Suffix{Node, Member->Base, Member->AccessKind == ast::MemberAccessKind::QuestionDot};
            }
            if (const auto* Call = ast::dynCast<ast::CallExpr>(Node))
            {
                return Suffix{Node, Call->Callee, Call->IsOptional};
            }
            if (const auto* Index = ast::dynCast<ast::SubscriptOrGenericExpr>(Node))
            {
                return Suffix{Node, Index->Target, Index->IsOptional};
            }
            return std::nullopt;
        }

        bool isNullable(const hir::TypeTable& Table, hir::TypeId Type)
        {
            INK_RETURN_IF(!Table.contains(Type), false);
            const auto& T = Table.get(Type);
            return T.Kind == hir::SemTypeKind::Pointer || (T.Kind == hir::SemTypeKind::Function && T.FuncSig && hir::isSingleSlotFunction(*T.FuncSig));
        }
    } // namespace

    std::optional<CheckedExprResult> TypeChecker::checkNullableExpr(const ast::Expr* Expr, ScopeId Scope, std::optional<hir::TypeId> Expected)
    {
        const auto* Binary = ast::dynCast<ast::BinaryExpr>(Expr);
        const bool Fallback = Binary && Binary->Op == ast::BinaryOpKind::OrElse;
        const auto* Left = Fallback ? Binary->Left : Expr;
        if (Fallback)
        {
            while (const auto* Paren = ast::dynCast<ast::ParenExpr>(Left))
            {
                Left = Paren->Inner;
            }
        }
        // Parentheses delimit a postfix chain. Only orelse can see through
        // outer parentheses around its entire left operand.
        const auto* First = Left;
        for (auto Item = postfix(Left); Item; Item = postfix(Item->Base))
        {
            if (Item->Optional)
            {
                First = Item->Base;
            }
        }
        INK_RETURN_IF(!Fallback && First == Left, std::nullopt);
        const auto Span = Expr->getSourceRange();
        auto& Table = Session.typeTable();
        const auto Err = CheckedExprResult::error(Table.builtinError());
        const auto BadPointer = [&](hir::TypeId Type, core::SourceRange Where, std::string_view Operation)
        {
            return errorExpr<core::DiagnosticKind::SemaInvalidUnaryOrBinaryOp>(Where, Operation, "expected a pointer, got " + formatTypeName(Session, Type));
        };
        if (Fallback && Left->getKind() == ast::ExprKind::NullptrLiteral)
        {
            INK_RETURN_IF(Expected && !isNullable(Table, *Expected), BadPointer(*Expected, Left->getSourceRange(), "orelse"));
            const auto RightSpan = Binary->Right->getSourceRange();
            auto Right = checkExpr(Binary->Right, Scope, Expected);
            INK_RETURN_IF(Right.isError(), Err);
            INK_RETURN_IF(!Expected && (Right.IsDivergent || !isNullable(Table, Right.Type)), errorExpr<core::DiagnosticKind::SemaBareNullptrWithoutExpectedType>(Left->getSourceRange()));
            Right = finalizeUntypedOrConvert(std::move(Right), Expected, RightSpan);
            INK_RETURN_IF(Right.isError() || !Right.expression(), Err);
            if (Right.Category != hir::PlaceCategory::Rvalue)
            {
                const std::array Args = {Right.expression()};
                Right.Payload = Active->Builder->buildConstruct({.InitKind = hir::ConstructInitKind::DirectValueInit, .ConstructedType = Right.Type}, {}, Args, {}, Span);
                Right.Category = hir::PlaceCategory::Rvalue;
            }
            return Right;
        }

        auto Value = checkExpr(First, Scope);
        INK_RETURN_IF(Value.isError(), Err);
        auto& Builder = *Active->Builder;
        const auto Block = Builder.pushCleanupScope(Active->CurrentCleanup);
        const hir::HirExpr* Guard = nullptr;
        std::vector<const hir::HirStmt*> Statements;
        const auto Null = [&](hir::TypeId Type, core::SourceRange Where)
        {
            const auto Id = Session.constValPool().intern(ComptimeValue::makeNullPtr(Type));
            return Builder.buildConstVal(Id, Type, hir::PlaceCategory::Rvalue, Where);
        };
        const auto SaveReceiver = [&](core::SourceRange Where)
        {
            // A missing earlier receiver propagates a typed null into the
            // next pointer slot. Thus the fallback has one HIR site even for
            // nested guards or an await in its expression. Each slot has an
            // unconditional initializer and is live through the final arm.
            const auto Type = Value.Type;
            const auto* Empty = Null(Type, Where);
            const auto* Init = Guard ? Builder.buildConditional(Guard, Value.expression(), Empty, Type, hir::PlaceCategory::Rvalue, hir::PackedAccess::Aligned, Where) : Value.expression();
            const auto Slot = Builder.allocateSlot({.Kind = hir::LocalSlotKind::StmtTemporary, .Type = Type, .Span = Where, .DeclarationScope = Active->CurrentCleanup});
            Statements.push_back(Builder.buildSlotInit(Slot, Init, {}, Where));
            const auto* Read = Builder.buildSlotRef(Slot, Type, hir::PlaceCategory::ConstPlace, Where);
            Guard = Builder.buildBinaryArith(hir::HirBinaryOpKind::Ne, Read, Empty, Table.builtinBool(), Where);
            Value = CheckedExprResult{};
            Value.Type = Type;
            Value.Category = hir::PlaceCategory::ConstPlace;
            Value.Payload = Read;
        };

        std::vector<Suffix> Suffixes;
        for (auto Item = postfix(Left); Item && Item->Node != First; Item = postfix(Item->Base))
        {
            Suffixes.push_back(*Item);
        }
        std::ranges::reverse(Suffixes);
        for (std::size_t I = 0; I < Suffixes.size(); ++I)
        {
            const auto& Step = Suffixes[I];
            const auto Where = Step.Base->getSourceRange();
            const auto* Call = ast::dynCast<ast::CallExpr>(Step.Node);
            if (Step.Optional)
            {
                INK_RETURN_IF(!Value.expression() || !isNullable(Table, Value.Type), BadPointer(Value.Type, Where, "?."));
                SaveReceiver(Where);
                const auto& Pointer = Table.get(Value.Type);
                if (Pointer.Kind == hir::SemTypeKind::Pointer)
                {
                    Value.Type = Pointer.ElementType;
                    Value.Category = Pointer.IsConstQual ? hir::PlaceCategory::ConstPlace : hir::PlaceCategory::MutablePlace;
                    Value.Payload = Builder.buildDeref(Value.expression(), Value.Type, Value.Category, Where);
                }
                else if (!Call)
                {
                    return errorExpr<core::DiagnosticKind::SemaExprNotCallableIndexableOrDeref>(Where, formatTypeName(Session, Value.Type), "dereferenced");
                }
            }
            if (Call)
            {
                Value = checkCallExpr(*Call, Scope, std::move(Value));
            }
            else if (const auto* Index = ast::dynCast<ast::SubscriptOrGenericExpr>(Step.Node))
            {
                const ast::SubscriptOrGenericExpr Access(Index->Target, Index->Args, false, Index->getSourceRange());
                Value = checkIndexedExpr(Access, Scope, std::move(Value));
            }
            else
            {
                const auto& Member = *ast::cast<ast::MemberAccessExpr>(Step.Node);
                const ast::MemberAccessExpr Access(Member.Base, Member.Member, Step.Optional ? ast::MemberAccessKind::Dot : Member.AccessKind, Member.OpSpan, Member.getSourceRange());
                const bool Callee = I + 1U < Suffixes.size() && ast::dynCast<ast::CallExpr>(Suffixes[I + 1U].Node);
                Value = checkFieldOrMethod(std::move(Value), Access, Scope, Callee ? ExprUse::Callee : ExprUse::Value);
            }
            INK_RETURN_IF(Value.isError(), Err);
        }
        INK_RETURN_IF(!Value.expression(), BadPointer(Value.Type, Left->getSourceRange(), "?."));
        const bool Pointer = isNullable(Table, Value.Type);
        INK_RETURN_IF(!Pointer && (!Guard || (Fallback && Value.Type == Table.builtinVoid())), BadPointer(Value.Type, Left->getSourceRange(), "orelse"));
        INK_RETURN_IF(!Fallback && !Pointer && Value.Type != Table.builtinVoid(), errorExpr<core::DiagnosticKind::SemaOptionalChainUnhandledValue>(Left->getSourceRange()));
        if (Pointer && Fallback)
        {
            SaveReceiver(Left->getSourceRange());
        }
        CheckedExprResult Out;
        Out.Type = Fallback && Expected ? *Expected : Value.Type;
        auto Success = finalizeUntypedOrConvert(std::move(Value), Out.Type, Left->getSourceRange());
        INK_RETURN_IF(Success.isError() || !Success.expression(), Err);
        const auto* Then = initializeOwnedValue(Success, Left->getSourceRange());
        INK_RETURN_IF(!Then, Err);
        const hir::HirExpr* Else = nullptr;
        if (Fallback)
        {
            const auto RightSpan = Binary->Right->getSourceRange();
            auto Other = finalizeUntypedOrConvert(checkExpr(Binary->Right, Scope, Out.Type), Out.Type, RightSpan);
            INK_RETURN_IF(Other.isError() || !Other.expression(), Err);
            Else = initializeOwnedValue(Other, RightSpan);
            INK_RETURN_IF(!Else, Err);
        }
        else if (Pointer)
        {
            Else = Null(Out.Type, Span);
        }
        else
        {
            Else = Builder.buildStmtExpr(Builder.buildBlock(Builder.pushCleanupScope(Block), {}, Span), nullptr, Span);
        }
        const auto* Choice = Builder.buildConditional(Guard, Then, Else, Out.Type, hir::PlaceCategory::Rvalue, hir::PackedAccess::Aligned, Span);
        Out.Payload = Builder.buildStmtExpr(Builder.buildBlock(Block, Statements, Span), Choice, Span);
        return Out;
    }
} // namespace ink::sema
