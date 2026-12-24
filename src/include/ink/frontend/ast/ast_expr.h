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

    class IntegerLiteralExpr final : public Expr
    {
        public:
            constexpr IntegerLiteralExpr(std::string_view RawText, core::NumericBase Base, core::SourceRange Span) noexcept
                : Expr(ExprKind::IntegerLiteral, Span),
                  RawText(RawText),
                  Base(Base)
            {
            }

            static constexpr bool classof(const Expr* Node) noexcept
            {
                return Node != nullptr && Node->getKind() == ExprKind::IntegerLiteral;
            }

            std::string_view RawText;
            core::NumericBase Base = core::NumericBase::Decimal;
    };

    class FloatLiteralExpr final : public Expr
    {
        public:
            constexpr FloatLiteralExpr(std::string_view RawText, core::SourceRange Span) noexcept
                : Expr(ExprKind::FloatLiteral, Span),
                  RawText(RawText)
            {
            }

            static constexpr bool classof(const Expr* Node) noexcept
            {
                return Node != nullptr && Node->getKind() == ExprKind::FloatLiteral;
            }

            std::string_view RawText;
    };

    class CharLiteralExpr final : public Expr
    {
        public:
            constexpr CharLiteralExpr(char32_t Value, bool Raw, core::SourceRange Span) noexcept
                : Expr(ExprKind::CharLiteral, Span),
                  Value(Value),
                  Raw(Raw)
            {
            }

            static constexpr bool classof(const Expr* Node) noexcept
            {
                return Node != nullptr && Node->getKind() == ExprKind::CharLiteral;
            }

            char32_t Value = 0;
            bool Raw = false;
    };

    class StringLiteralExpr final : public Expr
    {
        public:
            constexpr StringLiteralExpr(std::string_view Decoded, tokenizer::StringMode Mode, core::SourceRange Span) noexcept
                : Expr(ExprKind::StringLiteral, Span),
                  Decoded(Decoded),
                  Mode(Mode)
            {
            }

            static constexpr bool classof(const Expr* Node) noexcept
            {
                return Node != nullptr && Node->getKind() == ExprKind::StringLiteral;
            }

            std::string_view Decoded;
            tokenizer::StringMode Mode = tokenizer::StringMode::EscapedSingleLine;
    };

    class BoolLiteralExpr final : public Expr
    {
        public:
            constexpr BoolLiteralExpr(bool Value, core::SourceRange Span) noexcept
                : Expr(ExprKind::BoolLiteral, Span),
                  Value(Value)
            {
            }

            static constexpr bool classof(const Expr* Node) noexcept
            {
                return Node != nullptr && Node->getKind() == ExprKind::BoolLiteral;
            }

            bool Value = false;
    };

    class NullptrLiteralExpr final : public Expr
    {
        public:
            constexpr explicit NullptrLiteralExpr(core::SourceRange Span) noexcept
                : Expr(ExprKind::NullptrLiteral, Span)
            {
            }

            static constexpr bool classof(const Expr* Node) noexcept
            {
                return Node != nullptr && Node->getKind() == ExprKind::NullptrLiteral;
            }
    };

    class IdentifierExpr final : public Expr
    {
        public:
            constexpr IdentifierExpr(core::Name Name, core::SourceRange Span) noexcept
                : Expr(ExprKind::Identifier, Span),
                  Name(Name)
            {
            }

            static constexpr bool classof(const Expr* Node) noexcept
            {
                return Node != nullptr && Node->getKind() == ExprKind::Identifier;
            }

            core::Name Name = core::NAME_None;
    };

    class DynamicIdentExpr final : public Expr
    {
        public:
            constexpr DynamicIdentExpr(const Expr* NameExpr, core::SourceRange Span, std::uint32_t DollarTokenOrdinal = tokenizer::Token::InvalidPrePruneOrdinal, QuoteSubstitution Substitution = {}) noexcept
                : Expr(ExprKind::DynamicIdent, Span),
                  NameExpr(NameExpr),
                  DollarTokenOrdinal(DollarTokenOrdinal),
                  Substitution(Substitution)
            {
            }

            static constexpr bool classof(const Expr* Node) noexcept
            {
                return Node != nullptr && Node->getKind() == ExprKind::DynamicIdent;
            }

            const Expr* NameExpr = nullptr;
            std::uint32_t DollarTokenOrdinal = tokenizer::Token::InvalidPrePruneOrdinal;
            QuoteSubstitution Substitution;
    };

    class DiscardExpr final : public Expr
    {
        public:
            constexpr explicit DiscardExpr(core::SourceRange Span) noexcept
                : Expr(ExprKind::Discard, Span)
            {
            }

            static constexpr bool classof(const Expr* Node) noexcept
            {
                return Node != nullptr && Node->getKind() == ExprKind::Discard;
            }
    };

    class SelfExpr final : public Expr
    {
        public:
            constexpr explicit SelfExpr(core::SourceRange Span) noexcept
                : Expr(ExprKind::Self, Span)
            {
            }

            static constexpr bool classof(const Expr* Node) noexcept
            {
                return Node != nullptr && Node->getKind() == ExprKind::Self;
            }
    };

    class SuperMemberExpr final : public Expr
    {
        public:
            constexpr SuperMemberExpr(DeclName Member, core::SourceRange Span) noexcept
                : Expr(ExprKind::SuperMember, Span),
                  Member(Member)
            {
            }

            static constexpr bool classof(const Expr* Node) noexcept
            {
                return Node != nullptr && Node->getKind() == ExprKind::SuperMember;
            }

            DeclName Member;
    };

    class SuperCallExpr final : public Expr
    {
        public:
            constexpr SuperCallExpr(std::span<const Argument> Args, core::SourceRange Span) noexcept
                : Expr(ExprKind::SuperCall, Span),
                  Args(Args)
            {
            }

            static constexpr bool classof(const Expr* Node) noexcept
            {
                return Node != nullptr && Node->getKind() == ExprKind::SuperCall;
            }

            std::span<const Argument> Args;
    };

    class NewExpr final : public Expr
    {
        public:
            constexpr NewExpr(const Expr* Placement, const TypeNode* TargetType, std::span<const Argument> Args, core::SourceRange Span) noexcept
                : Expr(ExprKind::New, Span),
                  Placement(Placement),
                  TargetType(TargetType),
                  Args(Args)
            {
            }

            static constexpr bool classof(const Expr* Node) noexcept
            {
                return Node != nullptr && Node->getKind() == ExprKind::New;
            }

            const Expr* Placement = nullptr;
            const TypeNode* TargetType = nullptr;
            std::span<const Argument> Args;
    };

    class ParenExpr final : public Expr
    {
        public:
            constexpr ParenExpr(const Expr* Inner, core::SourceRange Span) noexcept
                : Expr(ExprKind::Paren, Span),
                  Inner(Inner)
            {
            }

            static constexpr bool classof(const Expr* Node) noexcept
            {
                return Node != nullptr && Node->getKind() == ExprKind::Paren;
            }

            const Expr* Inner = nullptr;
    };

    class TupleExpr final : public Expr
    {
        public:
            constexpr TupleExpr(std::span<const TupleElement> Elements, core::SourceRange Span) noexcept
                : Expr(ExprKind::Tuple, Span),
                  Elements(Elements)
            {
            }

            static constexpr bool classof(const Expr* Node) noexcept
            {
                return Node != nullptr && Node->getKind() == ExprKind::Tuple;
            }

            std::span<const TupleElement> Elements;
    };

    class ArrayLiteralExpr final : public Expr
    {
        public:
            constexpr ArrayLiteralExpr(std::span<const ArrayElement> Elements, core::SourceRange Span) noexcept
                : Expr(ExprKind::ArrayLiteral, Span),
                  Elements(Elements)
            {
            }

            static constexpr bool classof(const Expr* Node) noexcept
            {
                return Node != nullptr && Node->getKind() == ExprKind::ArrayLiteral;
            }

            std::span<const ArrayElement> Elements;
    };

    class ArrayRepeatExpr final : public Expr
    {
        public:
            constexpr ArrayRepeatExpr(const Expr* Value, const Expr* Count, core::SourceRange Span) noexcept
                : Expr(ExprKind::ArrayRepeat, Span),
                  Value(Value),
                  Count(Count)
            {
            }

            static constexpr bool classof(const Expr* Node) noexcept
            {
                return Node != nullptr && Node->getKind() == ExprKind::ArrayRepeat;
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

    class MapLiteralExpr final : public Expr
    {
        public:
            constexpr MapLiteralExpr(std::span<const MapEntry> Entries, core::SourceRange Span) noexcept
                : Expr(ExprKind::MapLiteral, Span),
                  Entries(Entries)
            {
            }

            static constexpr bool classof(const Expr* Node) noexcept
            {
                return Node != nullptr && Node->getKind() == ExprKind::MapLiteral;
            }

            std::span<const MapEntry> Entries;
    };

    // Pure spread list [m1..., m2...]: array vs map merge is resolved during semantic analysis.
    class UnresolvedSpreadCollectionExpr final : public Expr
    {
        public:
            constexpr UnresolvedSpreadCollectionExpr(std::span<const SpreadItem> Spreads, core::SourceRange Span) noexcept
                : Expr(ExprKind::UnresolvedSpreadCollection, Span),
                  Spreads(Spreads)
            {
            }

            static constexpr bool classof(const Expr* Node) noexcept
            {
                return Node != nullptr && Node->getKind() == ExprKind::UnresolvedSpreadCollection;
            }

            std::span<const SpreadItem> Spreads;
    };

    class UnaryExpr final : public Expr
    {
        public:
            constexpr UnaryExpr(UnaryOpKind Op, core::SourceRange OpSpan, const Expr* Operand, core::SourceRange Span) noexcept
                : Expr(ExprKind::Unary, Span),
                  Op(Op),
                  OpSpan(OpSpan),
                  Operand(Operand)
            {
            }

            static constexpr bool classof(const Expr* Node) noexcept
            {
                return Node != nullptr && Node->getKind() == ExprKind::Unary;
            }

            UnaryOpKind Op = UnaryOpKind::Plus;
            core::SourceRange OpSpan;
            const Expr* Operand = nullptr;
    };

    class AwaitExpr final : public Expr
    {
        public:
            constexpr AwaitExpr(const Expr* Operand, TokenOrigin Keyword, core::SourceRange Span) noexcept
                : Expr(ExprKind::Await, Span),
                  Operand(Operand),
                  Keyword(Keyword)
            {
            }

            static constexpr bool classof(const Expr* Node) noexcept
            {
                return Node != nullptr && Node->getKind() == ExprKind::Await;
            }

            const Expr* Operand = nullptr;
            TokenOrigin Keyword;
    };

    class BinaryExpr final : public Expr
    {
        public:
            constexpr BinaryExpr(BinaryOpKind Op, core::SourceRange OpSpan, const Expr* Left, const Expr* Right, core::SourceRange Span) noexcept
                : Expr(ExprKind::Binary, Span),
                  Op(Op),
                  OpSpan(OpSpan),
                  Left(Left),
                  Right(Right)
            {
            }

            static constexpr bool classof(const Expr* Node) noexcept
            {
                return Node != nullptr && Node->getKind() == ExprKind::Binary;
            }

            BinaryOpKind Op = BinaryOpKind::Add;
            core::SourceRange OpSpan;
            const Expr* Left = nullptr;
            const Expr* Right = nullptr;
    };

    class RangeExpr final : public Expr
    {
        public:
            constexpr RangeExpr(const Expr* Start, const Expr* End, bool Inclusive, core::SourceRange OpSpan, core::SourceRange Span) noexcept
                : Expr(ExprKind::Range, Span),
                  Inclusive(Inclusive),
                  Start(Start),
                  End(End),
                  OpSpan(OpSpan)
            {
            }

            static constexpr bool classof(const Expr* Node) noexcept
            {
                return Node != nullptr && Node->getKind() == ExprKind::Range;
            }

            bool Inclusive = false;
            const Expr* Start = nullptr;
            const Expr* End = nullptr;
            core::SourceRange OpSpan;
    };

    class TypeTestExpr final : public Expr
    {
        public:
            constexpr TypeTestExpr(const Expr* Value, const TypeNode* TargetType, bool Negated, core::SourceRange OpSpan, core::SourceRange Span) noexcept
                : Expr(ExprKind::TypeTest, Span),
                  Negated(Negated),
                  Value(Value),
                  TargetType(TargetType),
                  OpSpan(OpSpan)
            {
            }

            static constexpr bool classof(const Expr* Node) noexcept
            {
                return Node != nullptr && Node->getKind() == ExprKind::TypeTest;
            }

            bool Negated = false;
            const Expr* Value = nullptr;
            const TypeNode* TargetType = nullptr;
            core::SourceRange OpSpan;
    };

    class CallExpr final : public Expr
    {
        public:
            constexpr CallExpr(const Expr* Callee, std::span<const Argument> Args, bool IsOptional, core::SourceRange Span) noexcept
                : Expr(ExprKind::Call, Span),
                  IsOptional(IsOptional),
                  Callee(Callee),
                  Args(Args)
            {
            }

            static constexpr bool classof(const Expr* Node) noexcept
            {
                return Node != nullptr && Node->getKind() == ExprKind::Call;
            }

            bool IsOptional = false;
            const Expr* Callee = nullptr;
            std::span<const Argument> Args;
    };

    class SubscriptOrGenericExpr final : public Expr
    {
        public:
            constexpr SubscriptOrGenericExpr(const Expr* Target, std::span<const GenericArg> Args, bool IsOptional, core::SourceRange Span) noexcept
                : Expr(ExprKind::SubscriptOrGeneric, Span),
                  IsOptional(IsOptional),
                  Target(Target),
                  Args(Args)
            {
            }

            static constexpr bool classof(const Expr* Node) noexcept
            {
                return Node != nullptr && Node->getKind() == ExprKind::SubscriptOrGeneric;
            }

            bool IsOptional = false;
            const Expr* Target = nullptr;
            std::span<const GenericArg> Args;
    };

    class PackIndexExpr final : public Expr
    {
        public:
            constexpr PackIndexExpr(const Expr* Target, const Expr* Index, core::SourceRange Span) noexcept
                : Expr(ExprKind::PackIndex, Span),
                  Target(Target),
                  Index(Index)
            {
            }

            static constexpr bool classof(const Expr* Node) noexcept
            {
                return Node != nullptr && Node->getKind() == ExprKind::PackIndex;
            }

            const Expr* Target = nullptr;
            const Expr* Index = nullptr;
    };

    class MemberAccessExpr final : public Expr
    {
        public:
            constexpr MemberAccessExpr(const Expr* Base, DeclName Member, MemberAccessKind AccessKind, core::SourceRange OpSpan, core::SourceRange Span) noexcept
                : Expr(ExprKind::MemberAccess, Span),
                  AccessKind(AccessKind),
                  Base(Base),
                  Member(Member),
                  OpSpan(OpSpan)
            {
            }

            static constexpr bool classof(const Expr* Node) noexcept
            {
                return Node != nullptr && Node->getKind() == ExprKind::MemberAccess;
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

    class IfExpr final : public Expr
    {
        public:
            constexpr IfExpr(bool IsComptime, const Expr* Condition, const Expr* ThenExpr, std::span<const IfExprElifBranch> ElifBranches, const Expr* ElseExpr, core::SourceRange Span) noexcept
                : Expr(ExprKind::If, Span),
                  IsComptime(IsComptime),
                  Condition(Condition),
                  ThenExpr(ThenExpr),
                  ElifBranches(ElifBranches),
                  ElseExpr(ElseExpr)
            {
            }

            static constexpr bool classof(const Expr* Node) noexcept
            {
                return Node != nullptr && Node->getKind() == ExprKind::If;
            }

            bool IsComptime = false;
            const Expr* Condition = nullptr;
            const Expr* ThenExpr = nullptr;
            std::span<const IfExprElifBranch> ElifBranches;
            const Expr* ElseExpr = nullptr;
    };

    class FuncTypeExpr final : public Expr
    {
        public:
            constexpr FuncTypeExpr(const FuncType* Type, core::SourceRange Span) noexcept
                : Expr(ExprKind::FuncType, Span),
                  Type(Type)
            {
            }

            static constexpr bool classof(const Expr* Node) noexcept
            {
                return Node != nullptr && Node->getKind() == ExprKind::FuncType;
            }

            const FuncType* Type = nullptr;
    };

    class LambdaExpr final : public Expr
    {
        public:
            using BodyType = std::variant<const BlockStmt*, const Expr*>;

            constexpr LambdaExpr(std::span<const Attribute> Attributes, bool IsComptime, bool IsAsync, core::SourceRange AsyncSpan, std::optional<std::span<const CaptureItem>> Captures, std::span<const LambdaParam> Params, const TypeNode* ReturnType, BodyType Body, TokenOrigin Introducer, core::SourceRange Span) noexcept
                : Expr(ExprKind::Lambda, Span),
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

            static constexpr bool classof(const Expr* Node) noexcept
            {
                return Node != nullptr && Node->getKind() == ExprKind::Lambda;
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

    class ComptimeExpr final : public Expr
    {
        public:
            constexpr ComptimeExpr(const Expr* Inner, core::SourceRange Span) noexcept
                : Expr(ExprKind::Comptime, Span),
                  Inner(Inner)
            {
            }

            static constexpr bool classof(const Expr* Node) noexcept
            {
                return Node != nullptr && Node->getKind() == ExprKind::Comptime;
            }

            const Expr* Inner = nullptr;
    };

    class ForwardExpr final : public Expr
    {
        public:
            constexpr ForwardExpr(const Expr* Inner, core::SourceRange Span) noexcept
                : Expr(ExprKind::Forward, Span),
                  Inner(Inner)
            {
            }

            static constexpr bool classof(const Expr* Node) noexcept
            {
                return Node != nullptr && Node->getKind() == ExprKind::Forward;
            }

            const Expr* Inner = nullptr;
    };

    class SpliceExpr final : public Expr
    {
        public:
            constexpr SpliceExpr(const Expr* Inner, core::SourceRange Span, std::uint32_t DollarTokenOrdinal = tokenizer::Token::InvalidPrePruneOrdinal, QuoteSubstitution Substitution = {}) noexcept
                : Expr(ExprKind::Splice, Span),
                  Inner(Inner),
                  DollarTokenOrdinal(DollarTokenOrdinal),
                  Substitution(Substitution)
            {
            }

            static constexpr bool classof(const Expr* Node) noexcept
            {
                return Node != nullptr && Node->getKind() == ExprKind::Splice;
            }

            const Expr* Inner = nullptr;
            std::uint32_t DollarTokenOrdinal = tokenizer::Token::InvalidPrePruneOrdinal;
            QuoteSubstitution Substitution;
    };

    class QuoteExpr final : public Expr
    {
        public:
            constexpr QuoteExpr(const Expr* KindExpr, std::span<const QuoteToken> Tokens, core::SourceRange Span) noexcept
                : Expr(ExprKind::Quote, Span),
                  KindExpr(KindExpr),
                  Tokens(Tokens)
            {
            }

            static constexpr bool classof(const Expr* Node) noexcept
            {
                return Node != nullptr && Node->getKind() == ExprKind::Quote;
            }

            const Expr* KindExpr = nullptr;
            std::span<const QuoteToken> Tokens;
    };

    class ErrorExpr final : public Expr
    {
        public:
            constexpr explicit ErrorExpr(core::SourceRange Span) noexcept
                : Expr(ExprKind::Error, Span)
            {
            }

            static constexpr bool classof(const Expr* Node) noexcept
            {
                return Node != nullptr && Node->getKind() == ExprKind::Error;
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
