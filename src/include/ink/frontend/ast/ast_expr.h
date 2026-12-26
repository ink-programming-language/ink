#ifndef INK_FRONTEND_AST_AST_EXPR_H
#define INK_FRONTEND_AST_AST_EXPR_H

#include "ink/core/numeric/numeric_literal.h"
#include "ink/frontend/ast/ast_common.h"
#include "ink/frontend/ast/ast_quote.h"
#include "ink/frontend/tokenizer/token.h"

#include <cstdint>
#include <optional>
#include <span>
#include <string_view>
#include <type_traits>
#include <variant>

namespace ink::frontend::ast
{
    class FuncType;

    enum class ExprKind : std::uint8_t
    {
#define INK_AST_EXPR(Kind, ClassName) Kind,
#include "ink/frontend/ast/ast_expr.def"
#undef INK_AST_EXPR
    };

    std::string_view exprKindName(ExprKind Kind) noexcept;

    class Expr
    {
        public:
            constexpr ExprKind getKind() const noexcept
            {
                return Kind;
            }

            constexpr core::SourceRange getSourceRange() const noexcept
            {
                return Span;
            }

            static constexpr bool classof(const Expr* Node) noexcept
            {
                return Node != nullptr;
            }

        protected:
            constexpr Expr(ExprKind Kind, core::SourceRange Span) noexcept
                : Kind(Kind),
                  Span(Span)
            {
            }

            ~Expr() = default;

        private:
            const ExprKind Kind;
            core::SourceRange Span;
    };

#define INK_AST_EXPR(Kind, ClassName)                                                     \
    class ClassName;                                                                      \
    template <>                                                                           \
    struct detail::NodeKind<ClassName> : std::integral_constant<ExprKind, ExprKind::Kind> \
    {                                                                                     \
    };
#include "ink/frontend/ast/ast_expr.def"
#undef INK_AST_EXPR

    class IntegerLiteralExpr final : public detail::TypedNode<Expr, IntegerLiteralExpr>
    {
        public:
            constexpr IntegerLiteralExpr(std::string_view RawText, core::NumericBase Base, core::SourceRange Span) noexcept
                : TypedNode(Span),
                  RawText(RawText),
                  Base(Base)
            {
            }

            std::string_view RawText;
            core::NumericBase Base = core::NumericBase::Decimal;
    };

    class FloatLiteralExpr final : public detail::TypedNode<Expr, FloatLiteralExpr>
    {
        public:
            constexpr FloatLiteralExpr(std::string_view RawText, core::SourceRange Span) noexcept
                : TypedNode(Span),
                  RawText(RawText)
            {
            }

            std::string_view RawText;
    };

    class CharLiteralExpr final : public detail::TypedNode<Expr, CharLiteralExpr>
    {
        public:
            constexpr CharLiteralExpr(char32_t Value, bool Raw, core::SourceRange Span) noexcept
                : TypedNode(Span),
                  Value(Value),
                  Raw(Raw)
            {
            }

            char32_t Value = 0;
            bool Raw = false;
    };

    class StringLiteralExpr final : public detail::TypedNode<Expr, StringLiteralExpr>
    {
        public:
            constexpr StringLiteralExpr(std::string_view Decoded, tokenizer::StringMode Mode, core::SourceRange Span) noexcept
                : TypedNode(Span),
                  Decoded(Decoded),
                  Mode(Mode)
            {
            }

            std::string_view Decoded;
            tokenizer::StringMode Mode = tokenizer::StringMode::EscapedSingleLine;
    };

    class BoolLiteralExpr final : public detail::TypedNode<Expr, BoolLiteralExpr>
    {
        public:
            constexpr BoolLiteralExpr(bool Value, core::SourceRange Span) noexcept
                : TypedNode(Span),
                  Value(Value)
            {
            }

            bool Value = false;
    };

    class NullptrLiteralExpr final : public detail::TypedNode<Expr, NullptrLiteralExpr>
    {
        public:
            constexpr explicit NullptrLiteralExpr(core::SourceRange Span) noexcept
                : TypedNode(Span)
            {
            }
    };

    class IdentifierExpr final : public detail::TypedNode<Expr, IdentifierExpr>
    {
        public:
            constexpr IdentifierExpr(core::Name Name, core::SourceRange Span) noexcept
                : TypedNode(Span),
                  Name(Name)
            {
            }

            core::Name Name = core::NAME_None;
    };

    class DynamicIdentExpr final : public detail::TypedNode<Expr, DynamicIdentExpr>
    {
        public:
            constexpr DynamicIdentExpr(const Expr* NameExpr, core::SourceRange Span, std::uint32_t DollarTokenOrdinal = tokenizer::Token::InvalidPrePruneOrdinal, QuoteSubstitution Substitution = {}) noexcept
                : TypedNode(Span),
                  NameExpr(NameExpr),
                  DollarTokenOrdinal(DollarTokenOrdinal),
                  Substitution(Substitution)
            {
            }

            const Expr* NameExpr = nullptr;
            std::uint32_t DollarTokenOrdinal = tokenizer::Token::InvalidPrePruneOrdinal;
            QuoteSubstitution Substitution;
    };

    class DiscardExpr final : public detail::TypedNode<Expr, DiscardExpr>
    {
        public:
            constexpr explicit DiscardExpr(core::SourceRange Span) noexcept
                : TypedNode(Span)
            {
            }
    };

    class SelfExpr final : public detail::TypedNode<Expr, SelfExpr>
    {
        public:
            constexpr explicit SelfExpr(core::SourceRange Span) noexcept
                : TypedNode(Span)
            {
            }
    };

    class SuperMemberExpr final : public detail::TypedNode<Expr, SuperMemberExpr>
    {
        public:
            constexpr SuperMemberExpr(DeclName Member, core::SourceRange Span) noexcept
                : TypedNode(Span),
                  Member(Member)
            {
            }

            DeclName Member;
    };

    class SuperCallExpr final : public detail::TypedNode<Expr, SuperCallExpr>
    {
        public:
            constexpr SuperCallExpr(std::span<const Argument> Args, core::SourceRange Span) noexcept
                : TypedNode(Span),
                  Args(Args)
            {
            }

            std::span<const Argument> Args;
    };

    class NewExpr final : public detail::TypedNode<Expr, NewExpr>
    {
        public:
            constexpr NewExpr(const Expr* Placement, const TypeNode* TargetType, std::span<const Argument> Args, core::SourceRange Span) noexcept
                : TypedNode(Span),
                  Placement(Placement),
                  TargetType(TargetType),
                  Args(Args)
            {
            }

            const Expr* Placement = nullptr;
            const TypeNode* TargetType = nullptr;
            std::span<const Argument> Args;
    };

    class ParenExpr final : public detail::TypedNode<Expr, ParenExpr>
    {
        public:
            constexpr ParenExpr(const Expr* Inner, core::SourceRange Span) noexcept
                : TypedNode(Span),
                  Inner(Inner)
            {
            }

            const Expr* Inner = nullptr;
    };

    class TupleExpr final : public detail::TypedNode<Expr, TupleExpr>
    {
        public:
            constexpr TupleExpr(std::span<const TupleElement> Elements, core::SourceRange Span) noexcept
                : TypedNode(Span),
                  Elements(Elements)
            {
            }

            std::span<const TupleElement> Elements;
    };

    class ArrayLiteralExpr final : public detail::TypedNode<Expr, ArrayLiteralExpr>
    {
        public:
            constexpr ArrayLiteralExpr(std::span<const ArrayElement> Elements, core::SourceRange Span) noexcept
                : TypedNode(Span),
                  Elements(Elements)
            {
            }

            std::span<const ArrayElement> Elements;
    };

    class ArrayRepeatExpr final : public detail::TypedNode<Expr, ArrayRepeatExpr>
    {
        public:
            constexpr ArrayRepeatExpr(const Expr* Value, const Expr* Count, core::SourceRange Span) noexcept
                : TypedNode(Span),
                  Value(Value),
                  Count(Count)
            {
            }

            const Expr* Value = nullptr;
            const Expr* Count = nullptr;
    };

    struct SpreadItem
    {
            const Expr* Value = nullptr;
            std::uint32_t EllipsisTokenOrdinal = tokenizer::Token::InvalidPrePruneOrdinal;
            core::SourceRange Span;
    };

    struct MapKeyValue
    {
            const Expr* Key = nullptr;
            const Expr* Value = nullptr;
    };

    struct MapEntry
    {
            std::variant<MapKeyValue, SpreadItem> Entry;
            core::SourceRange Span;

            constexpr bool isSpread() const noexcept
            {
                return std::holds_alternative<SpreadItem>(Entry);
            }

            constexpr const MapKeyValue* keyValue() const noexcept
            {
                return std::get_if<MapKeyValue>(&Entry);
            }

            constexpr const SpreadItem* spread() const noexcept
            {
                return std::get_if<SpreadItem>(&Entry);
            }

            static constexpr MapEntry makeKeyValue(const Expr* Key, const Expr* Value, core::SourceRange Location) noexcept
            {
                return {MapKeyValue{Key, Value}, Location};
            }

            static constexpr MapEntry makeSpread(SpreadItem Spread) noexcept
            {
                return {Spread, Spread.Span};
            }
    };

    class MapLiteralExpr final : public detail::TypedNode<Expr, MapLiteralExpr>
    {
        public:
            constexpr MapLiteralExpr(std::span<const MapEntry> Entries, core::SourceRange Span) noexcept
                : TypedNode(Span),
                  Entries(Entries)
            {
            }

            std::span<const MapEntry> Entries;
    };

    // Pure spread list [m1..., m2...]: array vs map merge is resolved during semantic analysis.
    class UnresolvedSpreadCollectionExpr final : public detail::TypedNode<Expr, UnresolvedSpreadCollectionExpr>
    {
        public:
            constexpr UnresolvedSpreadCollectionExpr(std::span<const SpreadItem> Spreads, core::SourceRange Span) noexcept
                : TypedNode(Span),
                  Spreads(Spreads)
            {
            }

            std::span<const SpreadItem> Spreads;
    };

    class UnaryExpr final : public detail::TypedNode<Expr, UnaryExpr>
    {
        public:
            constexpr UnaryExpr(UnaryOpKind Op, core::SourceRange OpSpan, const Expr* Operand, core::SourceRange Span) noexcept
                : TypedNode(Span),
                  Op(Op),
                  OpSpan(OpSpan),
                  Operand(Operand)
            {
            }

            UnaryOpKind Op = UnaryOpKind::Plus;
            core::SourceRange OpSpan;
            const Expr* Operand = nullptr;
    };

    class AwaitExpr final : public detail::TypedNode<Expr, AwaitExpr>
    {
        public:
            constexpr AwaitExpr(const Expr* Operand, TokenOrigin Keyword, core::SourceRange Span) noexcept
                : TypedNode(Span),
                  Operand(Operand),
                  Keyword(Keyword)
            {
            }

            const Expr* Operand = nullptr;
            TokenOrigin Keyword;
    };

    class BinaryExpr final : public detail::TypedNode<Expr, BinaryExpr>
    {
        public:
            constexpr BinaryExpr(BinaryOpKind Op, core::SourceRange OpSpan, const Expr* Left, const Expr* Right, core::SourceRange Span) noexcept
                : TypedNode(Span),
                  Op(Op),
                  OpSpan(OpSpan),
                  Left(Left),
                  Right(Right)
            {
            }

            BinaryOpKind Op = BinaryOpKind::Add;
            core::SourceRange OpSpan;
            const Expr* Left = nullptr;
            const Expr* Right = nullptr;
    };

    class RangeExpr final : public detail::TypedNode<Expr, RangeExpr>
    {
        public:
            constexpr RangeExpr(const Expr* Start, const Expr* End, bool Inclusive, core::SourceRange OpSpan, core::SourceRange Span) noexcept
                : TypedNode(Span),
                  Inclusive(Inclusive),
                  Start(Start),
                  End(End),
                  OpSpan(OpSpan)
            {
            }

            bool Inclusive = false;
            const Expr* Start = nullptr;
            const Expr* End = nullptr;
            core::SourceRange OpSpan;
    };

    class TypeTestExpr final : public detail::TypedNode<Expr, TypeTestExpr>
    {
        public:
            constexpr TypeTestExpr(const Expr* Value, const TypeNode* TargetType, bool Negated, core::SourceRange OpSpan, core::SourceRange Span) noexcept
                : TypedNode(Span),
                  Negated(Negated),
                  Value(Value),
                  TargetType(TargetType),
                  OpSpan(OpSpan)
            {
            }

            bool Negated = false;
            const Expr* Value = nullptr;
            const TypeNode* TargetType = nullptr;
            core::SourceRange OpSpan;
    };

    class CallExpr final : public detail::TypedNode<Expr, CallExpr>
    {
        public:
            constexpr CallExpr(const Expr* Callee, std::span<const Argument> Args, bool IsOptional, core::SourceRange Span) noexcept
                : TypedNode(Span),
                  IsOptional(IsOptional),
                  Callee(Callee),
                  Args(Args)
            {
            }

            bool IsOptional = false;
            const Expr* Callee = nullptr;
            std::span<const Argument> Args;
    };

    class SubscriptOrGenericExpr final : public detail::TypedNode<Expr, SubscriptOrGenericExpr>
    {
        public:
            constexpr SubscriptOrGenericExpr(const Expr* Target, std::span<const GenericArg> Args, bool IsOptional, core::SourceRange Span) noexcept
                : TypedNode(Span),
                  IsOptional(IsOptional),
                  Target(Target),
                  Args(Args)
            {
            }

            bool IsOptional = false;
            const Expr* Target = nullptr;
            std::span<const GenericArg> Args;
    };

    class PackIndexExpr final : public detail::TypedNode<Expr, PackIndexExpr>
    {
        public:
            constexpr PackIndexExpr(const Expr* Target, const Expr* Index, core::SourceRange Span) noexcept
                : TypedNode(Span),
                  Target(Target),
                  Index(Index)
            {
            }

            const Expr* Target = nullptr;
            const Expr* Index = nullptr;
    };

    class MemberAccessExpr final : public detail::TypedNode<Expr, MemberAccessExpr>
    {
        public:
            constexpr MemberAccessExpr(const Expr* Base, DeclName Member, MemberAccessKind AccessKind, core::SourceRange OpSpan, core::SourceRange Span) noexcept
                : TypedNode(Span),
                  AccessKind(AccessKind),
                  Base(Base),
                  Member(Member),
                  OpSpan(OpSpan)
            {
            }

            MemberAccessKind AccessKind = MemberAccessKind::Dot;
            const Expr* Base = nullptr;
            DeclName Member;
            core::SourceRange OpSpan;
    };

    struct IfExprElifBranch
    {
            const Expr* Condition = nullptr;
            const Expr* ThenExpr = nullptr;
            core::SourceRange Span;
    };

    class IfExpr final : public detail::TypedNode<Expr, IfExpr>
    {
        public:
            constexpr IfExpr(bool IsComptime, const Expr* Condition, const Expr* ThenExpr, std::span<const IfExprElifBranch> ElifBranches, const Expr* ElseExpr, core::SourceRange Span) noexcept
                : TypedNode(Span),
                  IsComptime(IsComptime),
                  Condition(Condition),
                  ThenExpr(ThenExpr),
                  ElifBranches(ElifBranches),
                  ElseExpr(ElseExpr)
            {
            }

            bool IsComptime = false;
            const Expr* Condition = nullptr;
            const Expr* ThenExpr = nullptr;
            std::span<const IfExprElifBranch> ElifBranches;
            const Expr* ElseExpr = nullptr;
    };

    class FuncTypeExpr final : public detail::TypedNode<Expr, FuncTypeExpr>
    {
        public:
            constexpr FuncTypeExpr(const FuncType* Type, core::SourceRange Span) noexcept
                : TypedNode(Span),
                  Type(Type)
            {
            }

            const FuncType* Type = nullptr;
    };

    class LambdaExpr final : public detail::TypedNode<Expr, LambdaExpr>
    {
        public:
            using BodyType = std::variant<const BlockStmt*, const Expr*>;

            constexpr LambdaExpr(std::span<const Attribute> Attributes, bool IsComptime, bool IsAsync, core::SourceRange AsyncSpan, std::optional<std::span<const CaptureItem>> Captures, std::span<const LambdaParam> Params, const TypeNode* ReturnType, BodyType Body, TokenOrigin Introducer, core::SourceRange Span) noexcept
                : TypedNode(Span),
                  IsComptime(IsComptime),
                  IsAsync(IsAsync),
                  Attributes(Attributes),
                  AsyncSpan(AsyncSpan),
                  Captures(Captures),
                  Params(Params),
                  ReturnType(ReturnType),
                  Body(Body),
                  Introducer(Introducer)
            {
            }

            constexpr const BlockStmt* blockBody() const noexcept
            {
                auto* const* Ptr = std::get_if<const BlockStmt*>(&Body);
                return Ptr != nullptr ? *Ptr : nullptr;
            }

            constexpr const Expr* exprBody() const noexcept
            {
                auto* const* Ptr = std::get_if<const Expr*>(&Body);
                return Ptr != nullptr ? *Ptr : nullptr;
            }

            bool IsComptime = false;
            bool IsAsync = false;
            std::span<const Attribute> Attributes;
            core::SourceRange AsyncSpan;
            std::optional<std::span<const CaptureItem>> Captures;
            std::span<const LambdaParam> Params;
            const TypeNode* ReturnType = nullptr;
            BodyType Body;
            TokenOrigin Introducer;
    };

    class ComptimeExpr final : public detail::TypedNode<Expr, ComptimeExpr>
    {
        public:
            constexpr ComptimeExpr(const Expr* Inner, core::SourceRange Span) noexcept
                : TypedNode(Span),
                  Inner(Inner)
            {
            }

            const Expr* Inner = nullptr;
    };

    class ForwardExpr final : public detail::TypedNode<Expr, ForwardExpr>
    {
        public:
            constexpr ForwardExpr(const Expr* Inner, core::SourceRange Span) noexcept
                : TypedNode(Span),
                  Inner(Inner)
            {
            }

            const Expr* Inner = nullptr;
    };

    class SpliceExpr final : public detail::TypedNode<Expr, SpliceExpr>
    {
        public:
            constexpr SpliceExpr(const Expr* Inner, core::SourceRange Span, std::uint32_t DollarTokenOrdinal = tokenizer::Token::InvalidPrePruneOrdinal, QuoteSubstitution Substitution = {}) noexcept
                : TypedNode(Span),
                  Inner(Inner),
                  DollarTokenOrdinal(DollarTokenOrdinal),
                  Substitution(Substitution)
            {
            }

            const Expr* Inner = nullptr;
            std::uint32_t DollarTokenOrdinal = tokenizer::Token::InvalidPrePruneOrdinal;
            QuoteSubstitution Substitution;
    };

    class QuoteExpr final : public detail::TypedNode<Expr, QuoteExpr>
    {
        public:
            constexpr QuoteExpr(const Expr* KindExpr, std::span<const QuoteToken> Tokens, core::SourceRange Span) noexcept
                : TypedNode(Span),
                  KindExpr(KindExpr),
                  Tokens(Tokens)
            {
            }

            const Expr* KindExpr = nullptr;
            std::span<const QuoteToken> Tokens;
    };

    class ErrorExpr final : public detail::TypedNode<Expr, ErrorExpr>
    {
        public:
            constexpr explicit ErrorExpr(core::SourceRange Span) noexcept
                : TypedNode(Span)
            {
            }
    };

#define INK_AST_EXPR(Kind, ClassName) static_assert(std::is_trivially_destructible_v<ClassName>);
#include "ink/frontend/ast/ast_expr.def"
#undef INK_AST_EXPR
    static_assert(sizeof(void*) != 8U || sizeof(CallExpr) <= 40U);
    static_assert(sizeof(void*) != 8U || sizeof(SubscriptOrGenericExpr) <= 40U);
    static_assert(sizeof(void*) != 8U || sizeof(RangeExpr) <= 40U);
    static_assert(sizeof(void*) != 8U || sizeof(TypeTestExpr) <= 40U);
    static_assert(sizeof(void*) != 8U || sizeof(MemberAccessExpr) <= 56U);
    static_assert(sizeof(void*) != 8U || sizeof(LambdaExpr) <= 128U);
} // namespace ink::frontend::ast

#endif
