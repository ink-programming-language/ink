#ifndef INK_FRONTEND_AST_AST_EXPR_H
#define INK_FRONTEND_AST_AST_EXPR_H

#include "ink/core/config/numeric_literal.h"
#include "ink/frontend/ast/ast_common.h"
#include "ink/frontend/ast/ast_quote.h"
#include "ink/frontend/tokenizer/token.h"

#include <cstdint>
#include <limits>
#include <span>
#include <string_view>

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
            static constexpr std::uint32_t InvalidSubstitutionOwner = 0;
            static constexpr std::uint32_t InvalidSubstitutionIndex = std::numeric_limits<std::uint32_t>::max();

            constexpr DynamicIdentExpr(Expr* NameExpr, core::SourceRange Span, std::uint32_t KeywordTokenOrdinal = tokenizer::Token::InvalidPrePruneOrdinal, std::uint32_t SubstitutionOwner = InvalidSubstitutionOwner, std::uint32_t SubstitutionIndex = InvalidSubstitutionIndex) noexcept
                : Expr(ExprKind::DynamicIdent, Span),
                  NameExpr(NameExpr),
                  KeywordTokenOrdinal(KeywordTokenOrdinal),
                  SubstitutionOwner(SubstitutionOwner),
                  SubstitutionIndex(SubstitutionIndex)
            {
            }

            static constexpr bool classof(const Expr* Node) noexcept
            {
                return Node != nullptr && Node->getKind() == ExprKind::DynamicIdent;
            }

            constexpr bool isQuoteSubstitution() const noexcept
            {
                return SubstitutionOwner != InvalidSubstitutionOwner && SubstitutionIndex != InvalidSubstitutionIndex;
            }

            constexpr bool belongsToQuoteOwner(std::uint32_t Owner) const noexcept
            {
                return Owner != InvalidSubstitutionOwner && isQuoteSubstitution() && SubstitutionOwner == Owner;
            }

            Expr* NameExpr = nullptr;
            std::uint32_t KeywordTokenOrdinal = tokenizer::Token::InvalidPrePruneOrdinal;
            std::uint32_t SubstitutionOwner = InvalidSubstitutionOwner;
            std::uint32_t SubstitutionIndex = InvalidSubstitutionIndex;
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
            constexpr NewExpr(Expr* Placement, TypeNode* TargetType, std::span<const Argument> Args, core::SourceRange Span) noexcept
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

            Expr* Placement = nullptr;
            TypeNode* TargetType = nullptr;
            std::span<const Argument> Args;
    };

    class ParenExpr final : public Expr
    {
        public:
            constexpr ParenExpr(Expr* Inner, core::SourceRange Span) noexcept
                : Expr(ExprKind::Paren, Span),
                  Inner(Inner)
            {
            }

            static constexpr bool classof(const Expr* Node) noexcept
            {
                return Node != nullptr && Node->getKind() == ExprKind::Paren;
            }

            Expr* Inner = nullptr;
    };

    struct TupleElement
    {
            Expr* Value = nullptr;
            bool IsPackExpansion = false;
            std::uint32_t KeywordTokenOrdinal = tokenizer::Token::InvalidPrePruneOrdinal;
            core::SourceRange Span;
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

    struct ArrayElement
    {
            Expr* Value = nullptr;
            bool IsPackExpansion = false;
            std::uint32_t KeywordTokenOrdinal = tokenizer::Token::InvalidPrePruneOrdinal;
            core::SourceRange Span;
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
            constexpr ArrayRepeatExpr(Expr* Value, Expr* Count, core::SourceRange Span) noexcept
                : Expr(ExprKind::ArrayRepeat, Span),
                  Value(Value),
                  Count(Count)
            {
            }

            static constexpr bool classof(const Expr* Node) noexcept
            {
                return Node != nullptr && Node->getKind() == ExprKind::ArrayRepeat;
            }

            Expr* Value = nullptr;
            Expr* Count = nullptr;
    };

    struct MapEntry
    {
            bool IsSpread = false;
            Expr* KeyOrSpread = nullptr;
            Expr* Value = nullptr;
            std::uint32_t KeywordTokenOrdinal = tokenizer::Token::InvalidPrePruneOrdinal;
            core::SourceRange Span;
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

    struct SpreadItem
    {
            Expr* Value = nullptr;
            std::uint32_t KeywordTokenOrdinal = tokenizer::Token::InvalidPrePruneOrdinal;
            core::SourceRange Span;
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
            constexpr UnaryExpr(UnaryOpKind Op, core::SourceRange OpSpan, Expr* Operand, core::SourceRange Span) noexcept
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
            Expr* Operand = nullptr;
    };

    class AwaitExpr final : public Expr
    {
        public:
            constexpr AwaitExpr(Expr* Operand, core::SourceRange KeywordSpan, std::uint32_t KeywordTokenOrdinal, core::SourceRange Span) noexcept
                : Expr(ExprKind::Await, Span),
                  Operand(Operand),
                  KeywordSpan(KeywordSpan),
                  KeywordTokenOrdinal(KeywordTokenOrdinal)
            {
            }

            static constexpr bool classof(const Expr* Node) noexcept
            {
                return Node != nullptr && Node->getKind() == ExprKind::Await;
            }

            Expr* Operand = nullptr;
            core::SourceRange KeywordSpan;
            std::uint32_t KeywordTokenOrdinal = tokenizer::Token::InvalidPrePruneOrdinal;
    };

    class BinaryExpr final : public Expr
    {
        public:
            constexpr BinaryExpr(BinaryOpKind Op, core::SourceRange OpSpan, Expr* Left, Expr* Right, core::SourceRange Span) noexcept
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
            Expr* Left = nullptr;
            Expr* Right = nullptr;
    };

    class RangeExpr final : public Expr
    {
        public:
            constexpr RangeExpr(Expr* Start, Expr* End, bool Inclusive, core::SourceRange OpSpan, core::SourceRange Span) noexcept
                : Expr(ExprKind::Range, Span),
                  Start(Start),
                  End(End),
                  Inclusive(Inclusive),
                  OpSpan(OpSpan)
            {
            }

            static constexpr bool classof(const Expr* Node) noexcept
            {
                return Node != nullptr && Node->getKind() == ExprKind::Range;
            }

            Expr* Start = nullptr;
            Expr* End = nullptr;
            bool Inclusive = false;
            core::SourceRange OpSpan;
    };

    class TypeTestExpr final : public Expr
    {
        public:
            constexpr TypeTestExpr(Expr* Value, TypeNode* TargetType, bool Negated, core::SourceRange OpSpan, core::SourceRange Span) noexcept
                : Expr(ExprKind::TypeTest, Span),
                  Value(Value),
                  TargetType(TargetType),
                  Negated(Negated),
                  OpSpan(OpSpan)
            {
            }

            static constexpr bool classof(const Expr* Node) noexcept
            {
                return Node != nullptr && Node->getKind() == ExprKind::TypeTest;
            }

            Expr* Value = nullptr;
            TypeNode* TargetType = nullptr;
            bool Negated = false;
            core::SourceRange OpSpan;
    };

    class CallExpr final : public Expr
    {
        public:
            constexpr CallExpr(Expr* Callee, std::span<const Argument> Args, bool IsOptional, core::SourceRange Span) noexcept
                : Expr(ExprKind::Call, Span),
                  Callee(Callee),
                  Args(Args),
                  IsOptional(IsOptional)
            {
            }

            static constexpr bool classof(const Expr* Node) noexcept
            {
                return Node != nullptr && Node->getKind() == ExprKind::Call;
            }

            Expr* Callee = nullptr;
            std::span<const Argument> Args;
            bool IsOptional = false;
    };

    class SubscriptOrGenericExpr final : public Expr
    {
        public:
            constexpr SubscriptOrGenericExpr(Expr* Target, std::span<const GenericArg> Args, bool IsOptional, core::SourceRange Span) noexcept
                : Expr(ExprKind::SubscriptOrGeneric, Span),
                  Target(Target),
                  Args(Args),
                  IsOptional(IsOptional)
            {
            }

            static constexpr bool classof(const Expr* Node) noexcept
            {
                return Node != nullptr && Node->getKind() == ExprKind::SubscriptOrGeneric;
            }

            Expr* Target = nullptr;
            std::span<const GenericArg> Args;
            bool IsOptional = false;
    };

    class PackIndexExpr final : public Expr
    {
        public:
            constexpr PackIndexExpr(Expr* Target, Expr* Index, core::SourceRange Span) noexcept
                : Expr(ExprKind::PackIndex, Span),
                  Target(Target),
                  Index(Index)
            {
            }

            static constexpr bool classof(const Expr* Node) noexcept
            {
                return Node != nullptr && Node->getKind() == ExprKind::PackIndex;
            }

            Expr* Target = nullptr;
            Expr* Index = nullptr;
    };

    class MemberAccessExpr final : public Expr
    {
        public:
            constexpr MemberAccessExpr(Expr* Base, DeclName Member, MemberAccessKind AccessKind, core::SourceRange OperatorSpan, core::SourceRange Span) noexcept
                : Expr(ExprKind::MemberAccess, Span),
                  Base(Base),
                  Member(Member),
                  AccessKind(AccessKind),
                  OperatorSpan(OperatorSpan)
            {
            }

            static constexpr bool classof(const Expr* Node) noexcept
            {
                return Node != nullptr && Node->getKind() == ExprKind::MemberAccess;
            }

            Expr* Base = nullptr;
            DeclName Member;
            MemberAccessKind AccessKind = MemberAccessKind::Dot;
            core::SourceRange OperatorSpan;
    };

    struct IfExprElifBranch
    {
            Expr* Condition = nullptr;
            Expr* ThenExpr = nullptr;
            core::SourceRange Span;
    };

    class IfExpr final : public Expr
    {
        public:
            constexpr IfExpr(bool IsComptime, Expr* Condition, Expr* ThenExpr, std::span<const IfExprElifBranch> ElifBranches, Expr* ElseExpr, core::SourceRange Span) noexcept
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
            Expr* Condition = nullptr;
            Expr* ThenExpr = nullptr;
            std::span<const IfExprElifBranch> ElifBranches;
            Expr* ElseExpr = nullptr;
    };

    class FuncTypeExpr final : public Expr
    {
        public:
            constexpr FuncTypeExpr(FuncType* Type, core::SourceRange Span) noexcept
                : Expr(ExprKind::FuncType, Span),
                  Type(Type)
            {
            }

            static constexpr bool classof(const Expr* Node) noexcept
            {
                return Node != nullptr && Node->getKind() == ExprKind::FuncType;
            }

            FuncType* Type = nullptr;
    };

    class LambdaExpr final : public Expr
    {
        public:
            constexpr LambdaExpr(std::span<const Attribute> Attributes, bool IsComptime, bool IsAsync, core::SourceRange AsyncSpan, bool HasCaptures, std::span<const CaptureItem> Captures, std::span<const LambdaParam> Params, TypeNode* ReturnType, BlockStmt* BlockBody, Expr* ExprBody, core::SourceId IntroducerSource, core::SourceRange IntroducerSpan, std::uint32_t KeywordTokenOrdinal, core::SourceRange Span) noexcept
                : Expr(ExprKind::Lambda, Span),
                  Attributes(Attributes),
                  IsComptime(IsComptime),
                  IsAsync(IsAsync),
                  AsyncSpan(AsyncSpan),
                  HasCaptures(HasCaptures),
                  Captures(Captures),
                  Params(Params),
                  ReturnType(ReturnType),
                  BlockBody(BlockBody),
                  ExprBody(ExprBody),
                  IntroducerSource(IntroducerSource),
                  IntroducerSpan(IntroducerSpan),
                  KeywordTokenOrdinal(KeywordTokenOrdinal)
            {
            }

            static constexpr bool classof(const Expr* Node) noexcept
            {
                return Node != nullptr && Node->getKind() == ExprKind::Lambda;
            }

            std::span<const Attribute> Attributes;
            bool IsComptime = false;
            bool IsAsync = false;
            core::SourceRange AsyncSpan;
            bool HasCaptures = false;
            std::span<const CaptureItem> Captures;
            std::span<const LambdaParam> Params;
            TypeNode* ReturnType = nullptr;
            BlockStmt* BlockBody = nullptr;
            Expr* ExprBody = nullptr;
            core::SourceId IntroducerSource;
            core::SourceRange IntroducerSpan;
            std::uint32_t KeywordTokenOrdinal = tokenizer::Token::InvalidPrePruneOrdinal;
    };

    class ComptimeExpr final : public Expr
    {
        public:
            constexpr ComptimeExpr(Expr* Inner, core::SourceRange Span) noexcept
                : Expr(ExprKind::Comptime, Span),
                  Inner(Inner)
            {
            }

            static constexpr bool classof(const Expr* Node) noexcept
            {
                return Node != nullptr && Node->getKind() == ExprKind::Comptime;
            }

            Expr* Inner = nullptr;
    };

    class ForwardExpr final : public Expr
    {
        public:
            constexpr ForwardExpr(Expr* Inner, core::SourceRange Span) noexcept
                : Expr(ExprKind::Forward, Span),
                  Inner(Inner)
            {
            }

            static constexpr bool classof(const Expr* Node) noexcept
            {
                return Node != nullptr && Node->getKind() == ExprKind::Forward;
            }

            Expr* Inner = nullptr;
    };

    class SpliceExpr final : public Expr
    {
        public:
            static constexpr std::uint32_t InvalidSubstitutionOwner = 0;
            static constexpr std::uint32_t InvalidSubstitutionIndex = std::numeric_limits<std::uint32_t>::max();

            constexpr SpliceExpr(Expr* Inner, core::SourceRange Span, std::uint32_t KeywordTokenOrdinal = tokenizer::Token::InvalidPrePruneOrdinal, std::uint32_t SubstitutionOwner = InvalidSubstitutionOwner, std::uint32_t SubstitutionIndex = InvalidSubstitutionIndex) noexcept
                : Expr(ExprKind::Splice, Span),
                  Inner(Inner),
                  KeywordTokenOrdinal(KeywordTokenOrdinal),
                  SubstitutionOwner(SubstitutionOwner),
                  SubstitutionIndex(SubstitutionIndex)
            {
            }

            static constexpr bool classof(const Expr* Node) noexcept
            {
                return Node != nullptr && Node->getKind() == ExprKind::Splice;
            }

            constexpr bool isQuoteSubstitution() const noexcept
            {
                return SubstitutionOwner != InvalidSubstitutionOwner && SubstitutionIndex != InvalidSubstitutionIndex;
            }

            constexpr bool belongsToQuoteOwner(std::uint32_t Owner) const noexcept
            {
                return Owner != InvalidSubstitutionOwner && isQuoteSubstitution() && SubstitutionOwner == Owner;
            }

            Expr* Inner = nullptr;
            std::uint32_t KeywordTokenOrdinal = tokenizer::Token::InvalidPrePruneOrdinal;
            std::uint32_t SubstitutionOwner = InvalidSubstitutionOwner;
            std::uint32_t SubstitutionIndex = InvalidSubstitutionIndex;
    };

    class QuoteExpr final : public Expr
    {
        public:
            constexpr QuoteExpr(Expr* KindExpr, std::span<const QuoteToken> Tokens, core::SourceRange Span) noexcept
                : Expr(ExprKind::Quote, Span),
                  KindExpr(KindExpr),
                  Tokens(Tokens)
            {
            }

            static constexpr bool classof(const Expr* Node) noexcept
            {
                return Node != nullptr && Node->getKind() == ExprKind::Quote;
            }

            Expr* KindExpr = nullptr;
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
} // namespace ink::frontend::ast

#endif
