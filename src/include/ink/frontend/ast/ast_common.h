#ifndef INK_FRONTEND_AST_AST_COMMON_H
#define INK_FRONTEND_AST_AST_COMMON_H

#include "ink/core/name/name.h"
#include "ink/core/source/source_id.h"
#include "ink/core/source/source_range.h"
#include "ink/core/support/core_define.h"
#include "ink/core/support/macro_utils.h"
#include "ink/frontend/tokenizer/token.h"

#include <concepts>
#include <cstdint>
#include <limits>
#include <optional>
#include <span>
#include <string_view>
#include <type_traits>
#include <variant>

namespace ink::frontend::ast
{
    namespace detail
    {
        // The family .def files supply the same tag to construction, casts and visitor dispatch.
        template <typename Node>
        struct NodeKind;

        template <typename Family, typename Derived>
        class TypedNode : public Family
        {
            public:
                static constexpr bool classof(const Family* Node) noexcept
                {
                    return Node != nullptr && Node->getKind() == NodeKind<Derived>::value;
                }

            private:
                friend Derived;

                constexpr explicit TypedNode(core::SourceRange Span) noexcept
                    : Family(NodeKind<Derived>::value, Span)
                {
                }

                ~TypedNode() = default;
        };
    } // namespace detail

    template <typename Target, typename Base>
    requires std::derived_from<Target, std::remove_cv_t<Base>>
    constexpr bool isa(const Base* Node) noexcept
    {
        return Target::classof(Node);
    }

    template <typename Target, typename Base>
    requires std::derived_from<Target, std::remove_cv_t<Base>>
    constexpr auto* dynCast(Base* Node) noexcept
    {
        using ResultType = std::conditional_t<std::is_const_v<Base>, const Target, Target>;
        return isa<Target>(Node) ? static_cast<ResultType*>(Node) : nullptr;
    }

    template <typename Target, typename Base>
    requires std::derived_from<Target, std::remove_cv_t<Base>>
    constexpr auto* cast(Base* Node) noexcept
    {
        INK_CHECK(isa<Target>(Node));
        using ResultType = std::conditional_t<std::is_const_v<Base>, const Target, Target>;
        return static_cast<ResultType*>(Node);
    }

    class ASTContext;
    class Decl;
    class Stmt;
    class Expr;
    class TypeNode;
    class BlockStmt;
    class SpliceDecl;
    class SpliceExpr;
    class DynamicIdentExpr;
    struct ComptimeBaseIf;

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

    enum class ForInBindingMode : std::uint8_t
    {
        Default,
        Var,
        Const,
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
#define INK_AST_UNARY_OP(Name, TokenName) Name,
#include "ink/frontend/ast/ast_operator.def"
#undef INK_AST_UNARY_OP
        ConstPointer,
        ConstReference,
    };

    enum class BinaryOpKind : std::uint8_t
    {
#define INK_AST_BINARY_OP(Name, TokenName, Level) Name,
#include "ink/frontend/ast/ast_operator.def"
#undef INK_AST_BINARY_OP
    };

    enum class AssignOpKind : std::uint8_t
    {
#define INK_AST_ASSIGN_OP(Name) Name,
#include "ink/frontend/ast/ast_operator.def"
#undef INK_AST_ASSIGN_OP
    };

    enum class CodeSlotKind : std::uint8_t
    {
#define INK_CODE_SLOT(Name) Name,
#include "ink/frontend/ast/code_slot.def"
#undef INK_CODE_SLOT
    };

    inline constexpr std::string_view CodeSlotKindNames[] = {
#define INK_CODE_SLOT(Name) #Name,
#include "ink/frontend/ast/code_slot.def"
#undef INK_CODE_SLOT
    };

    inline constexpr std::size_t CodeSlotKindCount = std::size(CodeSlotKindNames);

    // Records the originating source file, token span, and pre-prune ordinal of an introducing token.
    struct TokenOrigin
    {
            core::SourceId Source;
            core::SourceRange Span;
            std::uint32_t PrePruneOrdinal = tokenizer::Token::InvalidPrePruneOrdinal;

            constexpr bool hasOrdinal() const noexcept
            {
                return PrePruneOrdinal != tokenizer::Token::InvalidPrePruneOrdinal;
            }
    };

    // Identifies a quote-replay substitution placeholder across SpliceExpr, DynamicIdentExpr, and TokenCursor.
    struct QuoteSubstitution
    {
            static constexpr std::uint32_t InvalidOwner = 0;
            static constexpr std::uint32_t InvalidIndex = std::numeric_limits<std::uint32_t>::max();

            std::uint32_t Owner = InvalidOwner;
            std::uint32_t Index = InvalidIndex;
            // Borrowed replay syntax keeps its original arena pinned. Only the
            // in-memory owner namespace uses this value, never a stable key.
            const ASTContext* OwnerContext = nullptr;

            constexpr bool isBound() const noexcept
            {
                return Owner != InvalidOwner && Index != InvalidIndex;
            }

            constexpr bool belongsTo(std::uint32_t CandidateOwner) const noexcept
            {
                return CandidateOwner != InvalidOwner && isBound() && Owner == CandidateOwner;
            }
    };

    struct ExpandableExpr
    {
            const Expr* Value = nullptr;
            bool IsPackExpansion = false;
            std::uint32_t EllipsisTokenOrdinal = tokenizer::Token::InvalidPrePruneOrdinal;
            core::SourceRange Span;
    };

    using TupleElement = ExpandableExpr;
    using ArrayElement = ExpandableExpr;

    struct ExpandableType
    {
            const TypeNode* Type = nullptr;
            bool IsPackExpansion = false;
            std::uint32_t EllipsisTokenOrdinal = tokenizer::Token::InvalidPrePruneOrdinal;
            core::SourceRange Span;
    };

    using BaseType = ExpandableType;
    using FuncTypeParam = ExpandableType;

    struct SpliceItem
    {
            const SpliceExpr* Splice = nullptr;
            bool IsPackExpansion = false;
            std::uint32_t EllipsisTokenOrdinal = tokenizer::Token::InvalidPrePruneOrdinal;
    };

    struct StmtInit
    {
            std::variant<std::monostate, const Decl*, std::span<const Stmt* const>> Value;

            constexpr bool empty() const noexcept
            {
                return std::holds_alternative<std::monostate>(Value);
            }

            constexpr const Decl* decl() const noexcept
            {
                auto* const* Ptr = std::get_if<const Decl*>(&Value);
                return Ptr != nullptr ? *Ptr : nullptr;
            }

            constexpr std::span<const Stmt* const> stmts() const noexcept
            {
                const auto* Ptr = std::get_if<std::span<const Stmt* const>>(&Value);
                return Ptr != nullptr ? *Ptr : std::span<const Stmt* const>{};
            }

            static constexpr StmtInit makeDecl(const Decl* Declaration) noexcept
            {
                return Declaration != nullptr ? StmtInit{Declaration} : StmtInit{};
            }

            static constexpr StmtInit makeStmts(std::span<const Stmt* const> Statements) noexcept
            {
                return !Statements.empty() ? StmtInit{Statements} : StmtInit{};
            }
    };

    enum class DeclNameKind : std::uint8_t
    {
        Identifier,
        DynamicIdent,
    };

    struct DeclName
    {
            std::variant<core::Name, const DynamicIdentExpr*> Value = core::NAME_None;
            core::SourceRange Span;

            constexpr DeclNameKind kind() const noexcept
            {
                return std::holds_alternative<core::Name>(Value) ? DeclNameKind::Identifier : DeclNameKind::DynamicIdent;
            }

            constexpr bool isIdentifier() const noexcept
            {
                return std::holds_alternative<core::Name>(Value);
            }

            constexpr bool isDynamicIdent() const noexcept
            {
                return std::holds_alternative<const DynamicIdentExpr*>(Value);
            }

            constexpr core::Name identifier() const noexcept
            {
                const auto* Ptr = std::get_if<core::Name>(&Value);
                return Ptr != nullptr ? *Ptr : core::NAME_None;
            }

            constexpr const DynamicIdentExpr* dynamicIdent() const noexcept
            {
                auto* const* Ptr = std::get_if<const DynamicIdentExpr*>(&Value);
                return Ptr != nullptr ? *Ptr : nullptr;
            }

            constexpr bool valid() const noexcept
            {
                return isIdentifier() ? identifier() != core::NAME_None : dynamicIdent() != nullptr;
            }

            static constexpr DeclName makeIdentifier(core::Name NameValue, core::SourceRange Location) noexcept
            {
                return {NameValue, Location};
            }

            static constexpr DeclName makeDynamicIdent(const DynamicIdentExpr* DynamicIdentExpression, core::SourceRange Location) noexcept
            {
                return {DynamicIdentExpression, Location};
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
            std::variant<core::Name, const DynamicIdentExpr*, std::monostate> Value = core::NAME_None;
            core::SourceRange Span;

            constexpr BindingNameKind kind() const noexcept
            {
                INK_RETURN_IF(std::holds_alternative<core::Name>(Value), BindingNameKind::Identifier);
                INK_RETURN_IF(std::holds_alternative<const DynamicIdentExpr*>(Value), BindingNameKind::DynamicIdent);
                return BindingNameKind::Discard;
            }

            constexpr bool isIdentifier() const noexcept
            {
                return std::holds_alternative<core::Name>(Value);
            }

            constexpr bool isDynamicIdent() const noexcept
            {
                return std::holds_alternative<const DynamicIdentExpr*>(Value);
            }

            constexpr bool isDiscard() const noexcept
            {
                return std::holds_alternative<std::monostate>(Value);
            }

            constexpr core::Name identifier() const noexcept
            {
                const auto* Ptr = std::get_if<core::Name>(&Value);
                return Ptr != nullptr ? *Ptr : core::NAME_None;
            }

            constexpr const DynamicIdentExpr* dynamicIdent() const noexcept
            {
                auto* const* Ptr = std::get_if<const DynamicIdentExpr*>(&Value);
                return Ptr != nullptr ? *Ptr : nullptr;
            }

            constexpr bool valid() const noexcept
            {
                INK_RETURN_IF(isIdentifier(), identifier() != core::NAME_None);
                INK_RETURN_IF(isDynamicIdent(), dynamicIdent() != nullptr);
                return true;
            }

            static constexpr BindingName fromDeclName(const DeclName& NameValue) noexcept
            {
                INK_RETURN_IF(NameValue.isIdentifier(), {NameValue.identifier(), NameValue.Span});
                return {NameValue.dynamicIdent(), NameValue.Span};
            }

            static constexpr BindingName makeDiscard(core::SourceRange Location) noexcept
            {
                return {std::monostate{}, Location};
            }
    };

    struct Argument
    {
            std::optional<DeclName> Label;
            const Expr* Value = nullptr;
            bool IsPackExpansion = false;
            std::uint32_t EllipsisTokenOrdinal = tokenizer::Token::InvalidPrePruneOrdinal;
            core::SourceRange Span;
    };

    // GenericArgs and ordinary calls both contain the ArgumentList production.
    using GenericArg = Argument;

    struct MetaPath
    {
            std::span<const DeclName> Segments;
            std::optional<std::span<const GenericArg>> GenericArgs;
            core::SourceRange Span;
    };

    struct AttrItem
    {
            MetaPath Path;
            std::optional<std::span<const Argument>> Args;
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
            std::optional<std::span<const Argument>> Args;
            std::uint32_t AtTokenOrdinal = tokenizer::Token::InvalidPrePruneOrdinal;
            core::SourceRange Span;
    };

    template <typename NormalParamType>
    struct SpliceableParam
    {
            std::variant<NormalParamType, SpliceItem> Value;
            TokenOrigin Introducer;
            core::SourceRange Span;

            constexpr bool isSplice() const noexcept
            {
                return std::holds_alternative<SpliceItem>(Value);
            }

            constexpr const SpliceItem* splice() const noexcept
            {
                return std::get_if<SpliceItem>(&Value);
            }

            constexpr const NormalParamType* normal() const noexcept
            {
                return std::get_if<NormalParamType>(&Value);
            }
    };

    struct NormalTemplateParam
    {
            DeclName Name;
            const TypeNode* Type = nullptr;
            bool IsPack = false;
            std::uint32_t EllipsisTokenOrdinal = tokenizer::Token::InvalidPrePruneOrdinal;
            const Expr* DefaultValue = nullptr;
    };

    using TemplateParam = SpliceableParam<NormalTemplateParam>;

    struct WhereItem
    {
            const Expr* Predicate = nullptr;
            std::optional<TokenOrigin> PackExpansion;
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
            const WhereClause* Where = nullptr;
            core::SourceRange Span;
    };

    struct DeclModifiers
    {
            std::span<const Attribute> Attributes;
            std::span<const Decorator> Decorators;
            const TemplateHeader* Template = nullptr;
            VisibilityKind Visibility = VisibilityKind::Default;
            bool IsStatic = false;
            bool IsComptime = false;
            bool IsAsync = false;
            bool IsGenerator = false;
            core::SourceRange AsyncSpan;
            core::SourceRange GeneratorSpan;

            constexpr bool empty() const noexcept
            {
                return Attributes.empty() && Decorators.empty() && Template == nullptr && Visibility == VisibilityKind::Default && !IsStatic && !IsComptime && !IsAsync && !IsGenerator;
            }
    };

    inline constexpr DeclModifiers EmptyDeclModifiers{};

    struct NormalParam
    {
            bool IsForward = false;
            bool IsPack = false;
            std::uint32_t EllipsisTokenOrdinal = tokenizer::Token::InvalidPrePruneOrdinal;
            BindingName Name;
            const TypeNode* Type = nullptr;
            const Expr* DefaultValue = nullptr;
    };

    using Param = SpliceableParam<NormalParam>;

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
            TokenOrigin Introducer;
            core::SourceRange Span;
    };

    struct BaseItem
    {
            std::variant<BaseType, const ComptimeBaseIf*> Value;
            core::SourceRange Span;

            constexpr const BaseType* base() const noexcept
            {
                return std::get_if<BaseType>(&Value);
            }

            constexpr const ComptimeBaseIf* comptimeIf() const noexcept
            {
                auto* const* Ptr = std::get_if<const ComptimeBaseIf*>(&Value);
                return Ptr != nullptr ? *Ptr : nullptr;
            }
    };

    struct ComptimeBaseBranch
    {
            std::variant<BaseType, std::span<const BaseItem>> Value;
            core::SourceRange Span;

            constexpr bool isSpliceBlock() const noexcept
            {
                return std::holds_alternative<std::span<const BaseItem>>(Value);
            }

            constexpr const BaseType* singleBase() const noexcept
            {
                return std::get_if<BaseType>(&Value);
            }

            constexpr std::span<const BaseItem> items() const noexcept
            {
                const auto* Ptr = std::get_if<std::span<const BaseItem>>(&Value);
                return Ptr != nullptr ? *Ptr : std::span<const BaseItem>{};
            }
    };

    struct ComptimeBaseElifBranch
    {
            const Expr* Condition = nullptr;
            ComptimeBaseBranch Branch;
            core::SourceRange Span;
    };

    struct ComptimeBaseIf
    {
            const Expr* Condition = nullptr;
            ComptimeBaseBranch ThenBranch;
            std::span<const ComptimeBaseElifBranch> ElifBranches;
            std::optional<ComptimeBaseBranch> ElseBranch;
            core::SourceRange Span;
    };

    struct InitExprHeader
    {
            StmtInit Init;
            const Expr* Condition = nullptr;
            core::SourceRange Span;
    };

    struct MetaOption
    {
            core::Name Key = core::NAME_None;
            core::SourceRange KeySpan;
            const Expr* Value = nullptr;
            core::SourceRange Span;
    };

    struct BindingTarget;

    struct TupleRestBinding
    {
            std::optional<DeclName> Name;
            TokenOrigin Introducer;
    };

    struct TupleBindingItem
    {
            std::variant<const BindingTarget*, TupleRestBinding> Value;
            core::SourceRange Span;

            constexpr bool isRest() const noexcept
            {
                return std::holds_alternative<TupleRestBinding>(Value);
            }

            constexpr const TupleRestBinding* rest() const noexcept
            {
                return std::get_if<TupleRestBinding>(&Value);
            }

            constexpr const BindingTarget* subTarget() const noexcept
            {
                auto* const* Ptr = std::get_if<const BindingTarget*>(&Value);
                return Ptr != nullptr ? *Ptr : nullptr;
            }

            constexpr TokenOrigin introducer() const noexcept;
    };

    struct BindingTarget
    {
            std::variant<BindingName, std::span<const TupleBindingItem>> Value;
            TokenOrigin Introducer;
            core::SourceRange Span;

            constexpr bool isTuple() const noexcept
            {
                return std::holds_alternative<std::span<const TupleBindingItem>>(Value);
            }

            constexpr const BindingName* name() const noexcept
            {
                return std::get_if<BindingName>(&Value);
            }

            constexpr std::span<const TupleBindingItem> elements() const noexcept
            {
                const auto* Ptr = std::get_if<std::span<const TupleBindingItem>>(&Value);
                return Ptr != nullptr ? *Ptr : std::span<const TupleBindingItem>{};
            }
    };

    constexpr TokenOrigin TupleBindingItem::introducer() const noexcept
    {
        if (const auto* Rest = std::get_if<TupleRestBinding>(&Value))
        {
            return Rest->Introducer;
        }
        const BindingTarget* Sub = subTarget();
        return Sub != nullptr ? Sub->Introducer : TokenOrigin{};
    }

    struct VarBinding
    {
            const BindingTarget* Target = nullptr;
            const TypeNode* Type = nullptr;
            const Expr* Init = nullptr;
            core::SourceRange Span;

            constexpr TokenOrigin introducer() const noexcept
            {
                return Target != nullptr ? Target->Introducer : TokenOrigin{};
            }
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
            const Expr* Discriminant = nullptr;
            TokenOrigin Introducer;
            core::SourceRange Span;
    };

    struct ForInHeader
    {
            ForInBindingMode BindingMode = ForInBindingMode::Default;
            const BindingTarget* Target = nullptr;
            const TypeNode* Type = nullptr;
            const Expr* Iterable = nullptr;
            core::SourceRange Span;
    };

    struct ForClassicHeader
    {
            StmtInit Init;
            const Expr* Condition = nullptr;
            std::span<const Stmt* const> StepStmts;
            core::SourceRange Span;
    };

    struct ForHeader
    {
            std::variant<ForInHeader, ForClassicHeader> Value;
            core::SourceRange Span;

            constexpr bool isForIn() const noexcept
            {
                return std::holds_alternative<ForInHeader>(Value);
            }

            constexpr const ForInHeader* forIn() const noexcept
            {
                return std::get_if<ForInHeader>(&Value);
            }

            constexpr const ForClassicHeader* classic() const noexcept
            {
                return std::get_if<ForClassicHeader>(&Value);
            }
    };

    struct CaptureItem
    {
            RefModifierKind Modifier = RefModifierKind::None;
            bool IsSelf = false;
            bool IsPackExpansion = false;
            DeclName Name;
            const Expr* Init = nullptr;
            TokenOrigin Introducer;
            std::uint32_t EllipsisTokenOrdinal = tokenizer::Token::InvalidPrePruneOrdinal;
            core::SourceRange Span;
    };

    struct NormalLambdaParam
    {
            RefModifierKind Modifier = RefModifierKind::None;
            bool IsPack = false;
            std::uint32_t EllipsisTokenOrdinal = tokenizer::Token::InvalidPrePruneOrdinal;
            BindingName Name;
            const TypeNode* Type = nullptr;
            const Expr* DefaultValue = nullptr;
    };

    using LambdaParam = SpliceableParam<NormalLambdaParam>;

    static_assert(std::is_trivially_destructible_v<TemplateParam>);
    static_assert(std::is_trivially_destructible_v<Param>);
    static_assert(std::is_trivially_destructible_v<LambdaParam>);
    static_assert(std::is_trivially_destructible_v<DeclModifiers>);
    static_assert(std::is_trivially_destructible_v<BaseItem>);
    static_assert(std::is_trivially_destructible_v<ComptimeBaseIf>);
    static_assert(std::is_trivially_destructible_v<BindingTarget>);
    static_assert(std::is_trivially_destructible_v<ForHeader>);
    static_assert(std::is_trivially_destructible_v<StmtInit>);
    static_assert(std::is_trivially_destructible_v<DeclName>);
    static_assert(std::is_trivially_destructible_v<BindingName>);

    std::string_view visibilityKindName(VisibilityKind Kind) noexcept;
    std::string_view mutabilityKindName(MutabilityKind Kind) noexcept;
    std::string_view refModifierKindName(RefModifierKind Kind) noexcept;
    std::string_view forInBindingModeName(ForInBindingMode Mode) noexcept;
    std::string_view memberAccessKindName(MemberAccessKind Kind) noexcept;
    std::string_view compositeTypeKindName(CompositeTypeKind Kind) noexcept;
    std::string_view declSlotKindName(DeclSlotKind Kind) noexcept;
    std::string_view unaryOpKindName(UnaryOpKind Kind) noexcept;
    std::string_view binaryOpKindName(BinaryOpKind Kind) noexcept;
    std::string_view assignOpKindName(AssignOpKind Kind) noexcept;
    std::string_view codeSlotKindName(CodeSlotKind Kind) noexcept;
} // namespace ink::frontend::ast

#endif
