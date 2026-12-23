#ifndef INK_FRONTEND_AST_AST_COMMON_H
#define INK_FRONTEND_AST_AST_COMMON_H

#include "ink/core/name/name.h"
#include "ink/core/source/source_id.h"
#include "ink/core/source/source_range.h"
#include "ink/frontend/tokenizer/token.h"

#include <cstdint>
#include <span>
#include <string_view>

namespace ink::frontend::ast
{
    class Decl;
    class Stmt;
    class Expr;
    class TypeNode;
    class BlockStmt;
    class SpliceBlockStmt;
    class NamedType;
    class SpliceDecl;
    class SpliceExpr;
    class DynamicIdentExpr;
    struct ComptimeBaseIf;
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

    enum class RefModifierKind : std::uint8_t
    {
        None,
        Ref,
        ConstRef,
    };

    enum class MemberAccessKind : std::uint8_t
    {
        Dot,
        Arrow,
        QuestionDot,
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
        Delete,
        AddressOf,
        Deref,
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

    enum class CodeSlotKind : std::uint8_t
    {
        Expr,
        Stmt,
        Decl,
        TypeMember,
        InterfaceMember,
        Param,
        TemplateParam,
        Type,
        Base,
    };

    enum class DeclNameKind : std::uint8_t
    {
        Identifier,
        DynamicIdent,
    };

    struct DeclName
    {
            DeclNameKind Kind = DeclNameKind::Identifier;
            core::Name Identifier = core::NAME_None;
            DynamicIdentExpr* DynamicIdent = nullptr;
            core::SourceRange Span;

            constexpr bool valid() const noexcept
            {
                return Kind == DeclNameKind::Identifier ? Identifier != core::NAME_None : DynamicIdent != nullptr;
            }

            static constexpr DeclName makeIdentifier(core::Name NameValue, core::SourceRange Location) noexcept
            {
                return {DeclNameKind::Identifier, NameValue, nullptr, Location};
            }

            static constexpr DeclName makeDynamicIdent(DynamicIdentExpr* DynamicIdentExpression, core::SourceRange Location) noexcept
            {
                return {DeclNameKind::DynamicIdent, core::NAME_None, DynamicIdentExpression, Location};
            }
    };

    enum class BindingNameKind : std::uint8_t
    {
        Identifier,
        DynamicIdent,
        Discard,
    };

    struct BindingName
    {
            BindingNameKind Kind = BindingNameKind::Identifier;
            core::Name Identifier = core::NAME_None;
            DynamicIdentExpr* DynamicIdent = nullptr;
            core::SourceRange Span;

            constexpr bool valid() const noexcept
            {
                switch (Kind)
                {
                case BindingNameKind::Identifier:
                    return Identifier != core::NAME_None;
                case BindingNameKind::DynamicIdent:
                    return DynamicIdent != nullptr;
                case BindingNameKind::Discard:
                    return true;
                }
                return false;
            }

            static constexpr BindingName fromDeclName(const DeclName& Value) noexcept
            {
                return {Value.Kind == DeclNameKind::Identifier ? BindingNameKind::Identifier : BindingNameKind::DynamicIdent, Value.Identifier, Value.DynamicIdent, Value.Span};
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
            std::uint32_t KeywordTokenOrdinal = tokenizer::Token::InvalidPrePruneOrdinal;
            core::SourceRange Span;
    };

    struct GenericArg
    {
            bool HasLabel = false;
            DeclName Label;
            Expr* Value = nullptr;
            bool IsPackExpansion = false;
            std::uint32_t KeywordTokenOrdinal = tokenizer::Token::InvalidPrePruneOrdinal;
            core::SourceRange Span;
    };

    struct MetaPath
    {
            std::span<const DeclName> Segments;
            bool HasGenericArgs = false;
            std::span<const GenericArg> GenericArgs;
            core::SourceRange Span;
    };

    struct AttrItem
    {
            MetaPath Path;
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
            MetaPath Path;
            bool HasArgs = false;
            std::span<const Argument> Args;
            std::uint32_t KeywordTokenOrdinal = tokenizer::Token::InvalidPrePruneOrdinal;
            core::SourceRange Span;
    };

    struct TemplateParam
    {
            bool IsSplice = false;
            SpliceExpr* Splice = nullptr;
            bool IsSplicePackExpansion = false;
            DeclName Name;
            TypeNode* Type = nullptr;
            bool IsPack = false;
            Expr* DefaultValue = nullptr;
            core::SourceId IntroducerSource;
            core::SourceRange IntroducerSpan;
            std::uint32_t DeclarationTokenOrdinal = tokenizer::Token::InvalidPrePruneOrdinal;
            std::uint32_t KeywordTokenOrdinal = tokenizer::Token::InvalidPrePruneOrdinal;
            core::SourceRange Span;
    };

    struct WhereItem
    {
            Expr* Predicate = nullptr;
            bool IsPackExpansion = false;
            core::SourceId PackExpansionSource;
            core::SourceRange PackExpansionSpan;
            std::uint32_t KeywordTokenOrdinal = tokenizer::Token::InvalidPrePruneOrdinal;
            core::SourceRange Span;
    };

    struct WhereClause
    {
            std::span<const WhereItem> Items;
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
            bool IsAsync = false;
            core::SourceRange AsyncSpan;
            bool IsGenerator = false;
            core::SourceRange GeneratorSpan;
            core::SourceRange Span;
    };

    struct Param
    {
            bool IsSplice = false;
            SpliceExpr* Splice = nullptr;
            bool IsSplicePackExpansion = false;
            bool IsForward = false;
            BindingName Name;
            TypeNode* Type = nullptr;
            bool IsPack = false;
            Expr* DefaultValue = nullptr;
            core::SourceId IntroducerSource;
            core::SourceRange IntroducerSpan;
            std::uint32_t DeclarationTokenOrdinal = tokenizer::Token::InvalidPrePruneOrdinal;
            std::uint32_t KeywordTokenOrdinal = tokenizer::Token::InvalidPrePruneOrdinal;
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
            RefModifierKind Modifier = RefModifierKind::None;
            core::SourceId IntroducerSource;
            core::SourceRange IntroducerSpan;
            std::uint32_t DeclarationTokenOrdinal = tokenizer::Token::InvalidPrePruneOrdinal;
            core::SourceRange Span;
    };

    struct BaseType
    {
            TypeNode* Type = nullptr;
            bool IsPackExpansion = false;
            std::uint32_t KeywordTokenOrdinal = tokenizer::Token::InvalidPrePruneOrdinal;
            core::SourceRange Span;
    };

    enum class BaseItemKind : std::uint8_t
    {
        BaseType,
        ComptimeIf,
    };

    struct BaseItem
    {
            BaseItemKind Kind = BaseItemKind::BaseType;
            BaseType Base;
            ComptimeBaseIf* ComptimeIf = nullptr;
            core::SourceRange Span;
    };

    struct ComptimeBaseBranch
    {
            bool IsSpliceBlock = false;
            BaseType SingleBase;
            std::span<const BaseItem> Items;
            core::SourceRange Span;
    };

    struct ComptimeBaseElifBranch
    {
            Expr* Condition = nullptr;
            ComptimeBaseBranch Branch;
            core::SourceRange Span;
    };

    struct ComptimeBaseIf
    {
            Expr* Condition = nullptr;
            ComptimeBaseBranch ThenBranch;
            std::span<const ComptimeBaseElifBranch> ElifBranches;
            bool HasElse = false;
            ComptimeBaseBranch ElseBranch;
            core::SourceRange Span;
    };

    struct InitExprHeader
    {
            Decl* InitDecl = nullptr;
            std::span<Stmt* const> InitStmts;
            Expr* Condition = nullptr;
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
            core::SourceId IntroducerSource;
            core::SourceRange IntroducerSpan;
            std::uint32_t DeclarationTokenOrdinal = tokenizer::Token::InvalidPrePruneOrdinal;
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
            core::SourceId IntroducerSource;
            core::SourceRange IntroducerSpan;
            std::uint32_t DeclarationTokenOrdinal = tokenizer::Token::InvalidPrePruneOrdinal;
            core::SourceRange Span;
    };

    struct VarBinding
    {
            BindingTarget* Target = nullptr;
            TypeNode* Type = nullptr;
            Expr* Init = nullptr;
            core::SourceId IntroducerSource;
            core::SourceRange IntroducerSpan;
            std::uint32_t DeclarationTokenOrdinal = tokenizer::Token::InvalidPrePruneOrdinal;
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

    struct EnumVariant
    {
            DeclName Name;
            Expr* Discriminant = nullptr;
            core::SourceId IntroducerSource;
            core::SourceRange IntroducerSpan;
            std::uint32_t DeclarationTokenOrdinal = tokenizer::Token::InvalidPrePruneOrdinal;
            core::SourceRange Span;
    };

    struct ForInHeader
    {
            bool HasMutability = false;
            MutabilityKind Mutability = MutabilityKind::Const;
            RefModifierKind RefModifier = RefModifierKind::None;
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
            RefModifierKind Modifier = RefModifierKind::None;
            bool IsSelf = false;
            DeclName Name;
            Expr* Init = nullptr;
            bool IsPackExpansion = false;
            core::SourceId IntroducerSource;
            core::SourceRange IntroducerSpan;
            std::uint32_t DeclarationTokenOrdinal = tokenizer::Token::InvalidPrePruneOrdinal;
            std::uint32_t KeywordTokenOrdinal = tokenizer::Token::InvalidPrePruneOrdinal;
            core::SourceRange Span;
    };

    struct LambdaParam
    {
            bool IsSplice = false;
            SpliceExpr* Splice = nullptr;
            bool IsSplicePackExpansion = false;
            RefModifierKind Modifier = RefModifierKind::None;
            BindingName Name;
            TypeNode* Type = nullptr;
            bool IsPack = false;
            Expr* DefaultValue = nullptr;
            core::SourceId IntroducerSource;
            core::SourceRange IntroducerSpan;
            std::uint32_t DeclarationTokenOrdinal = tokenizer::Token::InvalidPrePruneOrdinal;
            std::uint32_t KeywordTokenOrdinal = tokenizer::Token::InvalidPrePruneOrdinal;
            core::SourceRange Span;
    };

    std::string_view visibilityKindName(VisibilityKind Kind) noexcept;
    std::string_view mutabilityKindName(MutabilityKind Kind) noexcept;
    std::string_view refModifierKindName(RefModifierKind Kind) noexcept;
    std::string_view memberAccessKindName(MemberAccessKind Kind) noexcept;
    std::string_view compositeTypeKindName(CompositeTypeKind Kind) noexcept;
    std::string_view declSlotKindName(DeclSlotKind Kind) noexcept;
    std::string_view unaryOpKindName(UnaryOpKind Kind) noexcept;
    std::string_view binaryOpKindName(BinaryOpKind Kind) noexcept;
    std::string_view assignOpKindName(AssignOpKind Kind) noexcept;
    std::string_view codeSlotKindName(CodeSlotKind Kind) noexcept;
} // namespace ink::frontend::ast

#endif
