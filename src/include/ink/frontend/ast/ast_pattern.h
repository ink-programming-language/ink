#ifndef INK_FRONTEND_AST_AST_PATTERN_H
#define INK_FRONTEND_AST_AST_PATTERN_H

#include "ink/core/config/numeric_literal.h"
#include "ink/frontend/ast/ast_common.h"
#include "ink/frontend/tokenizer/token.h"

#include <cstdint>
#include <span>
#include <string_view>

namespace ink::frontend::ast
{
    enum class PatternKind : std::uint8_t
    {
#define INK_AST_PATTERN(Kind, ClassName) Kind,
#include "ink/frontend/ast/ast_pattern.def"
#undef INK_AST_PATTERN
    };

    std::string_view patternKindName(PatternKind Kind) noexcept;

    class Pattern
    {
        public:
            constexpr PatternKind getKind() const noexcept
            {
                return Kind;
            }

            constexpr core::SourceRange getSourceRange() const noexcept
            {
                return Span;
            }

        protected:
            constexpr Pattern(PatternKind Kind, core::SourceRange Span) noexcept
                : Kind(Kind),
                  Span(Span)
            {
            }

            ~Pattern() = default;

        private:
            PatternKind Kind;
            core::SourceRange Span;
    };

    class OrPattern final : public Pattern
    {
        public:
            constexpr OrPattern(std::span<Pattern* const> Alternatives, core::SourceRange Span) noexcept
                : Pattern(PatternKind::Or, Span),
                  Alternatives(Alternatives)
            {
            }

            static constexpr bool classof(const Pattern* Node) noexcept
            {
                return Node != nullptr && Node->getKind() == PatternKind::Or;
            }

            std::span<Pattern* const> Alternatives;
    };

    class WildcardPattern final : public Pattern
    {
        public:
            constexpr explicit WildcardPattern(core::SourceRange Span) noexcept
                : Pattern(PatternKind::Wildcard, Span)
            {
            }

            static constexpr bool classof(const Pattern* Node) noexcept
            {
                return Node != nullptr && Node->getKind() == PatternKind::Wildcard;
            }
    };

    class BindingPattern final : public Pattern
    {
        public:
            constexpr BindingPattern(bool HasMutability, MutabilityKind Mutability, BindingName Name, TypeNode* Type, core::SourceRange Span) noexcept
                : Pattern(PatternKind::Binding, Span),
                  HasMutability(HasMutability),
                  Mutability(Mutability),
                  Name(Name),
                  Type(Type)
            {
            }

            static constexpr bool classof(const Pattern* Node) noexcept
            {
                return Node != nullptr && Node->getKind() == PatternKind::Binding;
            }

            bool HasMutability = false;
            MutabilityKind Mutability = MutabilityKind::Const;
            BindingName Name;
            TypeNode* Type = nullptr;
    };

    enum class RangeBoundKind : std::uint8_t
    {
        Integer,
        Float,
        Char,
        Path,
    };

    struct RangeBound
    {
            RangeBoundKind Kind = RangeBoundKind::Integer;
            bool Negated = false;
            std::string_view RawText;
            core::NumericBase NumericBase = core::NumericBase::Decimal;
            char32_t CharValue = 0;
            bool CharRaw = false;
            NamedType* Path = nullptr;
            core::SourceRange Span;
    };

    enum class LiteralPatternKind : std::uint8_t
    {
        Integer,
        Float,
        Char,
        String,
        Bool,
        Nullptr,
        NegatedPath,
    };

    class LiteralPattern final : public Pattern
    {
        public:
            constexpr LiteralPattern(LiteralPatternKind LiteralKind, bool Negated, std::string_view RawText, core::NumericBase NumericBase, char32_t CharValue, bool CharRaw, tokenizer::StringMode StringMode, std::string_view StringDecoded, bool BoolValue, NamedType* NegatedPath, core::SourceRange Span) noexcept
                : Pattern(PatternKind::Literal, Span),
                  LiteralKind(LiteralKind),
                  Negated(Negated),
                  RawText(RawText),
                  NumericBase(NumericBase),
                  CharValue(CharValue),
                  CharRaw(CharRaw),
                  StringMode(StringMode),
                  StringDecoded(StringDecoded),
                  BoolValue(BoolValue),
                  NegatedPath(NegatedPath)
            {
            }

            static constexpr bool classof(const Pattern* Node) noexcept
            {
                return Node != nullptr && Node->getKind() == PatternKind::Literal;
            }

            LiteralPatternKind LiteralKind = LiteralPatternKind::Nullptr;
            bool Negated = false;
            std::string_view RawText;
            core::NumericBase NumericBase = core::NumericBase::Decimal;
            char32_t CharValue = 0;
            bool CharRaw = false;
            tokenizer::StringMode StringMode = tokenizer::StringMode::EscapedSingleLine;
            std::string_view StringDecoded;
            bool BoolValue = false;
            NamedType* NegatedPath = nullptr;
    };

    class RangePattern final : public Pattern
    {
        public:
            constexpr RangePattern(const RangeBound* Start, const RangeBound* End, bool Inclusive, core::SourceRange Span) noexcept
                : Pattern(PatternKind::Range, Span),
                  Start(Start),
                  End(End),
                  Inclusive(Inclusive)
            {
            }

            static constexpr bool classof(const Pattern* Node) noexcept
            {
                return Node != nullptr && Node->getKind() == PatternKind::Range;
            }

            const RangeBound* Start = nullptr;
            const RangeBound* End = nullptr;
            bool Inclusive = false;
    };

    struct PatternArg
    {
            bool IsRest = false;
            bool HasMutability = false;
            MutabilityKind Mutability = MutabilityKind::Const;
            bool HasRestName = false;
            DeclName RestName;
            bool HasLabel = false;
            DeclName Label;
            Pattern* SubPattern = nullptr;
            core::SourceRange Span;
    };

    struct PatternArgList
    {
            std::span<const PatternArg> Args;
            core::SourceRange Span;
    };

    class PathPattern final : public Pattern
    {
        public:
            constexpr PathPattern(NamedType* Path, bool HasArgs, PatternArgList Args, core::SourceRange Span) noexcept
                : Pattern(PatternKind::Path, Span),
                  Path(Path),
                  HasArgs(HasArgs),
                  Args(Args)
            {
            }

            static constexpr bool classof(const Pattern* Node) noexcept
            {
                return Node != nullptr && Node->getKind() == PatternKind::Path;
            }

            NamedType* Path = nullptr;
            bool HasArgs = false;
            PatternArgList Args;
    };

    struct SequencePatternItem
    {
            bool IsRest = false;
            bool HasMutability = false;
            MutabilityKind Mutability = MutabilityKind::Const;
            bool HasRestName = false;
            DeclName RestName;
            Pattern* SubPattern = nullptr;
            core::SourceRange Span;
    };

    class ArrayPattern final : public Pattern
    {
        public:
            constexpr ArrayPattern(std::span<const SequencePatternItem> Items, core::SourceRange Span) noexcept
                : Pattern(PatternKind::Array, Span),
                  Items(Items)
            {
            }

            static constexpr bool classof(const Pattern* Node) noexcept
            {
                return Node != nullptr && Node->getKind() == PatternKind::Array;
            }

            std::span<const SequencePatternItem> Items;
    };

    class TuplePattern final : public Pattern
    {
        public:
            constexpr TuplePattern(std::span<const SequencePatternItem> Items, core::SourceRange Span) noexcept
                : Pattern(PatternKind::Tuple, Span),
                  Items(Items)
            {
            }

            static constexpr bool classof(const Pattern* Node) noexcept
            {
                return Node != nullptr && Node->getKind() == PatternKind::Tuple;
            }

            std::span<const SequencePatternItem> Items;
    };

    class ParenPattern final : public Pattern
    {
        public:
            constexpr ParenPattern(Pattern* Inner, core::SourceRange Span) noexcept
                : Pattern(PatternKind::Paren, Span),
                  Inner(Inner)
            {
            }

            static constexpr bool classof(const Pattern* Node) noexcept
            {
                return Node != nullptr && Node->getKind() == PatternKind::Paren;
            }

            Pattern* Inner = nullptr;
    };

    class ErrorPattern final : public Pattern
    {
        public:
            constexpr explicit ErrorPattern(core::SourceRange Span) noexcept
                : Pattern(PatternKind::Error, Span)
            {
            }

            static constexpr bool classof(const Pattern* Node) noexcept
            {
                return Node != nullptr && Node->getKind() == PatternKind::Error;
            }
    };
} // namespace ink::frontend::ast

#endif
