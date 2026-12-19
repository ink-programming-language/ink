#ifndef INK_FRONTEND_AST_AST_COMMON_H
#define INK_FRONTEND_AST_AST_COMMON_H

#include "ink/core/name/name.h"
#include "ink/core/source/source_range.h"

#include <cstdint>
#include <span>
#include <string_view>

namespace ink::frontend::ast
{
    class Decl;
    class Stmt;
    class Expr;
    class TypeNode;
    class Pattern;
    class BlockStmt;
    class SpliceBlockStmt;
    class NamedType;
    class SpliceDecl;
    class SpliceExpr;
    struct QuoteToken;

    enum class VisibilityKind : std::uint8_t
    {
        Default,
        Public,
        Private,
    };

    enum class MutabilityKind : std::uint8_t
    {
        Var,
        Const,
    };

    enum class ParamModifierKind : std::uint8_t
    {
        None,
        Ref,
        ConstRef,
        Forward,
    };

    enum class CompositeTypeKind : std::uint8_t
    {
        Struct,
        Class,
        Union,
        Enum,
    };

    enum class DeclSlotKind : std::uint8_t
    {
        TopLevel,
        TypeMember,
        InterfaceMember,
        Local,
    };

    enum class UnaryOpKind : std::uint8_t
    {
        Plus,
        Minus,
        LogicalNot,
        BitNot,
        AddressOf,
        Deref,
        Try,
        ConstPointer,
        ConstReference,
    };

    enum class BinaryOpKind : std::uint8_t
    {
        OrElse,
        LogicalOr,
        LogicalAnd,
        Equal,
        NotEqual,
        Less,
        LessEqual,
        Greater,
        GreaterEqual,
        In,
        NotIn,
        BitOr,
        BitXor,
        BitAnd,
        ShiftLeft,
        ShiftRight,
        Add,
        Sub,
        Mul,
        Div,
        Mod,
    };

    enum class AssignOpKind : std::uint8_t
    {
        Assign,
        PlusAssign,
        MinusAssign,
        StarAssign,
        SlashAssign,
        PercentAssign,
        AmpAssign,
        PipeAssign,
        CaretAssign,
        ShiftLeftAssign,
        ShiftRightAssign,
    };

    enum class CollectionKind : std::uint8_t
    {
        Array,
        Map,
        UnresolvedSpread,
    };

    enum class CodeSlotKind : std::uint8_t
    {
        Expr,
        Stmt,
        Decl,
        TypeMember,
        InterfaceMember,
        Param,
        MatchStmtArm,
        ComptimeMatchStmtArm,
        MatchExprArm,
        DeclMatchArm,
        TypeMemberMatchArm,
        InterfaceMatchArm,
    };

    enum class DeclNameKind : std::uint8_t
    {
        Identifier,
        Splice,
    };

    struct DeclName
    {
            DeclNameKind Kind = DeclNameKind::Identifier;
            core::Name Identifier = core::NAME_None;
            SpliceExpr* Splice = nullptr;
            core::SourceRange Span;

            static constexpr DeclName makeIdentifier(core::Name NameValue, core::SourceRange Location) noexcept
            {
                return {DeclNameKind::Identifier, NameValue, nullptr, Location};
            }

            static constexpr DeclName makeSplice(SpliceExpr* SpliceExpression, core::SourceRange Location) noexcept
            {
                return {DeclNameKind::Splice, core::NAME_None, SpliceExpression, Location};
            }
    };

    enum class BindingNameKind : std::uint8_t
    {
        Identifier,
        Splice,
        Discard,
    };

    struct BindingName
    {
            BindingNameKind Kind = BindingNameKind::Identifier;
            core::Name Identifier = core::NAME_None;
            SpliceExpr* Splice = nullptr;
            core::SourceRange Span;

            static constexpr BindingName fromDeclName(const DeclName& Value) noexcept
            {
                return {Value.Kind == DeclNameKind::Identifier ? BindingNameKind::Identifier : BindingNameKind::Splice, Value.Identifier, Value.Splice, Value.Span};
            }

            static constexpr BindingName makeDiscard(core::SourceRange Location) noexcept
            {
                return {BindingNameKind::Discard, core::NAME_None, nullptr, Location};
            }
    };

    struct Argument
    {
            bool HasLabel = false;
            DeclName Label;
            Expr* Value = nullptr;
            bool IsPackExpansion = false;
            core::SourceRange Span;
    };

    struct GenericArg
    {
            bool HasLabel = false;
            DeclName Label;
            Expr* Value = nullptr;
            bool IsPackExpansion = false;
            core::SourceRange Span;
    };

    struct AttrItem
    {
            NamedType* Path = nullptr;
            bool HasArgs = false;
            std::span<const Argument> Args;
            core::SourceRange Span;
    };

    struct Attribute
    {
            std::span<const AttrItem> Items;
            core::SourceRange Span;
    };

    struct Decorator
    {
            NamedType* Path = nullptr;
            bool HasArgs = false;
            std::span<const Argument> Args;
            core::SourceRange Span;
    };

    struct TemplateParam
    {
            core::Name Name = core::NAME_None;
            core::SourceRange NameSpan;
            TypeNode* Type = nullptr;
            bool IsPack = false;
            Expr* DefaultValue = nullptr;
            core::SourceRange Span;
    };

    struct WhereClause
    {
            std::span<Expr* const> Predicates;
            core::SourceRange Span;
    };

    struct TemplateHeader
    {
            std::span<const TemplateParam> Params;
            WhereClause* Where = nullptr;
            core::SourceRange Span;
    };

    struct DeclModifiers
    {
            std::span<const Attribute> Attributes;
            std::span<const Decorator> Decorators;
            TemplateHeader* Template = nullptr;
            VisibilityKind Visibility = VisibilityKind::Default;
            core::SourceRange VisibilitySpan;
            bool IsStatic = false;
            core::SourceRange StaticSpan;
            bool IsComptime = false;
            core::SourceRange ComptimeSpan;
            bool IsUnsafe = false;
            core::SourceRange UnsafeSpan;
            core::SourceRange Span;
    };

    struct Param
    {
            bool IsSplice = false;
            SpliceExpr* Splice = nullptr;
            ParamModifierKind Modifier = ParamModifierKind::None;
            BindingName Name;
            TypeNode* Type = nullptr;
            bool IsPack = false;
            Expr* DefaultValue = nullptr;
            core::SourceRange Span;
    };

    struct ParamList
    {
            std::span<const Param> Params;
            bool HasCVariadic = false;
            core::SourceRange VariadicSpan;
            core::SourceRange Span;
    };

    struct SelfParam
    {
            ParamModifierKind Modifier = ParamModifierKind::None;
            core::SourceRange Span;
    };

    struct BaseType
    {
            TypeNode* Type = nullptr;
            bool IsPackExpansion = false;
            core::SourceRange Span;
    };

    struct MetaOption
    {
            core::Name Key = core::NAME_None;
            core::SourceRange KeySpan;
            Expr* Value = nullptr;
            core::SourceRange Span;
    };

    struct BindingTarget;

    struct TupleBindingItem
    {
            bool IsRest = false;
            bool HasRestName = false;
            DeclName RestName;
            BindingTarget* SubTarget = nullptr;
            core::SourceRange Span;
    };

    enum class BindingTargetKind : std::uint8_t
    {
        Name,
        Tuple,
    };

    struct BindingTarget
    {
            BindingTargetKind Kind = BindingTargetKind::Name;
            BindingName Name;
            std::span<const TupleBindingItem> Elements;
            core::SourceRange Span;
    };

    struct VarBinding
    {
            BindingTarget* Target = nullptr;
            TypeNode* Type = nullptr;
            Expr* Init = nullptr;
            core::SourceRange Span;
    };

    struct DottedName
    {
            std::span<const core::Name> Segments;
            core::SourceRange Span;
    };

    struct DottedAsName
    {
            DottedName Path;
            core::Name Alias = core::NAME_None;
            core::SourceRange Span;
    };

    struct ImportAsName
    {
            core::Name Name = core::NAME_None;
            core::Name Alias = core::NAME_None;
            core::SourceRange Span;
    };

    struct EnumPayloadField
    {
            bool HasName = false;
            DeclName Name;
            TypeNode* Type = nullptr;
            bool IsPackExpansion = false;
            core::SourceRange Span;
    };

    struct EnumVariant
    {
            DeclName Name;
            bool HasPayload = false;
            std::span<const EnumPayloadField> Payload;
            Expr* Discriminant = nullptr;
            core::SourceRange Span;
    };

    struct ForInHeader
    {
            bool HasMutability = false;
            MutabilityKind Mutability = MutabilityKind::Const;
            ParamModifierKind RefModifier = ParamModifierKind::None;
            BindingTarget* Target = nullptr;
            TypeNode* Type = nullptr;
            Expr* Iterable = nullptr;
            core::SourceRange Span;
    };

    struct ForClassicHeader
    {
            Decl* InitDecl = nullptr;
            std::span<Stmt* const> InitStmts;
            Expr* Condition = nullptr;
            std::span<Stmt* const> StepStmts;
            core::SourceRange Span;
    };

    struct ForHeader
    {
            bool IsForIn = false;
            ForInHeader ForIn;
            ForClassicHeader Classic;
            core::SourceRange Span;
    };

    struct CaptureItem
    {
            ParamModifierKind Modifier = ParamModifierKind::None;
            bool IsSelf = false;
            core::Name Name = core::NAME_None;
            Expr* Init = nullptr;
            core::SourceRange Span;
    };

    struct LambdaParam
    {
            bool IsSplice = false;
            SpliceExpr* Splice = nullptr;
            ParamModifierKind Modifier = ParamModifierKind::None;
            BindingName Name;
            TypeNode* Type = nullptr;
            bool IsPack = false;
            Expr* DefaultValue = nullptr;
            core::SourceRange Span;
    };

    std::string_view visibilityKindName(VisibilityKind Kind) noexcept;
    std::string_view mutabilityKindName(MutabilityKind Kind) noexcept;
    std::string_view paramModifierKindName(ParamModifierKind Kind) noexcept;
    std::string_view compositeTypeKindName(CompositeTypeKind Kind) noexcept;
    std::string_view declSlotKindName(DeclSlotKind Kind) noexcept;
    std::string_view unaryOpKindName(UnaryOpKind Kind) noexcept;
    std::string_view binaryOpKindName(BinaryOpKind Kind) noexcept;
    std::string_view assignOpKindName(AssignOpKind Kind) noexcept;
    std::string_view collectionKindName(CollectionKind Kind) noexcept;
    std::string_view codeSlotKindName(CodeSlotKind Kind) noexcept;
} // namespace ink::frontend::ast

#endif
