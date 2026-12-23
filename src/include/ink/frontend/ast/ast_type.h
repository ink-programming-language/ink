#ifndef INK_FRONTEND_AST_AST_TYPE_H
#define INK_FRONTEND_AST_AST_TYPE_H

#include "ink/frontend/ast/ast_common.h"

#include <cstdint>
#include <span>
#include <string_view>

namespace ink::frontend::ast
{
    enum class TypeKind : std::uint8_t
    {
#define INK_AST_TYPE(Kind, ClassName) Kind,
#include "ink/frontend/ast/ast_type.def"
#undef INK_AST_TYPE
    };

    std::string_view typeKindName(TypeKind Kind) noexcept;

    class TypeNode
    {
        public:
            constexpr TypeKind getKind() const noexcept
            {
                return Kind;
            }

            constexpr core::SourceRange getSourceRange() const noexcept
            {
                return Span;
            }

        protected:
            constexpr TypeNode(TypeKind Kind, core::SourceRange Span) noexcept
                : Kind(Kind),
                  Span(Span)
            {
            }

            ~TypeNode() = default;

        private:
            const TypeKind Kind;
            core::SourceRange Span;
    };

    class PointerType final : public TypeNode
    {
        public:
            constexpr PointerType(TypeNode* Inner, bool IsConst, core::SourceRange PrefixSpan, core::SourceRange Span) noexcept
                : TypeNode(TypeKind::Pointer, Span),
                  Inner(Inner),
                  IsConst(IsConst),
                  PrefixSpan(PrefixSpan)
            {
            }

            static constexpr bool classof(const TypeNode* Node) noexcept
            {
                return Node != nullptr && Node->getKind() == TypeKind::Pointer;
            }

            TypeNode* Inner = nullptr;
            bool IsConst = false;
            core::SourceRange PrefixSpan;
    };

    class ReferenceType final : public TypeNode
    {
        public:
            constexpr ReferenceType(TypeNode* Inner, bool IsConst, core::SourceRange PrefixSpan, core::SourceRange Span) noexcept
                : TypeNode(TypeKind::Reference, Span),
                  Inner(Inner),
                  IsConst(IsConst),
                  PrefixSpan(PrefixSpan)
            {
            }

            static constexpr bool classof(const TypeNode* Node) noexcept
            {
                return Node != nullptr && Node->getKind() == TypeKind::Reference;
            }

            TypeNode* Inner = nullptr;
            bool IsConst = false;
            core::SourceRange PrefixSpan;
    };

    enum class TypeSegmentSuffixKind : std::uint8_t
    {
        GenericArgs,
        PackIndex,
    };

    struct TypeSegmentSuffix
    {
            TypeSegmentSuffixKind Kind = TypeSegmentSuffixKind::GenericArgs;
            std::span<const GenericArg> Args;
            Expr* Index = nullptr;
            core::SourceRange Span;
    };

    struct TypeSegment
    {
            bool IsSplice = false;
            SpliceExpr* Splice = nullptr;
            DeclName Name;
            std::span<const TypeSegmentSuffix> Suffixes;
            core::SourceRange Span;
    };

    class NamedType final : public TypeNode
    {
        public:
            constexpr NamedType(std::span<const TypeSegment> Segments, core::SourceRange Span) noexcept
                : TypeNode(TypeKind::Named, Span),
                  Segments(Segments)
            {
            }

            static constexpr bool classof(const TypeNode* Node) noexcept
            {
                return Node != nullptr && Node->getKind() == TypeKind::Named;
            }

            std::span<const TypeSegment> Segments;
    };

    struct FuncTypeParam
    {
            TypeNode* Type = nullptr;
            bool IsPackExpansion = false;
            std::uint32_t KeywordTokenOrdinal = tokenizer::Token::InvalidPrePruneOrdinal;
            core::SourceRange Span;
    };

    enum class FuncTypeSpelling : std::uint8_t
    {
        Func,
        FuncPtr,
    };

    class FuncType final : public TypeNode
    {
        public:
            constexpr FuncType(std::span<const Attribute> Attributes, FuncTypeSpelling Spelling, std::span<const FuncTypeParam> Params, bool HasCVariadic, core::SourceRange VariadicSpan, TypeNode* ReturnType, core::SourceRange Span) noexcept
                : TypeNode(TypeKind::Func, Span),
                  Attributes(Attributes),
                  Spelling(Spelling),
                  Params(Params),
                  HasCVariadic(HasCVariadic),
                  VariadicSpan(VariadicSpan),
                  ReturnType(ReturnType)
            {
            }

            static constexpr bool classof(const TypeNode* Node) noexcept
            {
                return Node != nullptr && Node->getKind() == TypeKind::Func;
            }

            std::span<const Attribute> Attributes;
            FuncTypeSpelling Spelling = FuncTypeSpelling::Func;
            std::span<const FuncTypeParam> Params;
            bool HasCVariadic = false;
            core::SourceRange VariadicSpan;
            TypeNode* ReturnType = nullptr;
    };

    class ParenType final : public TypeNode
    {
        public:
            constexpr ParenType(Expr* Inner, std::span<const TypeSegmentSuffix> Suffixes, std::span<const TypeSegment> TailSegments, core::SourceRange Span) noexcept
                : TypeNode(TypeKind::Paren, Span),
                  Inner(Inner),
                  Suffixes(Suffixes),
                  TailSegments(TailSegments)
            {
            }

            static constexpr bool classof(const TypeNode* Node) noexcept
            {
                return Node != nullptr && Node->getKind() == TypeKind::Paren;
            }

            Expr* Inner = nullptr;
            std::span<const TypeSegmentSuffix> Suffixes;
            std::span<const TypeSegment> TailSegments;
    };

    class ErrorType final : public TypeNode
    {
        public:
            constexpr explicit ErrorType(core::SourceRange Span) noexcept
                : TypeNode(TypeKind::Error, Span)
            {
            }

            static constexpr bool classof(const TypeNode* Node) noexcept
            {
                return Node != nullptr && Node->getKind() == TypeKind::Error;
            }
    };
} // namespace ink::frontend::ast

#endif
