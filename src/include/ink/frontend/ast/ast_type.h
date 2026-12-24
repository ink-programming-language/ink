#ifndef INK_FRONTEND_AST_AST_TYPE_H
#define INK_FRONTEND_AST_AST_TYPE_H

#include "ink/frontend/ast/ast_common.h"

#include <cstdint>
#include <span>
#include <string_view>
#include <type_traits>
#include <variant>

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

            static constexpr bool classof(const TypeNode* Node) noexcept
            {
                return Node != nullptr;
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
            constexpr PointerType(const TypeNode* Inner, bool IsConst, core::SourceRange PrefixSpan, core::SourceRange Span) noexcept
                : TypeNode(TypeKind::Pointer, Span),
                  IsConst(IsConst),
                  Inner(Inner),
                  PrefixSpan(PrefixSpan)
            {
            }

            static constexpr bool classof(const TypeNode* Node) noexcept
            {
                return Node != nullptr && Node->getKind() == TypeKind::Pointer;
            }

            bool IsConst = false;
            const TypeNode* Inner = nullptr;
            core::SourceRange PrefixSpan;
    };

    class ReferenceType final : public TypeNode
    {
        public:
            constexpr ReferenceType(const TypeNode* Inner, bool IsConst, core::SourceRange PrefixSpan, core::SourceRange Span) noexcept
                : TypeNode(TypeKind::Reference, Span),
                  IsConst(IsConst),
                  Inner(Inner),
                  PrefixSpan(PrefixSpan)
            {
            }

            static constexpr bool classof(const TypeNode* Node) noexcept
            {
                return Node != nullptr && Node->getKind() == TypeKind::Reference;
            }

            bool IsConst = false;
            const TypeNode* Inner = nullptr;
            core::SourceRange PrefixSpan;
    };

    struct TypeSegmentSuffix
    {
            std::variant<std::span<const GenericArg>, const Expr*> Value;
            core::SourceRange Span;

            constexpr const std::span<const GenericArg>* genericArgs() const noexcept
            {
                return std::get_if<std::span<const GenericArg>>(&Value);
            }

            constexpr const Expr* packIndex() const noexcept
            {
                auto* const* Ptr = std::get_if<const Expr*>(&Value);
                return Ptr != nullptr ? *Ptr : nullptr;
            }
    };

    struct TypeSegment
    {
            std::variant<DeclName, const SpliceExpr*> Head;
            std::span<const TypeSegmentSuffix> Suffixes;
            core::SourceRange Span;

            constexpr const DeclName* name() const noexcept
            {
                return std::get_if<DeclName>(&Head);
            }

            constexpr const SpliceExpr* splice() const noexcept
            {
                auto* const* Ptr = std::get_if<const SpliceExpr*>(&Head);
                return Ptr != nullptr ? *Ptr : nullptr;
            }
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

    enum class FuncTypeSpelling : std::uint8_t
    {
        Func,
        FuncPtr,
    };

    class FuncType final : public TypeNode
    {
        public:
            constexpr FuncType(std::span<const Attribute> Attributes, FuncTypeSpelling Spelling, std::span<const FuncTypeParam> Params, bool HasCVariadic, core::SourceRange VariadicSpan, const TypeNode* ReturnType, core::SourceRange Span) noexcept
                : TypeNode(TypeKind::Func, Span),
                  Spelling(Spelling),
                  HasCVariadic(HasCVariadic),
                  Attributes(Attributes),
                  Params(Params),
                  ReturnType(ReturnType),
                  VariadicSpan(VariadicSpan)
            {
            }

            static constexpr bool classof(const TypeNode* Node) noexcept
            {
                return Node != nullptr && Node->getKind() == TypeKind::Func;
            }

            FuncTypeSpelling Spelling = FuncTypeSpelling::Func;
            bool HasCVariadic = false;
            std::span<const Attribute> Attributes;
            std::span<const FuncTypeParam> Params;
            const TypeNode* ReturnType = nullptr;
            core::SourceRange VariadicSpan;
    };

    class ParenType final : public TypeNode
    {
        public:
            constexpr ParenType(const Expr* Inner, std::span<const TypeSegmentSuffix> Suffixes, std::span<const TypeSegment> TailSegments, core::SourceRange Span) noexcept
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

            const Expr* Inner = nullptr;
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

#define INK_AST_TYPE(Kind, ClassName) static_assert(std::is_trivially_destructible_v<ClassName>);
#include "ink/frontend/ast/ast_type.def"
#undef INK_AST_TYPE
    static_assert(sizeof(void*) != 8U || sizeof(PointerType) <= 32U);
    static_assert(sizeof(void*) != 8U || sizeof(ReferenceType) <= 32U);
    static_assert(sizeof(void*) != 8U || sizeof(FuncType) <= 64U);
} // namespace ink::frontend::ast

#endif
