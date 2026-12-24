#ifndef INK_FRONTEND_AST_AST_DECL_H
#define INK_FRONTEND_AST_AST_DECL_H

#include "ink/core/source/source_id.h"
#include "ink/frontend/ast/ast_common.h"

#include <cstdint>
#include <optional>
#include <span>
#include <string_view>
#include <type_traits>
#include <variant>

namespace ink::frontend::ast
{
    enum class DeclKind : std::uint8_t
    {
#define INK_AST_DECL(Kind, ClassName) Kind,
#include "ink/frontend/ast/ast_decl.def"
#undef INK_AST_DECL
    };

    std::string_view declKindName(DeclKind Kind) noexcept;

    class Decl
    {
        public:
            constexpr DeclKind getKind() const noexcept
            {
                return Kind;
            }

            constexpr core::SourceRange getSourceRange() const noexcept
            {
                return Span;
            }

            static constexpr bool classof(const Decl* Node) noexcept
            {
                return Node != nullptr;
            }

        protected:
            constexpr Decl(DeclKind Kind, core::SourceRange Span) noexcept
                : Kind(Kind),
                  Span(Span)
            {
            }

            ~Decl() = default;

        private:
            const DeclKind Kind;
            core::SourceRange Span;
    };

    class DirectImportDecl final : public Decl
    {
        public:
            constexpr DirectImportDecl(std::span<const Attribute> Attributes, std::span<const DottedAsName> Targets, core::SourceRange Span) noexcept
                : Decl(DeclKind::DirectImport, Span),
                  Attributes(Attributes),
                  Targets(Targets)
            {
            }

            static constexpr bool classof(const Decl* Node) noexcept
            {
                return Node != nullptr && Node->getKind() == DeclKind::DirectImport;
            }

            std::span<const Attribute> Attributes;
            std::span<const DottedAsName> Targets;
    };

    class FromImportDecl final : public Decl
    {
        public:
            constexpr FromImportDecl(std::span<const Attribute> Attributes, std::uint32_t RelativeDepth, core::SourceRange RelativePrefixSpan, DottedName ModulePath, bool IsWildcard, std::span<const ImportAsName> Items, core::SourceRange Span) noexcept
                : Decl(DeclKind::FromImport, Span),
                  RelativeDepth(RelativeDepth),
                  Attributes(Attributes),
                  ModulePath(ModulePath),
                  Items(Items),
                  RelativePrefixSpan(RelativePrefixSpan),
                  IsWildcard(IsWildcard)
            {
            }

            static constexpr bool classof(const Decl* Node) noexcept
            {
                return Node != nullptr && Node->getKind() == DeclKind::FromImport;
            }

            std::uint32_t RelativeDepth = 0;
            std::span<const Attribute> Attributes;
            DottedName ModulePath;
            std::span<const ImportAsName> Items;
            core::SourceRange RelativePrefixSpan;
            bool IsWildcard = false;
    };

    class VarDecl final : public Decl
    {
        public:
            constexpr VarDecl(DeclSlotKind Slot, const DeclModifiers* ModifiersPtr, MutabilityKind Mutability, std::span<const VarBinding> Bindings, TokenOrigin Introducer, core::SourceRange Span) noexcept
                : Decl(DeclKind::Var, Span),
                  Slot(Slot),
                  Mutability(Mutability),
                  ModifiersPtr(ModifiersPtr),
                  Bindings(Bindings),
                  Introducer(Introducer)
            {
            }

            static constexpr bool classof(const Decl* Node) noexcept
            {
                return Node != nullptr && Node->getKind() == DeclKind::Var;
            }

            constexpr const DeclModifiers& modifiers() const noexcept
            {
                return ModifiersPtr != nullptr ? *ModifiersPtr : EmptyDeclModifiers;
            }

            DeclSlotKind Slot = DeclSlotKind::TopLevel;
            MutabilityKind Mutability = MutabilityKind::Var;
            const DeclModifiers* ModifiersPtr = nullptr;
            std::span<const VarBinding> Bindings;
            TokenOrigin Introducer;
    };

    class FuncDecl final : public Decl
    {
        public:
            constexpr FuncDecl(DeclSlotKind Slot, const DeclModifiers* ModifiersPtr, const TypeNode* ExplicitInterfaceQualifier, DeclName Name, std::optional<SelfParam> Receiver, ParamList Params, const TypeNode* ReturnType, const BlockStmt* Body, TokenOrigin Introducer, core::SourceRange Span) noexcept
                : Decl(DeclKind::Func, Span),
                  Slot(Slot),
                  ModifiersPtr(ModifiersPtr),
                  ExplicitInterfaceQualifier(ExplicitInterfaceQualifier),
                  Name(Name),
                  Receiver(Receiver),
                  Params(Params),
                  ReturnType(ReturnType),
                  Body(Body),
                  Introducer(Introducer)
            {
            }

            static constexpr bool classof(const Decl* Node) noexcept
            {
                return Node != nullptr && Node->getKind() == DeclKind::Func;
            }

            constexpr const DeclModifiers& modifiers() const noexcept
            {
                return ModifiersPtr != nullptr ? *ModifiersPtr : EmptyDeclModifiers;
            }

            DeclSlotKind Slot = DeclSlotKind::TopLevel;
            const DeclModifiers* ModifiersPtr = nullptr;
            const TypeNode* ExplicitInterfaceQualifier = nullptr;
            DeclName Name;
            std::optional<SelfParam> Receiver;
            ParamList Params;
            const TypeNode* ReturnType = nullptr;
            const BlockStmt* Body = nullptr;
            TokenOrigin Introducer;
    };

    class CompositeTypeDecl final : public Decl
    {
        public:
            constexpr CompositeTypeDecl(DeclSlotKind Slot, const DeclModifiers* ModifiersPtr, CompositeTypeKind TypeKind, DeclName Name, std::span<const BaseItem> Bases, std::optional<std::span<const Decl* const>> Members, TokenOrigin Introducer, core::SourceRange Span) noexcept
                : Decl(DeclKind::CompositeType, Span),
                  Slot(Slot),
                  TypeKind(TypeKind),
                  ModifiersPtr(ModifiersPtr),
                  Name(Name),
                  Bases(Bases),
                  Members(Members),
                  Introducer(Introducer)
            {
            }

            static constexpr bool classof(const Decl* Node) noexcept
            {
                return Node != nullptr && Node->getKind() == DeclKind::CompositeType;
            }

            constexpr const DeclModifiers& modifiers() const noexcept
            {
                return ModifiersPtr != nullptr ? *ModifiersPtr : EmptyDeclModifiers;
            }

            DeclSlotKind Slot = DeclSlotKind::TopLevel;
            CompositeTypeKind TypeKind = CompositeTypeKind::Struct;
            const DeclModifiers* ModifiersPtr = nullptr;
            DeclName Name;
            std::span<const BaseItem> Bases;
            std::optional<std::span<const Decl* const>> Members;
            TokenOrigin Introducer;
    };

    class EnumCaseDecl final : public Decl
    {
        public:
            constexpr EnumCaseDecl(std::span<const Attribute> Attributes, std::span<const EnumVariant> Variants, TokenOrigin Introducer, core::SourceRange Span) noexcept
                : Decl(DeclKind::EnumCase, Span),
                  Attributes(Attributes),
                  Variants(Variants),
                  Introducer(Introducer)
            {
            }

            static constexpr bool classof(const Decl* Node) noexcept
            {
                return Node != nullptr && Node->getKind() == DeclKind::EnumCase;
            }

            std::span<const Attribute> Attributes;
            std::span<const EnumVariant> Variants;
            TokenOrigin Introducer;
    };

    class InterfaceDecl final : public Decl
    {
        public:
            constexpr InterfaceDecl(DeclSlotKind Slot, const DeclModifiers* ModifiersPtr, DeclName Name, std::span<const BaseItem> Bases, std::span<const Decl* const> Members, TokenOrigin Introducer, core::SourceRange Span) noexcept
                : Decl(DeclKind::Interface, Span),
                  Slot(Slot),
                  ModifiersPtr(ModifiersPtr),
                  Name(Name),
                  Bases(Bases),
                  Members(Members),
                  Introducer(Introducer)
            {
            }

            static constexpr bool classof(const Decl* Node) noexcept
            {
                return Node != nullptr && Node->getKind() == DeclKind::Interface;
            }

            constexpr const DeclModifiers& modifiers() const noexcept
            {
                return ModifiersPtr != nullptr ? *ModifiersPtr : EmptyDeclModifiers;
            }

            DeclSlotKind Slot = DeclSlotKind::TopLevel;
            const DeclModifiers* ModifiersPtr = nullptr;
            DeclName Name;
            std::span<const BaseItem> Bases;
            std::span<const Decl* const> Members;
            TokenOrigin Introducer;
    };

    class TypeAliasDecl final : public Decl
    {
        public:
            constexpr TypeAliasDecl(DeclSlotKind Slot, const DeclModifiers* ModifiersPtr, DeclName Name, const Expr* AliasedExpr, TokenOrigin Introducer, core::SourceRange Span) noexcept
                : Decl(DeclKind::TypeAlias, Span),
                  Slot(Slot),
                  ModifiersPtr(ModifiersPtr),
                  Name(Name),
                  AliasedExpr(AliasedExpr),
                  Introducer(Introducer)
            {
            }

            static constexpr bool classof(const Decl* Node) noexcept
            {
                return Node != nullptr && Node->getKind() == DeclKind::TypeAlias;
            }

            constexpr const DeclModifiers& modifiers() const noexcept
            {
                return ModifiersPtr != nullptr ? *ModifiersPtr : EmptyDeclModifiers;
            }

            DeclSlotKind Slot = DeclSlotKind::TopLevel;
            const DeclModifiers* ModifiersPtr = nullptr;
            DeclName Name;
            const Expr* AliasedExpr = nullptr;
            TokenOrigin Introducer;
    };

    class ExtendDecl final : public Decl
    {
        public:
            constexpr ExtendDecl(const DeclModifiers* ModifiersPtr, const TypeNode* TargetType, std::span<const Decl* const> Members, TokenOrigin Introducer, core::SourceRange Span) noexcept
                : Decl(DeclKind::Extend, Span),
                  ModifiersPtr(ModifiersPtr),
                  TargetType(TargetType),
                  Members(Members),
                  Introducer(Introducer)
            {
            }

            static constexpr bool classof(const Decl* Node) noexcept
            {
                return Node != nullptr && Node->getKind() == DeclKind::Extend;
            }

            constexpr const DeclModifiers& modifiers() const noexcept
            {
                return ModifiersPtr != nullptr ? *ModifiersPtr : EmptyDeclModifiers;
            }

            const DeclModifiers* ModifiersPtr = nullptr;
            const TypeNode* TargetType = nullptr;
            std::span<const Decl* const> Members;
            TokenOrigin Introducer;
    };

    class AttributeDecl final : public Decl
    {
        public:
            constexpr AttributeDecl(const DeclModifiers* ModifiersPtr, std::span<const MetaOption> Options, DeclName Name, std::optional<ParamList> Params, TokenOrigin Introducer, core::SourceRange Span) noexcept
                : Decl(DeclKind::Attribute, Span),
                  ModifiersPtr(ModifiersPtr),
                  Options(Options),
                  Name(Name),
                  Params(Params),
                  Introducer(Introducer)
            {
            }

            static constexpr bool classof(const Decl* Node) noexcept
            {
                return Node != nullptr && Node->getKind() == DeclKind::Attribute;
            }

            constexpr const DeclModifiers& modifiers() const noexcept
            {
                return ModifiersPtr != nullptr ? *ModifiersPtr : EmptyDeclModifiers;
            }

            const DeclModifiers* ModifiersPtr = nullptr;
            std::span<const MetaOption> Options;
            DeclName Name;
            std::optional<ParamList> Params;
            TokenOrigin Introducer;
    };

    class DecoratorDecl final : public Decl
    {
        public:
            constexpr DecoratorDecl(const DeclModifiers* ModifiersPtr, std::span<const MetaOption> Options, DeclName Name, ParamList Params, const TypeNode* ReturnType, const BlockStmt* Body, TokenOrigin Introducer, core::SourceRange Span) noexcept
                : Decl(DeclKind::Decorator, Span),
                  ModifiersPtr(ModifiersPtr),
                  Options(Options),
                  Name(Name),
                  Params(Params),
                  ReturnType(ReturnType),
                  Body(Body),
                  Introducer(Introducer)
            {
            }

            static constexpr bool classof(const Decl* Node) noexcept
            {
                return Node != nullptr && Node->getKind() == DeclKind::Decorator;
            }

            constexpr const DeclModifiers& modifiers() const noexcept
            {
                return ModifiersPtr != nullptr ? *ModifiersPtr : EmptyDeclModifiers;
            }

            const DeclModifiers* ModifiersPtr = nullptr;
            std::span<const MetaOption> Options;
            DeclName Name;
            ParamList Params;
            const TypeNode* ReturnType = nullptr;
            const BlockStmt* Body = nullptr;
            TokenOrigin Introducer;
    };

    struct DeclSpliceBranch
    {
            std::variant<std::span<const Decl* const>, const SpliceDecl*> Value;
            core::SourceRange Span;

            constexpr bool isSpliceDecl() const noexcept
            {
                return std::holds_alternative<const SpliceDecl*>(Value);
            }

            constexpr std::span<const Decl* const> decls() const noexcept
            {
                const auto* Ptr = std::get_if<std::span<const Decl* const>>(&Value);
                return Ptr != nullptr ? *Ptr : std::span<const Decl* const>{};
            }

            constexpr const SpliceDecl* spliceDecl() const noexcept
            {
                auto* const* Ptr = std::get_if<const SpliceDecl*>(&Value);
                return Ptr != nullptr ? *Ptr : nullptr;
            }
    };

    struct ComptimeDeclElifBranch
    {
            const Expr* Condition = nullptr;
            DeclSpliceBranch Branch;
            core::SourceRange Span;
    };

    class ComptimeDeclIf final : public Decl
    {
        public:
            constexpr ComptimeDeclIf(DeclSlotKind Slot, std::span<const Attribute> Attributes, const Expr* Condition, DeclSpliceBranch ThenBranch, std::span<const ComptimeDeclElifBranch> ElifBranches, std::optional<DeclSpliceBranch> ElseBranch, core::SourceRange Span) noexcept
                : Decl(DeclKind::ComptimeIf, Span),
                  Slot(Slot),
                  Attributes(Attributes),
                  Condition(Condition),
                  ThenBranch(ThenBranch),
                  ElifBranches(ElifBranches),
                  ElseBranch(ElseBranch)
            {
            }

            static constexpr bool classof(const Decl* Node) noexcept
            {
                return Node != nullptr && Node->getKind() == DeclKind::ComptimeIf;
            }

            DeclSlotKind Slot = DeclSlotKind::TopLevel;
            std::span<const Attribute> Attributes;
            const Expr* Condition = nullptr;
            DeclSpliceBranch ThenBranch;
            std::span<const ComptimeDeclElifBranch> ElifBranches;
            std::optional<DeclSpliceBranch> ElseBranch;
    };

    class ComptimeDeclFor final : public Decl
    {
        public:
            constexpr ComptimeDeclFor(DeclSlotKind Slot, std::span<const Attribute> Attributes, DeclName Label, ForHeader Header, DeclSpliceBranch Body, std::uint32_t ForTokenOrdinal, core::SourceRange Span) noexcept
                : Decl(DeclKind::ComptimeFor, Span),
                  Slot(Slot),
                  Attributes(Attributes),
                  Label(Label),
                  Header(Header),
                  Body(Body),
                  ForTokenOrdinal(ForTokenOrdinal)
            {
            }

            static constexpr bool classof(const Decl* Node) noexcept
            {
                return Node != nullptr && Node->getKind() == DeclKind::ComptimeFor;
            }

            DeclSlotKind Slot = DeclSlotKind::TopLevel;
            std::span<const Attribute> Attributes;
            DeclName Label;
            ForHeader Header;
            DeclSpliceBranch Body;
            std::uint32_t ForTokenOrdinal = tokenizer::Token::InvalidPrePruneOrdinal;
    };

    class ComptimeBlockDecl final : public Decl
    {
        public:
            constexpr ComptimeBlockDecl(DeclSlotKind Slot, std::span<const Attribute> Attributes, const BlockStmt* Body, core::SourceRange Span) noexcept
                : Decl(DeclKind::ComptimeBlock, Span),
                  Slot(Slot),
                  Attributes(Attributes),
                  Body(Body)
            {
            }

            static constexpr bool classof(const Decl* Node) noexcept
            {
                return Node != nullptr && Node->getKind() == DeclKind::ComptimeBlock;
            }

            DeclSlotKind Slot = DeclSlotKind::TopLevel;
            std::span<const Attribute> Attributes;
            const BlockStmt* Body = nullptr;
    };

    class ComptimeBreakDecl final : public Decl
    {
        public:
            constexpr ComptimeBreakDecl(DeclSlotKind Slot, DeclName Label, core::SourceRange Span) noexcept
                : Decl(DeclKind::ComptimeBreak, Span),
                  Slot(Slot),
                  Label(Label)
            {
            }

            static constexpr bool classof(const Decl* Node) noexcept
            {
                return Node != nullptr && Node->getKind() == DeclKind::ComptimeBreak;
            }

            DeclSlotKind Slot = DeclSlotKind::TopLevel;
            DeclName Label;
    };

    class ComptimeContinueDecl final : public Decl
    {
        public:
            constexpr ComptimeContinueDecl(DeclSlotKind Slot, DeclName Label, core::SourceRange Span) noexcept
                : Decl(DeclKind::ComptimeContinue, Span),
                  Slot(Slot),
                  Label(Label)
            {
            }

            static constexpr bool classof(const Decl* Node) noexcept
            {
                return Node != nullptr && Node->getKind() == DeclKind::ComptimeContinue;
            }

            DeclSlotKind Slot = DeclSlotKind::TopLevel;
            DeclName Label;
    };

    class SpliceDecl final : public Decl
    {
        public:
            constexpr SpliceDecl(DeclSlotKind Slot, std::span<const Attribute> Attributes, const SpliceExpr* Splice, bool IsPackExpansion, std::uint32_t EllipsisTokenOrdinal, core::SourceRange Span) noexcept
                : Decl(DeclKind::Splice, Span),
                  Slot(Slot),
                  IsPackExpansion(IsPackExpansion),
                  Attributes(Attributes),
                  Splice(Splice),
                  EllipsisTokenOrdinal(EllipsisTokenOrdinal)
            {
            }

            static constexpr bool classof(const Decl* Node) noexcept
            {
                return Node != nullptr && Node->getKind() == DeclKind::Splice;
            }

            DeclSlotKind Slot = DeclSlotKind::TopLevel;
            bool IsPackExpansion = false;
            std::span<const Attribute> Attributes;
            const SpliceExpr* Splice = nullptr;
            std::uint32_t EllipsisTokenOrdinal = tokenizer::Token::InvalidPrePruneOrdinal;
    };

    class ErrorDecl final : public Decl
    {
        public:
            constexpr explicit ErrorDecl(core::SourceRange Span) noexcept
                : Decl(DeclKind::Error, Span)
            {
            }

            static constexpr bool classof(const Decl* Node) noexcept
            {
                return Node != nullptr && Node->getKind() == DeclKind::Error;
            }
    };

    struct TranslationUnit
    {
            core::SourceId Source;
            std::span<const Decl* const> Items;
            core::SourceRange Span;
    };

#define INK_AST_DECL(Kind, ClassName) static_assert(std::is_trivially_destructible_v<ClassName>);
#include "ink/frontend/ast/ast_decl.def"
#undef INK_AST_DECL
    static_assert(sizeof(void*) != 8U || sizeof(FromImportDecl) <= 88U);
} // namespace ink::frontend::ast

#endif
